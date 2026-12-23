// SPDX-License-Identifier: EUPL-1.2
#include "shell/frame_maker.h"

#include <QPainter>

#include <algorithm>
#include <utility>

namespace hobel::shell {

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
        if (m_shown != scene.view || m_shownSheet != scene.sheet) {
            m_shown = scene.view;
            m_shownSheet = scene.sheet;
            m_painter->show(m_shown, m_shownSheet);
        }
        Frame frame{scene,
                    QImage((scene.area.size() * scene.pixelRatio).toSize(), QImage::Format_RGB32)};
        // Nothing if there was no memory for it. The canvas goes on with the last one.
        if (!frame.image.isNull()) {
            frame.image.setDevicePixelRatio(scene.pixelRatio);
            QPainter painter(&frame.image);
            painter.translate(-scene.area.topLeft());
            paintEmptySheet(painter, scene);
            m_painter->paint(painter, scene.camera, scene.area, m_stop);
        }
        if (m_stop)
            return;
        QMetaObject::invokeMethod(this, [this, frame = std::move(frame)] {
            m_isPainting = false;
            if (m_next)
                paintNext();
            if (!frame.image.isNull())
                emit made(frame);
        });
    });
}

} // namespace hobel::shell
