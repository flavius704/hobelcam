// SPDX-License-Identifier: EUPL-1.2
#include "shell/canvas.h"

#include "geom/compare.h"
#include "shell/snap_mark.h"

#include <QGuiApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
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
// How near to a line the pointer has to be, in pixels.
constexpr double kReach = 5.0;
constexpr int kFrameOpacity = 30; // of 255
constexpr int kTenths = 10;       // in a mm
// The circles around places to look at, in pixels, and how much is seen around one on each side
// when looking closer, in mm.
constexpr double kPlaceRadius = 9.0;
constexpr QColor kPlaceColour(220, 0, 90);
constexpr double kLookAround = 10.0;
constexpr QColor kPieceColour(230, 40, 0);
constexpr QColor kSideColour(0, 140, 60);
constexpr double kCornerMark = 5.0; // the radius
constexpr QColor kReferenceColour(200, 0, 160);
constexpr double kReferenceMark = 5.0;
constexpr double kHandleMark = 3.5; // half the side, or the radius

constexpr double kPointMark = 3.5; // half the side
// Of the size from the pointer.
constexpr QPointF kLabelFrom(16.0, 20.0);
constexpr double kLabelMargin = 3.0;

geom::Vec2 rounded(geom::Vec2 by, double perMm) {
    return {roundedTo(by.x, perMm), roundedTo(by.y, perMm)};
}

QTransform forPainter(const geom::Transform& way) {
    return {way.a, way.b, way.c, way.d, way.e, way.f};
}

// An arrow that goes round. None of those that come with the system does.
QCursor turnCursor() {
    constexpr int kSide = 24;
    constexpr double kRadius = 7.0;
    QPixmap picture(kSide, kSide);
    picture.fill(Qt::transparent);
    QPainter painter(&picture);
    painter.setRenderHint(QPainter::Antialiasing);
    const QPointF middle(kSide / 2.0, kSide / 2.0);
    QPainterPath arrow;
    const QRectF around(middle - QPointF(kRadius, kRadius), middle + QPointF(kRadius, kRadius));
    arrow.arcMoveTo(around, 0.0);
    arrow.arcTo(around, 0.0, 270.0);
    const QPointF tip = arrow.currentPosition();
    arrow.moveTo(tip + QPointF(-4.0, -4.0));
    arrow.lineTo(tip);
    arrow.lineTo(tip + QPointF(-4.0, 4.0));
    for (const QPen& pen : {QPen(Qt::white, 4.0), QPen(Qt::black, 1.8)}) {
        painter.setPen(pen);
        painter.drawPath(arrow);
    }
    painter.end();
    return QCursor(picture);
}

QCursor cursorOf(const Handle& handle) {
    switch (handle.kind) {
    case Handle::Kind::Turn: {
        static const QCursor turn = turnCursor();
        return turn;
    }
    case Handle::Kind::Point:
        return Qt::PointingHandCursor;
    case Handle::Kind::Size:
        break;
    }
    switch (handle.place) {
    case Anchor::Left:
    case Anchor::Right:
        return Qt::SizeHorCursor;
    case Anchor::Lower:
    case Anchor::Upper:
        return Qt::SizeVerCursor;
    case Anchor::LowerLeft:
    case Anchor::UpperRight:
        return Qt::SizeBDiagCursor;
    default:
        return Qt::SizeFDiagCursor;
    }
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
    forgetSent();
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
        m_sent.clear();
        m_drawnFrom.reset();
        if (m_drawing && m_drawing->giveUp())
            drawingMoved();
        if (!m_scene.sheet.isEmpty() && !m_isFitted)
            m_cameras[m_scene.sheet] = m_scene.camera;
        m_scene.sheet = sheet;
        m_places.clear();
        m_piece.reset();
        m_pointed = {};
        const auto known = m_cameras.find(sheet);
        m_isFitted = known == m_cameras.end();
        if (!m_isFitted)
            m_scene.camera = known->second;
    }
    if (m_isFitted)
        fitSheet();
    else
        changed();
    if (m_isPicking || m_isPointing)
        pointAgain();
    findLine();
}

void Canvas::findLine() {
    if (!m_drawing || !m_drawing->line())
        return;
    const auto line = index().now(*m_drawing->line());
    if (line == m_drawing->line())
        return;
    m_drawing->setLine(line);
    drawingMoved();
}

void Canvas::fitSheet() {
    const Camera before = m_scene.camera;
    m_isFitted = true;
    m_cameras.erase(m_scene.sheet);
    if (m_scene.view) {
        const auto sheet =
            std::ranges::find(m_scene.view->sheets, m_scene.sheet, &proto::ViewSheet::id);
        if (sheet != m_scene.view->sheets.end())
            m_scene.camera.fit(sheet->size, size());
    }
    followCamera(before);
    changed();
    emit cameraChanged();
}

