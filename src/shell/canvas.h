// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "shell/frame_maker.h"

#include <QWidget>

#include <map>
#include <optional>

namespace hobel::shell {

// Shows one sheet of a project. The wheel zooms, the middle button or the space bar with the
// left one moves the sheet.
class Canvas : public QWidget {
    Q_OBJECT
public:
    explicit Canvas(QWidget* parent = nullptr);

    // A sheet that was shown before comes back as it was left.
    void show(proto::ViewPtr view, const doc::Id& sheet);
    const doc::Id& sheet() const { return m_scene.sheet; }

    const Camera& camera() const { return m_scene.camera; }
    void zoomBy(double factor); // around the middle
    void fitSheet();

    // False while the picture is an older one, moved to where the sheet is now.
    bool isSharp() const { return m_isSharp; }

    QSize sizeHint() const override { return {900, 600}; }

signals:
    void pointerMoved(hobel::geom::Vec2 point); // in mm
    void pointerLeft();
    void cameraChanged();
    void sharpened();

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    bool event(QEvent* event) override;

private:
    void setCamera(const Camera& camera);
    void changed(); // paint what there is and ask for a sharp picture
    void showCursor();

    Scene m_scene;
    // Where the other sheets were left.
    std::map<doc::Id, Camera> m_cameras;
    // Nobody has zoomed or moved yet, so the sheet stays fitted when the size changes.
    bool m_isFitted = true;
    std::optional<QPointF> m_dragged; // from here
    Qt::MouseButton m_dragButton = Qt::NoButton;
    bool m_hasSpace = false;

    std::optional<Frame> m_frame;
    bool m_isSharp = false;
    FrameMaker m_maker;
};

} // namespace hobel::shell
