// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "shell/canvas.h"
#include "shell/hand.h"
#include "shell/node_editor.h"

#include <QObject>
#include <QPointF>
#include <QSet>

#include <deque>
#include <functional>
#include <optional>
#include <vector>

namespace hobel::shell {

// Edits the nodes of one object in the picture. It works on a NodeEditor, which has what comes of
// it at once, and tells what is to be sent.
class NodeHand : public QObject, public Hand {
    Q_OBJECT
public:
    // Of this canvas from now on. It must live longer.
    explicit NodeHand(Canvas& canvas);
    ~NodeHand() override;

    const NodeEditor& editor() const { return m_editor; }
    // As those of the editor. What was asked for while it waited is done after it.
    void take(proto::DrawablePtr object);
    void setWaiting(bool isWaiting);
    bool hasNext() const { return !m_next.empty(); } // something that waits
    bool takeBackNext();                             // the last of it. False if nothing waits

    void act(NodeAction action);
    void moveTo(std::optional<double> x, std::optional<double> y);
    void cut(); // the outline, at the chosen nodes

    void press(const QMouseEvent& event) override;
    void move(const QMouseEvent& event) override;
    void release(const QMouseEvent& event) override;
    void doubleClick(const QMouseEvent& event) override;
    void pointerLeft() override;
    bool keyPress(const QKeyEvent& event) override;
    bool keyRelease(const QKeyEvent& event) override;
    void leave() override;
    void selectAll() override;
    void selectNone() override;
    void removeSelected() override;
    void paint(QPainter& painter) const override;
    Qt::CursorShape cursor() const override;

signals:
    // Around everything that belongs to one movement of the mouse or one held key.
    void began();
    void ended();
    // What is chosen, or where it is.
    void changed();
    void edited(const hobel::shell::NodeEdit& edit);
    void cutAsked(const std::vector<hobel::geom::Vec2>& places);
    void left();

private:
    enum class Doing {
        Nothing,
        Press, // the button is down, and has not moved far enough to mean anything
        Frame, // around nodes
        Drag,
        Nudge // with the arrow keys
    };
    // Now, or once it does not wait any more.
    void inTurn(std::function<void()> what);
    void finish(const std::optional<NodeEdit>& edit);
    void dragTo(QPointF at);
    void done(Doing what, QPointF at);
    void click();
    void addAt(geom::Vec2 point);
    void nudge(const QKeyEvent& event);
    void look(QPointF at); // what the pointer is over
    void showChange();
    void paintSegments(QPainter& painter) const;
    void paintHandles(QPainter& painter) const;
    void paintNodes(QPainter& painter) const;

    Canvas& m_canvas;
    NodeEditor m_editor;
    bool m_isWaiting = false;
    std::deque<std::function<void()>> m_next;

    Doing m_doing = Doing::Nothing;
    struct {
        QPointF at; // on the canvas
        geom::Vec2 from;
        NodeEditor::Spot spot;
        bool isAdding = false;  // to what is chosen
        bool wasChosen = false; // the spot
    } m_press;
    QPointF m_to;           // where the pointer is in a drag
    bool m_isOther = false; // Ctrl is held: it snaps if it would not, and the other way round
    bool m_isAlone = false; // Shift is
    QSet<int> m_arrows;     // that are held
    // Whole tenths of a mm, as many steps of 0.1 do not add up to a round number.
    int m_nudgedX = 0;
    int m_nudgedY = 0;
    std::optional<QPointF> m_pointer; // while it is over the canvas
    NodeEditor::Spot m_over;
};

} // namespace hobel::shell
