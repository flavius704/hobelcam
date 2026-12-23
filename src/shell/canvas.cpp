// SPDX-License-Identifier: EUPL-1.2
#include "shell/canvas.h"

#include "shell/snap_mark.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QPainter>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <utility>

namespace hobel::shell {
namespace {

// More is painted than shows, by this part of the size on each side, so that moving the sheet
// does not bring up an empty edge at once.
constexpr double kBeyond = 0.2;
constexpr double kNotch = 120.0; // of a wheel, in the units of Qt
constexpr double kZoomPerNotch = 1.25;
// How near to a line the pointer has to be, and how far it has to go before a click becomes a
// drag. In pixels.
constexpr double kReach = 5.0;
constexpr double kDragFrom = 4.0;
constexpr int kFrameOpacity = 30; // of 255
constexpr int kTenths = 10;       // in a mm
// The circles around places to look at, in pixels, and how much is seen around one on each side
// when looking closer, in mm.
constexpr double kPlaceRadius = 9.0;
constexpr QColor kPlaceColour(220, 0, 90);
constexpr double kLookAround = 10.0;

// To a power of ten below the size of a pixel. The hand is not more exact than that, and the
// numbers stay ones that a person can read.
geom::Vec2 rounded(geom::Vec2 by, double scale) {
    const double perMm = std::pow(10.0, std::ceil(std::log10(scale)));
    // Divided by a whole number either way, or 0.1 does not come out as 0.1.
    if (perMm >= 1.0)
        return {std::round(by.x * perMm) / perMm, std::round(by.y * perMm) / perMm};
    const double step = std::round(1.0 / perMm);
    return {std::round(by.x / step) * step, std::round(by.y / step) * step};
}

} // namespace

Canvas::Canvas(QWidget* parent) : QWidget(parent), m_maker(makeSheetPainter()) {
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setMinimumSize(100, 100);
    connect(&m_maker, &FrameMaker::made, this, &Canvas::take);
}

void Canvas::take(const Frame& frame) {
    (frame.kind == Frame::Kind::Objects ? m_objects : m_marks) = frame;
    const bool wasSharp = std::exchange(m_isSharp, hasBoth());
    update();
    if (m_isSharp && !wasSharp)
        emit sharpened();
}

bool Canvas::hasBoth() const {
    return m_objects && looksSame(Frame::Kind::Objects, m_objects->scene, m_scene) && m_marks &&
           looksSame(Frame::Kind::Marks, m_marks->scene, m_scene);
}

void Canvas::show(proto::ViewPtr view, const doc::Id& sheet, const SelectionPtr& selection) {
    if (sheet != m_scene.sheet)
        leaveGesture();
    if (view != m_scene.view || sheet != m_scene.sheet)
        m_isIndexed = false;
    m_scene.view = std::move(view);
    if (selection != m_scene.selection && (selection || !m_scene.selection->isEmpty())) {
        m_scene.selection = selection ? selection : std::make_shared<const IdSet>();
        m_travelBefore = m_scene.travel;
    }
    if (sheet != m_scene.sheet) {
        if (!m_scene.sheet.isEmpty() && !m_isFitted)
            m_cameras[m_scene.sheet] = m_scene.camera;
        m_scene.sheet = sheet;
        m_places.clear();
        const auto known = m_cameras.find(sheet);
        m_isFitted = known == m_cameras.end();
        if (!m_isFitted)
            m_scene.camera = known->second;
    }
    if (m_isFitted)
        fitSheet();
    else
        changed();
}

void Canvas::fitSheet() {
    m_isFitted = true;
    m_cameras.erase(m_scene.sheet);
    if (m_scene.view) {
        const auto sheet =
            std::ranges::find(m_scene.view->sheets, m_scene.sheet, &proto::ViewSheet::id);
        if (sheet != m_scene.view->sheets.end())
            m_scene.camera.fit(sheet->size, size());
    }
    changed();
    emit cameraChanged();
}

void Canvas::setCamera(const Camera& camera) {
    if (camera == m_scene.camera)
        return;
    m_scene.camera = camera;
    m_isFitted = false;
    changed();
    emit cameraChanged();
}

void Canvas::zoomBy(double factor) {
    Camera camera = m_scene.camera;
    camera.zoom(factor, QRectF(rect()).center());
    setCamera(camera);
}

void Canvas::changed() {
    // Whole pixels, so that a sharp picture is copied and not interpolated.
    const double x = std::ceil(width() * kBeyond);
    const double y = std::ceil(height() * kBeyond);
    m_scene.area = QRectF(rect()).adjusted(-x, -y, x, y);
    m_scene.pixelRatio = devicePixelRatio();
    m_isSharp = hasBoth();
    m_maker.request(m_scene);
    update();
}

void Canvas::paintEvent(QPaintEvent* /*event*/) {
    QPainter painter(this);
    Scene now = m_scene;
    now.area = rect();
    paintEmptySheet(painter, now);
    // Not one of a sheet that is no longer shown.
    if (m_objects && m_objects->scene.sheet == m_scene.sheet)
        paintFrame(painter, *m_objects, {});
    if (m_marks && m_marks->scene.sheet == m_scene.sheet && !m_marks->image.isNull())
        paintFrame(
            painter, *m_marks,
            (m_marks->scene.selection == m_scene.selection ? m_scene.travel : m_travelBefore) -
                m_marks->scene.travel);
    paintPlaces(painter);
    if (m_gesture == Gesture::Frame)
        paintSelectionFrame(painter);
    if (m_snap)
        paintSnapMark(painter, m_scene.camera.toCanvas(m_snap->point), m_snap->kind);
}

void Canvas::paintPlaces(QPainter& painter) const {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setBrush(Qt::NoBrush);
    // On a light edge, as what is below can have any colour.
    for (const QPen& pen : {QPen(Qt::white, 5.0), QPen(kPlaceColour, 2.0)}) {
        painter.setPen(pen);
        for (const geom::Vec2 place : m_places)
            painter.drawEllipse(m_scene.camera.toCanvas(place), kPlaceRadius, kPlaceRadius);
    }
    painter.restore();
}

void Canvas::paintFrame(QPainter& painter, const Frame& frame, geom::Vec2 travel) const {
    const Scene& then = frame.scene;
    const auto now = [&](QPointF p) {
        return m_scene.camera.toCanvas(then.camera.toSheet(p) + travel);
    };
    const QRectF place(now(frame.area.topLeft()), now(frame.area.bottomRight()));
    if (then.camera.scale() == m_scene.camera.scale())
        // On a pixel of the screen, or everything becomes blurred while it moves.
        painter.drawImage(QPointF(std::round(place.x() * then.pixelRatio) / then.pixelRatio,
                                  std::round(place.y() * then.pixelRatio) / then.pixelRatio),
                          frame.image);
    else
        painter.drawImage(place, frame.image);
}

void Canvas::paintSelectionFrame(QPainter& painter) const {
    const QPointF from = m_scene.camera.toCanvas(m_press.from);
    QColor inside = m_scene.colours.mark;
    inside.setAlpha(kFrameOpacity);
    // Dashed if a part of an object is enough.
    painter.setPen(
        QPen(m_scene.colours.mark, 1.0, m_press.to.x() < from.x() ? Qt::DashLine : Qt::SolidLine));
    painter.setBrush(inside);
    painter.drawRect(QRectF(from, m_press.to).normalized());
}

void Canvas::resizeEvent(QResizeEvent* /*event*/) {
    if (m_isFitted)
        fitSheet();
    else
        changed();
}

void Canvas::wheelEvent(QWheelEvent* event) {
    Camera camera = m_scene.camera;
    camera.zoom(std::pow(kZoomPerNotch, event->angleDelta().y() / kNotch), event->position());
    setCamera(camera);
    event->accept();
}

bool Canvas::event(QEvent* event) {
    if (event->type() == QEvent::NativeGesture) {
        auto* gesture = static_cast<QNativeGestureEvent*>(event);
        if (gesture->gestureType() == Qt::ZoomNativeGesture) {
            Camera camera = m_scene.camera;
            camera.zoom(1.0 + gesture->value(), gesture->position());
            setCamera(camera);
            return true;
        }
    }
    // To a screen with other pixels.
    if (event->type() == QEvent::DevicePixelRatioChange)
        changed();
    return QWidget::event(event);
}

void Canvas::showCursor() {
    if (m_dragged)
        setCursor(Qt::ClosedHandCursor);
    else if (m_hasSpace)
        setCursor(Qt::OpenHandCursor);
    else if (m_gesture == Gesture::Move || (m_gesture == Gesture::None && m_isOverSelected))
        setCursor(Qt::SizeAllCursor);
    else
        setCursor(Qt::CrossCursor);
}

void Canvas::mousePressEvent(QMouseEvent* event) {
    const bool moves =
        event->button() == Qt::MiddleButton || (event->button() == Qt::LeftButton && m_hasSpace);
    if (!moves && event->button() == Qt::LeftButton)
        return press(*event);
    if (m_dragged || !moves)
        return;
    m_dragged = event->position();
    m_dragButton = event->button();
    showCursor();
}

void Canvas::mouseMoveEvent(QMouseEvent* event) {
    if (m_dragged) {
        Camera camera = m_scene.camera;
        camera.pan(event->position() - *std::exchange(m_dragged, event->position()));
        setCamera(camera);
    }
    drag(*event);
    emit pointerMoved(m_snap ? m_snap->point : m_scene.camera.toSheet(event->position()));
}

void Canvas::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && !(m_dragged && m_dragButton == Qt::LeftButton))
        return release(*event);
    if (!m_dragged || event->button() != m_dragButton)
        return;
    m_dragged.reset();
    showCursor();
}

