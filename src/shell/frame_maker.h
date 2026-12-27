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
    QColor mark{0x00, 0x78, 0xff}; // what is selected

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

    // Never null.
    SelectionPtr selection = std::make_shared<const IdSet>();
    // How the selected objects are moved, turned or sized in the picture, but not in the view yet.
    geom::Transform moved;
    // The same of all that a person has ever done to the selected objects with the mouse, also in
    // the view. Between two pictures of them it says where they went, wherever the view has them.
    geom::Transform travel;
};

// There are two pictures of a scene, one on the other. So a selection and a drag do not have
// to wait for all objects to be painted.
struct Frame {
    enum class Kind {
        Objects, // all of them, on the sheet
        Marks    // the selected ones once more, on nothing
    };
    Kind kind;
    Scene scene;
    QRectF area;  // what is in the image. It is part of that of the scene
    QImage image; // null if there is nothing
};

// Whether that picture of one scene is good for the other.
bool looksSame(Frame::Kind kind, const Scene& a, const Scene& b);

// The sheet itself, without what is on it.
void paintEmptySheet(QPainter& painter, const Scene& scene);

// Paints in a thread of its own. A full sheet takes longer than the time between two pictures
// on the screen, and the window must not wait for it.
class FrameMaker : public QObject {
    Q_OBJECT
public:
    explicit FrameMaker(std::unique_ptr<SheetPainter> painter, QObject* parent = nullptr);
    ~FrameMaker() override;

    // Of several requests while one is being painted only the last one counts. Makes only
    // those pictures that differ from the last ones, so these have to be kept.
    void request(Scene scene);

signals:
    void made(const hobel::shell::Frame& frame);

private:
    void paintNext();
    // In the thread.
    void paint(const Scene& scene);
    void paintObjects(const Scene& scene);
    void paintMarks(const Scene& scene);
    void deliver(Frame frame);

    std::atomic<bool> m_stop{false};
    std::optional<Scene> m_next;
    bool m_isPainting = false;
    // Only for the thread.
    std::unique_ptr<SheetPainter> m_painter;
    proto::ViewPtr m_shown;
    doc::Id m_shownSheet;
    std::optional<Scene> m_objects; // of the last picture of each kind
    std::optional<Scene> m_marks;

    QThread m_thread;
    QObject m_worker; // lives in the thread
};

} // namespace hobel::shell