void Canvas::setCamera(const Camera& camera) {
    if (camera == m_scene.camera)
        return;
    const Camera before = std::exchange(m_scene.camera, camera);
    m_isFitted = false;
    followCamera(before);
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
        paintFrame(painter, *m_objects, {}, {});
    if (m_marks && m_marks->scene.sheet == m_scene.sheet && !m_marks->image.isNull())
        paintFrame(painter, *m_marks, m_marks->scene.travel,
                   m_marks->scene.selection == m_scene.selection ? m_scene.travel : m_travelBefore);
    paintPlaces(painter);
    if (m_gesture == Gesture::Frame)
        paintSelectionFrame(painter);
    paintDrawing(painter);
    for (const geom::Contour& side : m_pointed.sides)
        paintOutline(painter, m_scene.camera, side, kSideColour);
    if (m_piece)
        paintOutline(painter, m_scene.camera, *m_piece, kPieceColour);
    if (m_pointed.corner) {
        painter.save();
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(kSideColour, 1.5));
        painter.setBrush(Qt::NoBrush);
        painter.drawEllipse(m_scene.camera.toCanvas(*m_pointed.corner), kCornerMark, kCornerMark);
        painter.restore();
    }
    paintHandles(painter);
    paintReference(painter);
    if (m_hand)
        m_hand->paint(painter);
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

void Canvas::paintReference(QPainter& painter) const {
    if (!m_reference)
        return;
    const QPointF at =
        m_scene.camera.toCanvas(m_pulledPoint ? *m_pulledPoint : m_scene.moved(*m_reference));
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setBrush(Qt::NoBrush);
    // Light below, as it often lies on an outline.
    for (const QPen& pen : {QPen(Qt::white, 3.5), QPen(kReferenceColour, 1.5)}) {
        painter.setPen(pen);
        painter.drawEllipse(at, kReferenceMark, kReferenceMark);
        for (const QPointF way : {QPointF(1, 0), QPointF(0, 1)})
            painter.drawLine(at - 1.6 * kReferenceMark * way, at + 1.6 * kReferenceMark * way);
    }
    painter.restore();
}

void Canvas::paintHandles(QPainter& painter) const {
    if (!m_box)
        return;
    const Camera& camera = m_scene.camera;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(m_scene.colours.mark, 1.0, Qt::DashLine));
    QPolygonF around;
    for (const Anchor place :
         {Anchor::LowerLeft, Anchor::LowerRight, Anchor::UpperRight, Anchor::UpperLeft})
        around << camera.toCanvas(
            m_scene.moved(placeOf(place, m_pulling ? m_pulling->box() : *m_box)));
    painter.drawPolygon(around);
    if (const auto shown = handles()) {
        painter.setPen(QPen(m_scene.colours.mark, 1.5));
        painter.setBrush(Qt::white);
        const QPointF half(kHandleMark, kHandleMark);
        for (const Handles::Place& place : shown->places(camera)) {
            if (place.handle.kind == Handle::Kind::Size)
                painter.drawRect(QRectF(place.at - half, place.at + half));
            else if (place.handle.kind == Handle::Kind::Turn)
                painter.drawEllipse(place.at, kHandleMark, kHandleMark);
        }
    }
    painter.restore();
}

void Canvas::paintDrawing(QPainter& painter) const {
    const Camera& camera = m_scene.camera;
    const QColor& colour = m_scene.colours.mark;
    const auto paint = [&](const std::optional<geom::Contour>& outline,
                           const std::optional<PlacedLetters>& letters) {
        if (outline)
            paintOutline(painter, camera, *outline, colour);
        if (letters)
            paintOutlines(painter, camera, letters->letters->contours, letters->at, colour);
    };
    for (const Sent& sent : m_sent)
        paint(sent.outline, sent.letters);
    if (!m_drawing)
        return;
    if (m_drawing->line())
        paintOutline(painter, camera, **m_drawing->line(), kPieceColour);
    paint(m_drawing->outline(), m_drawing->letters());
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(colour, 1.0));
    if (const auto handle = m_drawing->handle()) {
        const QPointF ends[] = {camera.toCanvas(handle->first), camera.toCanvas(handle->second)};
        painter.drawLine(ends[0], ends[1]);
        painter.setBrush(Qt::white);
        for (const QPointF end : ends)
            painter.drawEllipse(end, kPointMark, kPointMark);
    }
    if (const auto first = m_drawing->firstPoint()) {
        // Filled once a click there closes it.
        painter.setBrush(m_drawing->closesAt() ? QBrush(colour) : QBrush(Qt::white));
        const QPointF half(kPointMark, kPointMark);
        painter.drawRect(QRectF(camera.toCanvas(*first) - half, camera.toCanvas(*first) + half));
    }
    const QString size = m_drawing->followsPointer() ? m_drawing->sizeText() : QString();
    if (!size.isEmpty()) {
        const QFontMetricsF metrics(font());
        QRectF box(m_drawAt + kLabelFrom, metrics.size(Qt::TextSingleLine, size));
        box.adjust(-kLabelMargin, -kLabelMargin, kLabelMargin, kLabelMargin);
        // On the other side of the pointer where there is no room.
        if (geom::isExactlyLess(width(), box.right()))
            box.moveRight(m_drawAt.x() - kLabelFrom.x());
        if (geom::isExactlyLess(height(), box.bottom()))
            box.moveBottom(m_drawAt.y() - kLabelFrom.y());
        painter.setPen(QPen(palette().color(QPalette::ToolTipText), 1.0));
        painter.setBrush(palette().color(QPalette::ToolTipBase));
        painter.drawRect(box);
        painter.drawText(box, Qt::AlignCenter, size);
    }
    painter.restore();
}

