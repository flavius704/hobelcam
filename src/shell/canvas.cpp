// SPDX-License-Identifier: EUPL-1.2
#include "shell/canvas.h"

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

} // namespace

Canvas::Canvas(QWidget* parent) : QWidget(parent), m_maker(makeSheetPainter()) {
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setMinimumSize(100, 100);
    connect(&m_maker, &FrameMaker::made, this, [this](const Frame& frame) {
        // One of a sheet that is no longer shown.
        if (frame.scene.sheet != m_scene.sheet)
            return;
        m_frame = frame;
        m_isSharp = frame.scene.view == m_scene.view && frame.scene.camera == m_scene.camera &&
                    frame.scene.area == m_scene.area &&
                    frame.scene.pixelRatio == m_scene.pixelRatio;
        update();
        if (m_isSharp)
            emit sharpened();
    });
}

void Canvas::show(proto::ViewPtr view, const doc::Id& sheet) {
    m_scene.view = std::move(view);
    if (sheet != m_scene.sheet) {
        if (!m_scene.sheet.isEmpty() && !m_isFitted)
            m_cameras[m_scene.sheet] = m_scene.camera;
        m_scene.sheet = sheet;
        m_frame.reset();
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
    m_isSharp = false;
    m_maker.request(m_scene);
    update();
}

void Canvas::paintEvent(QPaintEvent* /*event*/) {
    QPainter painter(this);
    Scene now = m_scene;
    now.area = rect();
    paintEmptySheet(painter, now);
    if (!m_frame)
        return;
    const Scene& then = m_frame->scene;
    const QRectF place(now.camera.toCanvas(then.camera.toSheet(then.area.topLeft())),
                       now.camera.toCanvas(then.camera.toSheet(then.area.bottomRight())));
    if (then.camera.scale() == now.camera.scale())
        // On a pixel of the screen, or everything becomes blurred while it moves.
        painter.drawImage(QPointF(std::round(place.x() * then.pixelRatio) / then.pixelRatio,
                                  std::round(place.y() * then.pixelRatio) / then.pixelRatio),
                          m_frame->image);
    else
        painter.drawImage(place, m_frame->image);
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
    else
        setCursor(Qt::CrossCursor);
}

void Canvas::mousePressEvent(QMouseEvent* event) {
    const bool moves =
        event->button() == Qt::MiddleButton || (event->button() == Qt::LeftButton && m_hasSpace);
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
    emit pointerMoved(m_scene.camera.toSheet(event->position()));
}

void Canvas::mouseReleaseEvent(QMouseEvent* event) {
    if (!m_dragged || event->button() != m_dragButton)
        return;
    m_dragged.reset();
    showCursor();
}

void Canvas::leaveEvent(QEvent* /*event*/) {
    emit pointerLeft();
}

void Canvas::keyPressEvent(QKeyEvent* event) {
    if (event->key() != Qt::Key_Space)
        return QWidget::keyPressEvent(event);
    m_hasSpace = true;
    showCursor();
}

void Canvas::keyReleaseEvent(QKeyEvent* event) {
    if (event->key() != Qt::Key_Space)
        return QWidget::keyReleaseEvent(event);
    if (!event->isAutoRepeat())
        m_hasSpace = false;
    showCursor();
}

void Canvas::focusOutEvent(QFocusEvent* event) {
    // The release of the key goes to someone else.
    m_hasSpace = false;
    showCursor();
    QWidget::focusOutEvent(event);
}

} // namespace hobel::shell
