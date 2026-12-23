// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "shell/sheet_painter.h"

#include <QColor>
#include <QImage>
#include <QObject>
#include <QThread>

#include <atomic>
#include <memory>
#include <optional>

namespace hobel::shell {

struct CanvasColours {
    QColor around{0xd8, 0xda, 0xdd};
    QColor sheet{Qt::white};
    QColor edge{0x80, 0x84, 0x88};

    friend bool operator==(const CanvasColours&, const CanvasColours&) = default;
};

// What is to be seen.
struct Scene {
    proto::ViewPtr view;
    doc::Id sheet;
    Camera camera;
    QRectF area; // of the canvas, in the pixels of the camera
    double pixelRatio = 1.0;
    CanvasColours colours;
};

struct Frame {
    Scene scene;
    QImage image;
};

// The sheet itself, without what is on it.
void paintEmptySheet(QPainter& painter, const Scene& scene);

// Paints in a thread of its own. A full sheet takes longer than the time between two pictures
// on the screen, and the window must not wait for it.
class FrameMaker : public QObject {
    Q_OBJECT
public:
    explicit FrameMaker(std::unique_ptr<SheetPainter> painter, QObject* parent = nullptr);
    ~FrameMaker() override;

    // Of several requests while one is being painted only the last one counts.
    void request(Scene scene);

signals:
    void made(const hobel::shell::Frame& frame);

private:
    void paintNext();

    std::atomic<bool> m_stop{false};
    std::optional<Scene> m_next;
    bool m_isPainting = false;
    // Only for the thread.
    std::unique_ptr<SheetPainter> m_painter;
    proto::ViewPtr m_shown;
    doc::Id m_shownSheet;

    QThread m_thread;
    QObject m_worker; // lives in the thread
};

} // namespace hobel::shell