void Canvas::paintFrame(QPainter& painter, const Frame& frame, const geom::Transform& before,
                        const geom::Transform& travelled) const {
    const Scene& then = frame.scene;
    // Turned or sized since, it is only good until there is a sharp one.
    if (!geom::isExactly(before.a, travelled.a) || !geom::isExactly(before.b, travelled.b) ||
        !geom::isExactly(before.c, travelled.c) || !geom::isExactly(before.d, travelled.d)) {
        const auto back = before.inverse();
        if (!back)
            return;
        painter.save();
        painter.setTransform(then.camera.transform().inverted() *
                                 forPainter(geom::compose(travelled, *back)) *
                                 m_scene.camera.transform(),
                             true);
        painter.drawImage(frame.area.topLeft(), frame.image);
        painter.restore();
        return;
    }
    const geom::Vec2 travel{travelled.e - before.e, travelled.f - before.f};
    const auto now = [&](QPointF p) {
        return m_scene.camera.toCanvas(then.camera.toSheet(p) + travel);
    };
    const QRectF place(now(frame.area.topLeft()), now(frame.area.bottomRight()));
    if (geom::isExactly(then.camera.scale(), m_scene.camera.scale()))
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
    // Or the menus would take the keyboard once it is let go, and end what is being pulled.
    if (event->type() == QEvent::ShortcutOverride && m_press.handle &&
        (m_gesture == Gesture::Pull || m_gesture == Gesture::Press) &&
        static_cast<QKeyEvent*>(event)->key() == Qt::Key_Alt) {
        event->accept();
        return true;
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
    else if (m_hand)
        setCursor(m_hand->cursor());
    else if (m_gesture == Gesture::Pull || (m_gesture == Gesture::Press && m_press.handle))
        setCursor(cursorOf(*m_press.handle));
    else if (m_gesture == Gesture::None && m_over && handles())
        setCursor(cursorOf(*m_over));
    else if (m_gesture == Gesture::None && m_takesClick)
        setCursor(Qt::PointingHandCursor);
    else if (m_gesture == Gesture::Move ||
             (m_gesture == Gesture::None && m_isOverSelected && !m_drawing && !m_isPicking))
        setCursor(Qt::SizeAllCursor);
    else
        setCursor(Qt::CrossCursor);
}

void Canvas::mousePressEvent(QMouseEvent* event) {
    const bool moves =
        event->button() == Qt::MiddleButton || (event->button() == Qt::LeftButton && m_hasSpace);
    if (!moves && event->button() == Qt::LeftButton) {
        m_isHeld = true;
        m_heldAt = event->position();
        m_wasLetGo = false;
        if (m_hand)
            return m_hand->press(*event);
        if (m_isPicking)
            return pick(event->position(), event->modifiers().testFlag(Qt::ControlModifier));
        m_wasTaken = false;
        if (m_isPointing && !event->modifiers().testFlag(Qt::ShiftModifier)) {
            // What the arrow keys did comes first.
            leaveGesture();
            m_pointer = event->position();
            pointAgain();
            m_wasTaken = m_takesClick;
            if (m_wasTaken)
                return pick(event->position());
        }
        return m_drawing ? drawPress(*event) : press(*event);
    }
    if (m_dragged || !moves)
        return;
    m_dragged = event->position();
    m_dragButton = event->button();
    showCursor();
}

geom::Vec2 Canvas::placeToPut() const {
    return m_scene.camera.toSheet(m_mouse.value_or(QRectF(rect()).center()));
}

void Canvas::enterEvent(QEnterEvent* event) {
    m_mouse = event->position();
}

void Canvas::mouseMoveEvent(QMouseEvent* event) {
    // One that is held outside the canvas still sends where it is.
    m_mouse = rect().contains(event->position().toPoint()) ? std::optional(event->position())
                                                           : std::nullopt;
    m_heldAt = event->position();
    if (m_dragged) {
        Camera camera = m_scene.camera;
        camera.pan(event->position() - *std::exchange(m_dragged, event->position()));
        setCamera(camera);
    }
    if (m_hand) {
        m_hand->move(*event);
    } else if (m_isPicking) {
        m_pointer = event->position();
        m_isPickOther = event->modifiers().testFlag(Qt::ControlModifier);
        pointAgain();
    } else if (m_drawing) {
        drawTo(event->position(), event->modifiers().testFlag(Qt::ControlModifier));
    } else {
        drag(*event);
        if (m_isPointing) {
            m_pointer = event->position();
            pointAgain();
        }
    }
    emit pointerMoved(m_snap ? m_snap->point : m_scene.camera.toSheet(event->position()));
}

bool Canvas::isChanging() const {
    if (m_gesture == Gesture::Nudge || (m_hand && m_hand->isNudging()))
        return true;
    return m_isHeld && (m_hand || (m_drawing && m_drawnFrom && m_isPulled) ||
                        m_gesture == Gesture::Move || m_gesture == Gesture::Pull);
}

void Canvas::letGo() {
    if (!m_isHeld)
        return;
    QMouseEvent release(QEvent::MouseButtonRelease, m_heldAt, mapToGlobal(m_heldAt), Qt::LeftButton,
                        Qt::NoButton, QGuiApplication::keyboardModifiers());
    mouseReleaseEvent(&release);
    m_isHeld = false;
    m_wasLetGo = true;
}

void Canvas::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && !(m_dragged && m_dragButton == Qt::LeftButton)) {
        if (std::exchange(m_wasLetGo, false))
            return;
        if (m_hand)
            m_hand->release(*event);
        else if (m_drawing)
            drawRelease(*event);
        else
            release(*event);
        m_isHeld = false;
        emit released();
        return;
    }
    if (!m_dragged || event->button() != m_dragButton)
        return;
    m_dragged.reset();
    showCursor();
}