void Canvas::leaveEvent(QEvent* /*event*/) {
    emit pointerLeft();
}

void Canvas::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape) {
        if (m_gesture == Gesture::None)
            return selectNone();
        // Also what the arrow keys did.
        setMoved({});
        return endGesture();
    }
    if (event->key() == Qt::Key_Control && m_gesture == Gesture::Move)
        return moveTo(m_press.to, true);
    if (nudge(*event))
        return;
    if (event->key() != Qt::Key_Space)
        return QWidget::keyPressEvent(event);
    m_hasSpace = true;
    showCursor();
}

void Canvas::keyReleaseEvent(QKeyEvent* event) {
    if (m_gesture == Gesture::Nudge && !event->isAutoRepeat() && m_arrows.remove(event->key()) &&
        m_arrows.isEmpty())
        return leaveGesture();
    if (event->key() == Qt::Key_Control && m_gesture == Gesture::Move)
        return moveTo(m_press.to, false);
    if (event->key() != Qt::Key_Space)
        return QWidget::keyReleaseEvent(event);
    if (!event->isAutoRepeat())
        m_hasSpace = false;
    showCursor();
}

void Canvas::focusOutEvent(QFocusEvent* event) {
    // The release of the key goes to someone else.
    m_hasSpace = false;
    leaveGesture();
    showCursor();
    QWidget::focusOutEvent(event);
}

