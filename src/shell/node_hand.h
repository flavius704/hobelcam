// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "shell/canvas.h"
#include "shell/hand.h"
#include "shell/node_editors.h"

#include <QObject>
#include <QPointF>
#include <QSet>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace hobel::shell {

// Edits the nodes of one object in the picture. It works on a NodeEditor, which has what comes of
// it at once, and tells what is to be sent.
class NodeHand : public QObject, public Hand {
    Q_OBJECT
public:
    // Does something now, or once what is still on its way is there. Nothing of it may be left when
    // this hand goes.
    using InTurn = std::function<void(std::function<void()> what)>;

    // Does something behind the orders that wait, but does not wait for the picture. An order is
    // about what was chosen when it was given.
    using AfterOrders = InTurn;

    // Whether the picture is older than what the next command will find. The numbers of nodes
    // could mean others by then.
    using IsBehind = std::function<bool()>;

    // Of this canvas from now on. It must live longer.
    NodeHand(Canvas& canvas, InTurn inTurn, AfterOrders afterOrders, IsBehind isBehind);
    ~NodeHand() override;

    const NodeEditors& nodes() const { return m_nodes; }
    // As those of the editors.
    void take(const std::vector<proto::DrawablePtr>& objects);

    void act(NodeAction action);
    void moveTo(std::optional<double> x, std::optional<double> y);
    void cut(); // the outline, at the chosen nodes
    // The chosen nodes, or if there are only segments, those.
    void removeChosen();

    void press(const QMouseEvent& event) override;
    void move(const QMouseEvent& event) override;
    void release(const QMouseEvent& event) override;
    void doubleClick(const QMouseEvent& event) override;
    void pointerLeft() override;
    bool keyPress(const QKeyEvent& event) override;
    bool keyRelease(const QKeyEvent& event) override;
    void leave() override;
    bool isNudging() const override { return m_doing == Doing::Nudge; }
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
    void edited(const hobel::shell::NodeEdits& edits);
    void cutAsked(const hobel::shell::NodeEdits& cuts);
    void notMoved(); // to the place that moveTo() got, as it cannot be there
    void left();
    // By an order whose turn it was, as there was nothing left to change.
    void cameToNothing();
    // The same, as something else is by now where a drag was to begin.
    void hasGone();

private:
    enum class Doing {
        Nothing,
        Press, // the button is down, and has not moved far enough to mean anything
        Frame, // around nodes
        Drag,
        Nudge // with the arrow keys
    };
    // After what the hand is doing.
    void inTurn(std::function<void()> what);
    void finish(const NodeEdits& edits);
    void carryOut(const NodeEdits& edits); // of an order
    void dragTo(QPointF at);
    // What the pointer means by the zoom. What waits goes by the zoom it was done with.
    struct Scale {
        double reach = 0.0; // in mm
        double stepsPerMm = 1.0;
    };
    Scale scale() const;
    bool snaps() const; // by the setting and the key that is held, both as they are now
    std::optional<Snap> dragGrabbed(geom::Vec2 way, const Scale& scale, bool snaps, bool isAlone);
    void dragLate(QPointF at);
    void done(Doing what, QPointF at);
    void click();
    bool isFarFromPress(QPointF at) const;
    bool canBeNodeAt(geom::Vec2 place) const;
    void addAt(geom::Vec2 point, double reach);
    void nudge(const QKeyEvent& event);
    void look(QPointF at); // what the pointer is over
    void showChange();
    void paintSegments(QPainter& painter) const;
    void paintHandles(QPainter& painter) const;
    void paintNodes(QPainter& painter) const;

    Canvas& m_canvas;
    NodeEditors m_nodes;
    InTurn m_inTurn;
    AfterOrders m_afterOrders;
    IsBehind m_isBehind;

    Doing m_doing = Doing::Nothing;
    struct Press {
        QPointF at; // on the canvas
        geom::Vec2 from;
        double reach; // then
        NodeEditors::Spot spot;
        bool isAdding = false;  // to what is chosen
        bool wasChosen = false; // the spot
        bool hadItsTurn = false;
        bool wasUnknown = false; // what nodes there are
        // What was seen there, if anything.
        struct Seen {
            doc::Id object;
            NodeEditor::Spot::Kind kind;
            geom::Vec2 place;
        };
        std::optional<Seen> seen = {};
    };
    std::optional<Press::Seen> seenAt(const NodeEditors::Spot& spot) const;
    bool isStillThere(const Press& press) const;
    void choosePressed(Press& press);
    std::shared_ptr<Press> m_press = std::make_shared<Press>(); // the last one
    // Held by the order of a late drag, so it expires when that was carried out or given up. Until
    // then the outline that is shown does not tell where the nodes will be.
    std::weak_ptr<int> m_lateDrag;
    QPointF m_to;           // where the pointer is in a drag
    bool m_isOther = false; // Ctrl is held: it snaps if it would not, and the other way round
    bool m_isAlone = false; // Shift is
    QSet<int> m_arrows;     // that are held
    // Whole tenths of a mm, as many steps of 0.1 do not add up to a round number.
    int m_nudgedX = 0;
    int m_nudgedY = 0;
    std::optional<QPointF> m_pointer; // while it is over the canvas
    NodeEditors::Spot m_over;
};

} // namespace hobel::shell