void Canvas::mouseDoubleClickEvent(QMouseEvent* event) {
    if (m_hand && !m_hasSpace && event->button() == Qt::LeftButton)
        return m_hand->doubleClick(*event);
    // Its first click has done it, and what is there now is something that nobody has seen yet.
    if (m_isPicking && !m_hasSpace && event->button() == Qt::LeftButton)
        return;
    if (m_isPointing && m_wasTaken && !m_isHolding && !m_hasSpace &&
        event->button() == Qt::LeftButton)
        return;
    if (!m_drawing || m_hasSpace || event->button() != Qt::LeftButton) {
        mousePressEvent(event);
        if (!m_isPointing && m_gesture == Gesture::Press && m_press.isMove)
            emit openAsked();
        return;
    }
    // Its first click has done what one click does, and may have finished it.
    if (m_drawing->isBegun() && m_drawing->tool().hasPoints())
        finishDrawing();
    else if (m_drawing->isBegun())
        drawPress(*event);
}

void Canvas::leaveEvent(QEvent* /*event*/) {
    m_mouse.reset();
    if (m_hand)
        m_hand->pointerLeft();
    if (m_drawing || m_isPicking)
        setSnap({});
    if (m_drawing) {
        m_drawing->pointerLeft();
        drawingMoved();
    }
    m_pointer.reset();
    if (m_isPicking || m_isPointing)
        emit pointedNowhere();
    emit pointerLeft();
}