void Canvas::hideEvent(QHideEvent* event) {
    leaveGesture();
    QWidget::hideEvent(event);
}

// ---- Selecting and moving

const SheetIndex& Canvas::index() {
    if (!std::exchange(m_isIndexed, true))
        m_index.show(m_scene.view, m_scene.sheet);
    return m_index;
}

double Canvas::reach() const {
    return kReach / m_scene.camera.scale();
}

void Canvas::ask(const std::vector<doc::Id>& ids) {
    if (IdSet(ids.begin(), ids.end()) != *m_scene.selection)
        emit selectAsked(ids);
}

void Canvas::selectAll() {
    leaveGesture();
    ask(index().all());
}

void Canvas::selectNone() {
    leaveGesture();
    ask({});
}

void Canvas::removeSelected() {
    if (const auto ids = takeSelected(); !ids.empty())
        emit removeAsked(ids);
}

void Canvas::selectOnly(const IdSet& ids) {
    leaveGesture();
    ask(index().among(ids));
}

void Canvas::reveal(const geom::Bounds& area) {
    if (area.empty())
        return;
    const geom::Vec2 low = m_scene.camera.toSheet({0.0, double(height())});
    const geom::Vec2 high = m_scene.camera.toSheet({double(width()), 0.0});
    if (area.min.x >= low.x && area.min.y >= low.y && area.max.x <= high.x && area.max.y <= high.y)
        return;
    Camera camera = m_scene.camera;
    camera.fitArea(area, size());
    setCamera(camera);
}

