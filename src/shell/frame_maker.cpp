// SPDX-License-Identifier: EUPL-1.2
#include "shell/frame_maker.h"

#include "geom/compare.h"

#include <QPainter>

#include <algorithm>
#include <utility>

namespace hobel::shell {
namespace {

// For the width of the marks, in pixels.
constexpr double kAround = 4.0;

} // namespace

bool looksSame(Frame::Kind kind, const Scene& a, const Scene& b) {
    return a.view == b.view && a.sheet == b.sheet && a.camera == b.camera && a.area == b.area &&
           geom::isExactly(a.pixelRatio, b.pixelRatio) && a.colours == b.colours &&
           (kind == Frame::Kind::Objects || (a.selection == b.selection && a.moved == b.moved));
}

void paintEmptySheet(QPainter& painter, const Scene& scene) {
    painter.fillRect(scene.area, scene.colours.around);
    if (!scene.view)
        return;
    const auto sheet = std::ranges::find(scene.view->sheets, scene.sheet, &proto::ViewSheet::id);
    if (sheet == scene.view->sheets.end())
        return;
    const QRectF whole(scene.camera.toCanvas({0.0, sheet->size.height}),
                       scene.camera.toCanvas({sheet->size.width, 0.0}));
    // A large sheet from near is larger than what a painter can count.
    const QRectF part = whole & scene.area.adjusted(-2.0, -2.0, 2.0, 2.0);
    if (part.isEmpty())
        return;
    painter.fillRect(part, scene.colours.sheet);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(scene.colours.edge);
    painter.drawRect(part);
}

FrameMaker::FrameMaker(std::unique_ptr<SheetPainter> painter, QObject* parent)
    : QObject(parent), m_painter(std::move(painter)) {
    m_worker.moveToThread(&m_thread);
    m_thread.setObjectName(QStringLiteral("canvas"));
    m_thread.start(QThread::LowPriority);
}

FrameMaker::~FrameMaker() {
    m_stop = true;
    m_thread.quit();
    m_thread.wait();
}

void FrameMaker::request(Scene scene) {
    m_next = std::move(scene);
    if (!m_isPainting)
        paintNext();
}

void FrameMaker::paintNext() {
    m_isPainting = true;
    QMetaObject::invokeMethod(&m_worker, [this, scene = *std::exchange(m_next, std::nullopt)] {
        paint(scene);
        if (m_stop)
            return;
        QMetaObject::invokeMethod(this, [this] {
            m_isPainting = false;
            if (m_next)
                paintNext();
        });
    });
}

// ---- In the thread

void FrameMaker::paint(const Scene& scene) {
    if (m_shown != scene.view || m_shownSheet != scene.sheet) {
        m_shown = scene.view;
        m_shownSheet = scene.sheet;
        m_painter->show(m_shown, m_shownSheet);
    }
    // The marks first. They are what follows the hand, and there are mostly few of them.
    if (!m_marks || !looksSame(Frame::Kind::Marks, *m_marks, scene))
        paintMarks(scene);
    if (!m_stop && (!m_objects || !looksSame(Frame::Kind::Objects, *m_objects, scene)))
        paintObjects(scene);
}

void FrameMaker::paintObjects(const Scene& scene) {
    Frame frame{Frame::Kind::Objects, scene, scene.area,
                QImage((scene.area.size() * scene.pixelRatio).toSize(), QImage::Format_RGB32)};
    // Nothing if there was no memory for it. The canvas goes on with the last one.
    if (frame.image.isNull())
        return;
    frame.image.setDevicePixelRatio(scene.pixelRatio);
    {
        QPainter painter(&frame.image);
        painter.translate(-scene.area.topLeft());
        paintEmptySheet(painter, scene);
        m_painter->paint(painter, scene.camera, scene.area, m_stop);
    }
    m_objects = scene;
    deliver(std::move(frame));
}

void FrameMaker::paintMarks(const Scene& scene) {
    Frame frame{Frame::Kind::Marks, scene, {}, {}};
    const geom::Bounds bounds = m_painter->boundsOf(*scene.selection);
    if (!bounds.empty()) {
        geom::Bounds around;
        for (const geom::Vec2 corner :
             {bounds.min, bounds.max, geom::Vec2{bounds.min.x, bounds.max.y},
              geom::Vec2{bounds.max.x, bounds.min.y}})
            around.include(scene.moved(corner));
        const QRectF whole(scene.camera.toCanvas({around.min.x, around.max.y}),
                           scene.camera.toCanvas({around.max.x, around.min.y}));
        // Only that much, as it is laid over the other picture at every step of a drag.
        const QRectF part = whole.adjusted(-kAround, -kAround, kAround, kAround) & scene.area;
        if (!part.isEmpty())
            frame.area = QRectF(part.toAlignedRect()) & scene.area;
    }
    if (!frame.area.isEmpty()) {
        frame.image = QImage((frame.area.size() * scene.pixelRatio).toSize(),
                             QImage::Format_ARGB32_Premultiplied);
        if (frame.image.isNull())
            return;
        frame.image.setDevicePixelRatio(scene.pixelRatio);
        frame.image.fill(Qt::transparent);
        QPainter painter(&frame.image);
        painter.translate(-frame.area.topLeft());
        m_painter->paintMarks(painter, scene.camera, frame.area,
                              {scene.selection, scene.moved, scene.colours.mark}, m_stop);
    }
    m_marks = scene;
    deliver(std::move(frame));
}

void FrameMaker::deliver(Frame frame) {
    if (!m_stop)
        QMetaObject::invokeMethod(this, [this, frame = std::move(frame)] { emit made(frame); });
}

} // namespace hobel::shell