void Canvas::keyPressEvent(QKeyEvent* event) {
    if (m_hand && m_hand->keyPress(*event))
        return;
    if (m_drawing && m_gesture == Gesture::None && drawKey(*event))
        return;
    if (event->key() == Qt::Key_Escape) {
        if (m_gesture == Gesture::None) {
            if (m_isPicking || (m_isPointing && m_isHolding))
                emit pickingLeft();
            else
                selectNone();
            return;
        }
        // Also what the arrow keys did.
        setMoved({});
        return endGesture();
    }
    if (pullKey(*event, true))
        return;
    if (event->key() == Qt::Key_Control && m_isPicking) {
        m_isPickOther = true;
        return pointAgain();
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
    if (m_hand && m_hand->keyRelease(*event))
        return;
    if (m_gesture == Gesture::Nudge && !event->isAutoRepeat() && m_arrows.remove(event->key()) &&
        m_arrows.isEmpty())
        return leaveGesture();
    if (pullKey(*event, false))
        return;
    if (event->key() == Qt::Key_Control && m_isPicking) {
        m_isPickOther = false;
        return pointAgain();
    }
    if (event->key() == Qt::Key_Control && m_drawing)
        return drawTo(m_drawAt, false);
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
    m_drawnFrom.reset();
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
    emit chosen();
    if (IdSet(ids.begin(), ids.end()) != *m_scene.selection)
        emit selectAsked(ids);
}

void Canvas::selectAll() {
    if (m_hand)
        return m_hand->selectAll();
    leaveGesture();
    ask(index().all());
}

void Canvas::selectNone() {
    if (m_hand)
        return m_hand->selectNone();
    leaveGesture();
    ask({});
}

void Canvas::removeSelected() {
    if (m_hand)
        return m_hand->removeSelected();
    if (const auto ids = takeSelected(); !ids.empty())
        emit removeAsked(ids);
}

void Canvas::selectOnly(const IdSet& ids) {
    leaveGesture();
    if (const auto there = index().among(ids); IdSet(there.begin(), there.end()) != selection())
        emit selectAsked(there);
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
    const auto shown = handles();
    m_press = {point,
               event.position(),
               event.position(),
               index().at(point, reach()),
               false,
               event.modifiers().testFlag(Qt::ShiftModifier),
               shown ? shown->at(event.position(), m_scene.camera) : std::nullopt};
    m_gesture = Gesture::Press;
    emit gestureBegan();
    if (m_press.handle)
        return showCursor();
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
        const auto shown = handles();
        const auto over = shown ? shown->at(event.position(), m_scene.camera) : std::nullopt;
        const bool isSame = isOver == m_isOverSelected && over == m_over;
        m_isOverSelected = isOver;
        m_over = over;
        if (!isSame)
            showCursor();
        return;
    }
    if (m_gesture == Gesture::Press) {
        const QPointF way = event.position() - m_press.at;
        if (geom::isExactlyLess(std::hypot(way.x(), way.y()), kDragFrom))
            return;
        const auto shown = m_press.handle ? handles() : std::nullopt;
        if (m_press.handle && !shown)
            return; // what it was on is gone meanwhile
        m_moving =
            m_press.isMove || shown ? index().among(*m_scene.selection) : std::vector<doc::Id>();
        m_gesture = shown ? Gesture::Pull : m_moving.empty() ? Gesture::Frame : Gesture::Move;
        m_pulling = shown;
        if (shown)
            m_held = IdSet(m_moving.begin(), m_moving.end());
        if (m_gesture == Gesture::Move) {
            m_held = IdSet(m_moving.begin(), m_moving.end());
            if (const auto grip = index().grip(m_press.from, reach(), m_held))
                m_grip = grip->point;
        }
        showCursor();
    }
    if (m_gesture == Gesture::Move)
        moveTo(event.position(), event.modifiers().testFlag(Qt::ControlModifier));
    else if (m_gesture == Gesture::Pull)
        pullTo(event.position(), event.modifiers());
    else
        update();
}