void Canvas::show(geom::Vec2 place) {
    const QPointF at = m_scene.camera.toCanvas(place);
    // Not at the very edge, where its circle would be cut off.
    constexpr double kEdge = 2.0 * kPlaceRadius;
    if (QRectF(rect()).adjusted(kEdge, kEdge, -kEdge, -kEdge).contains(at))
        return;
    Camera camera = m_scene.camera;
    camera.pan(QRectF(rect()).center() - at);
    setCamera(camera);
}

void Canvas::lookCloser(geom::Vec2 place) {
    const geom::Vec2 around{kLookAround, kLookAround};
    geom::Bounds area;
    area.include(place - around);
    area.include(place + around);
    Camera camera = m_scene.camera;
    camera.fitArea(area, size());
    setCamera(camera);
}

void Canvas::setPlaces(std::vector<geom::Vec2> places) {
    m_places = std::move(places);
    update();
}

std::vector<doc::Id> Canvas::selectedHere() {
    return index().among(*m_scene.selection);
}

std::vector<doc::Id> Canvas::takeSelected() {
    leaveGesture();
    return selectedHere();
}

void Canvas::press(const QMouseEvent& event) {
    // One whose release never came, or keys that are still held.
    leaveGesture();
    const geom::Vec2 point = m_scene.camera.toSheet(event.position());
    m_press = {point,
               event.position(),
               event.position(),
               index().at(point, reach()),
               false,
               event.modifiers().testFlag(Qt::ShiftModifier)};
    m_gesture = Gesture::Press;
    emit gestureBegan();
    if (m_press.isAdding)
        return;
    m_press.isMove = m_press.hit.has_value();
    // Another object in front must not stop someone from moving what is selected.
    if (m_press.hit && !index().at(point, reach(), m_scene.selection.get()))
        ask({*m_press.hit});
}

void Canvas::drag(const QMouseEvent& event) {
    m_press.to = event.position();
    if (m_gesture == Gesture::None || m_gesture == Gesture::Nudge) {
        const bool isOver =
            index()
                .at(m_scene.camera.toSheet(event.position()), reach(), m_scene.selection.get())
                .has_value();
        if (std::exchange(m_isOverSelected, isOver) != isOver)
            showCursor();
        return;
    }
    if (m_gesture == Gesture::Press) {
        const QPointF way = event.position() - m_press.at;
        if (std::hypot(way.x(), way.y()) < kDragFrom)
            return;
        m_moving = m_press.isMove ? index().among(*m_scene.selection) : std::vector<doc::Id>();
        m_gesture = m_moving.empty() ? Gesture::Frame : Gesture::Move;
        if (m_gesture == Gesture::Move) {
            m_held = IdSet(m_moving.begin(), m_moving.end());
            if (const auto grip = index().grip(m_press.from, reach(), m_held))
                m_grip = grip->point;
        }
        showCursor();
    }
    if (m_gesture == Gesture::Move)
        moveTo(event.position(), event.modifiers().testFlag(Qt::ControlModifier));
    else
        update();
}

void Canvas::release(const QMouseEvent& event) {
    switch (m_gesture) {
    case Gesture::None:
    case Gesture::Nudge:
        return;
    case Gesture::Press:
        click();
        break;
    case Gesture::Frame:
        takeFrame(event.position());
        break;
    case Gesture::Move:
        finishMove();
        break;
    }
    endGesture();
}