void Canvas::release(const QMouseEvent& event) {
    switch (m_gesture) {
    case Gesture::None:
    case Gesture::Nudge:
        return;
    case Gesture::Press:
        if (!m_press.handle)
            click();
        break;
    case Gesture::Frame:
        takeFrame(event.position());
        break;
    case Gesture::Move:
        finishMove();
        break;
    case Gesture::Pull:
        finishPull();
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
    moveBy(snap ? snap->point - *m_grip : rounded(by, m_scene.camera.stepsPerMm()));
}

// ---- Pulling at a handle

void Canvas::setBox(const std::optional<geom::Bounds>& box) {
    if (box == m_box)
        return;
    m_box = box;
    m_over.reset();
    showCursor();
    update();
}

std::optional<Handles> Canvas::handles() const {
    if (!m_box || !m_reference || m_isPicking || m_hand || m_drawing ||
        m_gesture == Gesture::Move || m_gesture == Gesture::Nudge || m_gesture == Gesture::Pull)
        return std::nullopt;
    return Handles(*m_box, *m_reference);
}

std::optional<geom::Vec2> Canvas::pulledPoint() const {
    if (m_gesture != Gesture::Pull || !m_pulling)
        return std::nullopt;
    return m_pulledPoint ? *m_pulledPoint : m_scene.moved(m_pulling->point());
}

void Canvas::pullTo(QPointF to, Qt::KeyboardModifiers held) {
    const Handle& handle = *m_press.handle;
    const bool isPoint = handle.kind == Handle::Kind::Point;
    geom::Vec2 from = m_press.from;
    geom::Vec2 wanted = m_scene.camera.toSheet(to);
    std::optional<double> perMm = m_scene.camera.stepsPerMm();
    std::optional<Snap> snap;
    if (const auto place = m_pulling->held(handle)) {
        // The pointer is beside it.
        wanted = *place + (wanted - from);
        from = *place;
        // The point may well be on the selected objects.
        if (m_isSnapping != held.testFlag(Qt::ControlModifier))
            snap = index().snap(wanted, reach(), isPoint ? nullptr : &m_held);
    }
    setSnap(snap);
    if (isPoint) {
        m_pulledPoint = snap ? snap->point : rounded(wanted, *perMm);
        update();
        emit pulled();
        return;
    }
    if (snap) {
        wanted = snap->point;
        perMm.reset();
    }
    const auto pull =
        m_pulling->pull(handle, from, wanted,
                        {.isProportional = m_isProportional != held.testFlag(Qt::ShiftModifier),
                         .isStepped = held.testFlag(Qt::ShiftModifier),
                         .isAboutPoint = held.testFlag(Qt::AltModifier)},
                        perMm);
    if (!pull || pull == m_pull)
        return;
    m_pull = pull;
    setMoved(pull->transform());
    emit pulled();
}

bool Canvas::pullKey(const QKeyEvent& event, bool isDown) {
    if (m_gesture != Gesture::Pull)
        return false;
    // The event says what was held before it.
    Qt::KeyboardModifiers held = event.modifiers();
    switch (event.key()) {
    case Qt::Key_Shift:
        held.setFlag(Qt::ShiftModifier, isDown);
        break;
    case Qt::Key_Control:
        held.setFlag(Qt::ControlModifier, isDown);
        break;
    case Qt::Key_Alt:
        held.setFlag(Qt::AltModifier, isDown);
        break;
    default:
        return false;
    }
    pullTo(m_press.to, held);
    return true;
}

void Canvas::finishPull() {
    if (m_pulledPoint)
        emit referenceAsked(*m_pulledPoint);
    if (!m_pull)
        return;
    takeMoved();
    if (!m_pull->isNothing() && !m_moving.empty())
        emit pullAsked(std::exchange(m_moving, {}), *m_pull, m_pulling->box());
    changed();
}

void Canvas::setSnap(const std::optional<Snap>& snap) {
    if (snap == m_snap)
        return;
    m_snap = snap;
    update();
}

void Canvas::setMoved(const geom::Transform& moved) {
    if (moved == m_scene.moved)
        return;
    m_scene.travel = geom::compose(moved, m_settled);
    m_scene.moved = moved;
    changed();
}

geom::Transform Canvas::takeMoved() {
    m_settled = m_scene.travel;
    return std::exchange(m_scene.moved, geom::Transform{});
}

void Canvas::finishMove() {
    const geom::Transform way = takeMoved();
    if (const geom::Vec2 by{way.e, way.f}; by != geom::Vec2{})
        emit moveAsked(std::exchange(m_moving, {}), by);
    changed();
}

void Canvas::leaveGesture() {
    if (m_hand)
        return m_hand->leave();
    if (m_gesture == Gesture::None)
        return;
    if (m_gesture == Gesture::Nudge)
        finishMove();
    setMoved({});
    endGesture();
}

void Canvas::endGesture() {
    const bool wasFrame = m_gesture == Gesture::Frame;
    const bool wasPull = m_gesture == Gesture::Pull;
    m_press.handle.reset();
    m_pulling.reset();
    m_pull.reset();
    m_pulledPoint.reset();
    m_gesture = Gesture::None;
    m_moving.clear();
    m_held.clear();
    m_grip.reset();
    setSnap({});
    m_arrows.clear();
    showCursor();
    if (wasFrame || wasPull)
        update();
    emit gestureEnded();
    if (wasPull)
        emit pulled();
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
        if (m_moving.empty() && !(m_isAwaiting && m_isAwaiting()))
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
    moveBy({double(m_nudgedX) / kTenths, double(m_nudgedY) / kTenths});
    return true;
}

// ---- Drawing

void Canvas::setDrawTool(const DrawTool* tool, std::vector<double> numbers) {
    leaveGesture();
    setSnap({});
    m_drawnFrom.reset();
    if (tool)
        m_drawing.emplace(*tool, std::move(numbers));
    else
        m_drawing.reset();
    showCursor();
    drawingMoved();
}

void Canvas::drawingMoved() {
    update();
    emit drawingChanged();
}

std::optional<Snap> Canvas::snapFor(geom::Vec2 point, bool isOther) {
    if (m_isSnapping == isOther)
        return std::nullopt;
    return index().snap(point, reach());
}

Drawing::Pointer Canvas::pointAt(QPointF at, bool isOther) {
    const geom::Vec2 point = m_scene.camera.toSheet(at);
    if (m_drawing->tool().shape == DrawTool::Shape::CurveText) {
        setSnap({});
        return {point, m_scene.camera.stepsPerMm(), index().lineAt(point, reach())};
    }
    std::optional<Snap> snap;
    // The first point first, as closing it takes the very same place.
    if (const auto first = m_drawing->closesAt();
        first && geom::isExactlyAtMost(geom::distance(*first, point), reach()))
        snap = Snap{Snap::Kind::End, *first};
    else
        snap = snapFor(point, isOther);
    setSnap(snap);
    if (snap)
        return {snap->point};
    return {point, m_scene.camera.stepsPerMm()};
}

void Canvas::drawPress(const QMouseEvent& event) {
    leaveGesture();
    if (!m_canDraw) {
        emit drawBlocked();
        return;
    }
    m_drawAt = event.position();
    m_isDrawnOther = event.modifiers().testFlag(Qt::ControlModifier);
    m_drawnFrom = m_drawAt;
    m_isPulled = false;
    if (m_drawing->press(pointAt(m_drawAt, m_isDrawnOther)))
        finishDrawing();
    drawingMoved();
}

void Canvas::followCamera(const Camera& before) {
    // The pointer stays, so it is over another place now.
    if (m_scene.camera != before)
        pointAgain();
}

void Canvas::pointAgain() {
    if (m_isPointing) {
        if (!m_pointer)
            emit pointedNowhere();
        else if (m_gesture == Gesture::None)
            emit pointedAt(m_scene.camera.toSheet(*m_pointer));
        return;
    }
    if (m_isPicking) {
        if (!m_pointer) {
            if (m_piece)
                emit pointedNowhere(); // it was still needed when the pointer left
            return;
        }
        const geom::Vec2 point = m_scene.camera.toSheet(*m_pointer);
        if (m_picksSnap)
            setSnap(snapFor(point, m_isPickOther));
        emit pointedAt(point);
        return;
    }
    // Without a pointer there are only numbers.
    if (m_drawing && m_drawing->followsPointer() && m_drawing->hasPointer())
        drawTo(m_drawAt, m_isDrawnOther);
}

void Canvas::drawTo(QPointF to, bool isOther) {
    m_drawAt = to;
    m_isDrawnOther = isOther;
    const Drawing::Pointer pointer = pointAt(to, isOther);
    if (m_drawnFrom) {
        const QPointF way = to - *m_drawnFrom;
        m_isPulled = m_isPulled || geom::isExactlyAtMost(kDragFrom, std::hypot(way.x(), way.y()));
    }
    if (!m_drawing->followsPointer())
        return;
    if (m_drawnFrom && m_drawing->tool().shape == DrawTool::Shape::Curve) {
        if (m_isPulled)
            m_drawing->pull(pointer);
    } else {
        m_drawing->moveTo(pointer);
    }
    drawingMoved();
}

void Canvas::drawRelease(const QMouseEvent& event) {
    if (!m_drawnFrom)
        return;
    drawTo(event.position(), event.modifiers().testFlag(Qt::ControlModifier));
    m_drawnFrom.reset();
    // Otherwise it was a click, and another one gives the other end.
    if (!m_isPulled || !m_drawing->isBegun() || m_drawing->isEndSet() ||
        m_drawing->tool().shape == DrawTool::Shape::Curve)
        return;
    if (m_drawing->press(
            pointAt(event.position(), event.modifiers().testFlag(Qt::ControlModifier))))
        finishDrawing();
    drawingMoved();
}

bool Canvas::drawKey(const QKeyEvent& event) {
    switch (event.key()) {
    case Qt::Key_Escape:
        escapeDrawing();
        return true;
    case Qt::Key_Return:
    case Qt::Key_Enter:
        if (m_drawing->isBegun())
            finishDrawing();
        return true;
    case Qt::Key_Backspace:
        takeBackPoint();
        return true;
    case Qt::Key_Control:
        drawTo(m_drawAt, true);
        return true;
    case Qt::Key_Left:
    case Qt::Key_Right:
    case Qt::Key_Up:
    case Qt::Key_Down:
        // What is selected is the object from before, and nobody has that in mind now.
        return m_drawing->isBegun();
    default:
        break;
    }
    const QString typed = event.text();
    if (typed.size() != 1 || !QStringLiteral("0123456789-.,").contains(typed))
        return false;
    emit numberBegun(typed);
    return true;
}

void Canvas::typeNumber(std::size_t field, std::optional<double> number) {
    if (!m_drawing)
        return;
    m_drawing->type(field, number);
    drawingMoved();
}

void Canvas::takeBackNumber(std::size_t field, double shown) {
    if (!m_drawing)
        return;
    m_drawing->takeBack(field, shown);
    drawingMoved();
}

void Canvas::write(const Lettering& lettering) {
    if (!m_drawing)
        return;
    m_drawing->write(lettering);
    drawingMoved();
}

void Canvas::setLetters(std::shared_ptr<const Letters> letters) {
    if (!m_drawing)
        return;
    m_drawing->setLetters(std::move(letters));
    drawingMoved();
}

void Canvas::setGroup(std::optional<doc::Id> group) {
    if (!m_drawing || m_drawing->group() == group)
        return;
    m_drawing->setGroup(std::move(group));
    drawingMoved();
}

void Canvas::addPoint() {
    if (!m_drawing)
        return;
    if (!m_canDraw)
        emit drawBlocked();
    else if (m_drawing->addPoint())
        finishDrawing();
    drawingMoved();
}

void Canvas::finishDrawing() {
    const auto call = m_drawing ? m_drawing->call() : std::nullopt;
    if (!call) {
        // The click has taken the keyboard, and what is typed next would be shortcuts.
        if (m_drawing && m_drawing->tool().isText())
            emit textMissed();
        return;
    }
    if (!m_canDraw) {
        emit drawBlocked();
        return;
    }
    m_drawnFrom.reset();
    m_sent.push_back(
        {++m_lastSent, call->outline, call->letters, std::nullopt, m_drawing->ifRefused()});
    m_drawing->made();
    drawingMoved();
    emit drawAsked(*call, m_lastSent);
}

bool Canvas::takeBackPoint() {
    if (!m_drawing || !m_drawing->takeBackPoint())
        return false;
    m_drawnFrom.reset();
    drawingMoved();
    return true;
}

void Canvas::escapeDrawing() {
    if (!m_drawing)
        return;
    m_drawnFrom.reset();
    if (m_drawing->giveUp())
        drawingMoved();
    else
        emit drawingLeft();
}

std::optional<Drawing> Canvas::sentDrawing(int number) const {
    const auto sent = std::ranges::find(m_sent, number, &Sent::number);
    return sent == m_sent.end() ? std::nullopt : sent->ifRefused;
}

// Not if there is something new already. Only a text is more than its numbers.
bool Canvas::bringBack(const Drawing& before) {
    if (!m_drawing || &m_drawing->tool() != &before.tool() || m_drawing->isBegun() ||
        (m_drawing->isAnyTyped() && !before.hasText()) || m_drawing->hasText())
        return false;
    // The boxes may say something else about its letters by now.
    const Drawing now = *std::exchange(m_drawing, before);
    Lettering lettering = now.lettering();
    lettering.text = before.lettering().text;
    m_drawing->typeAsIn(now);
    m_drawing->write(lettering);
    m_drawing->setGroup(now.group());
    pointAgain(); // the mouse may have moved since
    findLine();
    drawingMoved();
    return true;
}

bool Canvas::drawn(int number, std::optional<std::int64_t> revision) {
    const auto sent = std::ranges::find(m_sent, number, &Sent::number);
    if (sent == m_sent.end())
        return false;
    bool isBack = false;
    if (revision) {
        sent->revision = revision;
    } else {
        const std::optional<Drawing> before = std::move(sent->ifRefused);
        m_sent.erase(sent);
        isBack = before && bringBack(*before);
    }
    forgetSent();
    update();
    return isBack;
}

void Canvas::forgetDrawn() {
    m_sent.clear();
    update();
}

void Canvas::forgetSent() {
    if (!m_objects || !m_objects->scene.view)
        return;
    const std::int64_t shown = m_objects->scene.view->revision;
    std::erase_if(m_sent,
                  [&](const Sent& sent) { return sent.revision && *sent.revision <= shown; });
}

// ---- A hand

void Canvas::setHand(Hand* hand) {
    // Not that of the old one, which may be going away.
    m_hand = nullptr;
    leaveGesture();
    setSnap({});
    m_hand = hand;
    showCursor();
    update();
}

// ---- Picking

void Canvas::setPicking(bool isPicking, bool snaps) {
    leaveGesture();
    // Not one of a drawing.
    if (m_isPicking)
        setSnap({});
    m_isPicking = isPicking;
    m_picksSnap = snaps;
    m_isPickOther = false;
    m_pointer.reset();
    setPiece({});
    showCursor();
}

void Canvas::setPointing(bool isPointing) {
    m_isPointing = isPointing;
    m_isHolding = false;
    m_wasTaken = false;
    m_pointer.reset();
    setPiece({});
    setMarks({});
    setTakesClick(false);
}

void Canvas::setTakesClick(bool takesClick) {
    if (std::exchange(m_takesClick, takesClick) != takesClick)
        showCursor();
}

void Canvas::setMarks(Marks marks) {
    if (marks == m_pointed)
        return;
    m_pointed = std::move(marks);
    update();
}

void Canvas::setReference(std::optional<geom::Vec2> point) {
    if (point == m_reference)
        return;
    m_reference = point;
    update();
}

void Canvas::pick(QPointF at, bool isOther) {
    leaveGesture();
    m_pointer = at;
    const geom::Vec2 point = m_scene.camera.toSheet(at);
    if (!m_isPicking || !m_picksSnap) {
        emit picked(point);
        return;
    }
    const auto snap = snapFor(point, isOther);
    emit picked(snap ? snap->point : rounded(point, m_scene.camera.stepsPerMm()));
}

void Canvas::setPiece(std::optional<geom::Contour> piece) {
    if (piece == m_piece)
        return;
    m_piece = std::move(piece);
    update();
}

} // namespace hobel::shell