void Canvas::click() {
    if (!m_press.isAdding)
        return ask(m_press.hit ? std::vector{*m_press.hit} : std::vector<doc::Id>());
    if (!m_press.hit)
        return;
    IdSet ids = *m_scene.selection;
    if (!ids.remove(*m_press.hit))
        ids.insert(*m_press.hit);
    ask({ids.begin(), ids.end()});
}

void Canvas::takeFrame(QPointF to) {
    geom::Bounds frame;
    frame.include(m_press.from);
    frame.include(m_scene.camera.toSheet(to));
    const bool isLeft = to.x() < m_scene.camera.toCanvas(m_press.from).x();
    const auto found =
        index().in(frame, isLeft ? SheetIndex::Take::Touched : SheetIndex::Take::Whole);
    IdSet ids = m_press.isAdding ? *m_scene.selection : IdSet();
    for (const doc::Id& id : found)
        ids.insert(id);
    ask({ids.begin(), ids.end()});
}

void Canvas::moveTo(QPointF to, bool isOther) {
    const geom::Vec2 by = m_scene.camera.toSheet(to) - m_press.from;
    std::optional<Snap> snap;
    if (m_grip && m_isSnapping != isOther)
        snap = index().snap(*m_grip + by, reach(), &m_held);
    setSnap(snap);
    setMoved(snap ? snap->point - *m_grip : rounded(by, m_scene.camera.scale()));
}

void Canvas::setSnap(const std::optional<Snap>& snap) {
    if (snap == m_snap)
        return;
    m_snap = snap;
    update();
}

void Canvas::setMoved(geom::Vec2 moved) {
    if (moved == m_scene.moved)
        return;
    m_scene.travel = m_scene.travel + (moved - m_scene.moved);
    m_scene.moved = moved;
    changed();
}

void Canvas::finishMove() {
    // From here on the view has it, and travel stays.
    const geom::Vec2 by = std::exchange(m_scene.moved, geom::Vec2{});
    if (by != geom::Vec2{})
        emit moveAsked(std::exchange(m_moving, {}), by);
    changed();
}

void Canvas::leaveGesture() {
    if (m_gesture == Gesture::None)
        return;
    if (m_gesture == Gesture::Nudge)
        finishMove();
    setMoved({});
    endGesture();
}

void Canvas::endGesture() {
    const bool wasFrame = m_gesture == Gesture::Frame;
    m_gesture = Gesture::None;
    m_moving.clear();
    m_held.clear();
    m_grip.reset();
    setSnap({});
    m_arrows.clear();
    showCursor();
    if (wasFrame)
        update();
    emit gestureEnded();
}

bool Canvas::nudge(const QKeyEvent& event) {
    int x = 0;
    int y = 0;
    switch (event.key()) {
    case Qt::Key_Left:
        x = -1;
        break;
    case Qt::Key_Right:
        x = 1;
        break;
    case Qt::Key_Up:
        y = 1;
        break;
    case Qt::Key_Down:
        y = -1;
        break;
    default:
        return false;
    }
    if (m_gesture == Gesture::None) {
        m_moving = index().among(*m_scene.selection);
        if (m_moving.empty())
            return false;
        m_gesture = Gesture::Nudge;
        m_nudgedX = 0;
        m_nudgedY = 0;
        emit gestureBegan();
    }
    if (m_gesture != Gesture::Nudge)
        return true; // the mouse has them
    int tenths = kTenths;
    if (event.modifiers() & (Qt::ControlModifier | Qt::AltModifier))
        tenths = 1;
    else if (event.modifiers() & Qt::ShiftModifier)
        tenths = 10 * kTenths;
    m_arrows.insert(event.key());
    m_nudgedX += x * tenths;
    m_nudgedY += y * tenths;
    setMoved({double(m_nudgedX) / kTenths, double(m_nudgedY) / kTenths});
    return true;
}

} // namespace hobel::shell
