// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/bounds.h"
#include "geom/nodes.h"
#include "proto/view.h"

#include <QJsonObject>
#include <QString>
#include <Qt>

#include <array>
#include <cstddef>
#include <optional>
#include <vector>

namespace hobel::shell {

// One command about the nodes of an object, and what comes of it, worked out with the same
// functions as the host uses. So it can be shown at once.
struct NodeEdit {
    doc::Id object;
    QString command;
    QJsonObject args; // all of them
    // The object as it is then. Without contours it is gone. Null if only the host knows.
    proto::DrawablePtr shape;
};

// What the strip has a button for, and the picture a key.
enum class NodeAction {
    Line, // the chosen segments
    Arc,
    Curve,
    Corner, // the chosen nodes
    Smooth,
    Symmetric,
    Add,
    Remove,
    RemoveSegments, // the chosen ones, and their nodes stay
    Start,
    Reverse
};
inline constexpr std::size_t kNodeActions = 11;
Qt::Key keyOf(NodeAction action);

// The object whose nodes a person edits, which of them are chosen, and what is being dragged.
// Nodes and segments have the numbers that the commands use, through the whole object.
class NodeEditor {
public:
    // The object as the window shows it now, or null for none. Of the same object the same nodes
    // stay chosen if every contour has as many as before, also where they have other numbers, and
    // what is being dragged goes on if nothing has changed. False if it is the same shape.
    bool take(proto::DrawablePtr object);
    const proto::DrawablePtr& object() const { return m_object; }

    struct Spot {
        enum class Kind { None, Node, In, Out, Segment }; // the handles of a node between
        Kind kind = Kind::None;
        std::size_t number = 0;
        double t = 0.0; // on a segment

        friend bool operator==(const Spot&, const Spot&) = default;
    };
    // The nearest node or visible handle within reach, or else the nearest segment.
    Spot spotAt(geom::Vec2 point, double reach) const { return nearest(point, reach).spot; }
    struct Found {
        Spot spot;
        double distance = 0.0;
    };
    Found nearest(geom::Vec2 point, double reach) const;

    // Only this one, or it as well, or if it was, no longer. Handles cannot be chosen.
    // Where it is itself, not where it was looked for. The spot must be one of now.
    geom::Vec2 placeOf(const Spot& spot) const;

    void choose(const Spot& spot, bool isAdding);
    void chooseIn(const geom::Bounds& frame, bool isAdding); // nodes
    void chooseAll();                                        // nodes too
    void chooseNone();
    bool isChosen(const Spot& spot) const;
    std::size_t chosenNodes() const;
    std::size_t chosenSegments() const;
    // The chosen segments, and those between two chosen nodes. The actions are about these.
    std::size_t meantSegments() const;
    // Where it is, if one node is chosen and nothing else.
    std::optional<geom::Vec2> place() const;

    // Takes hold of a spot. Of a node all chosen ones go along, and it has to be one of them.
    // A segment is bent.
    bool grab(const Spot& spot, geom::Vec2 at);
    bool grabNodes(geom::Vec2 at); // the chosen ones, where the one held is of another object
    bool grabChosen();             // nodes, and those at the ends of chosen segments
    bool isGrabbed() const { return m_grabbed.has_value(); }
    bool isHandleGrabbed() const;
    // What was taken hold of, before it was dragged.
    geom::Vec2 grip() const { return m_grabbed->from; }
    // `alone` leaves the other handle of a smooth node as it is. False if it cannot go there, and
    // then it stays where it was before.
    bool dragTo(geom::Vec2 to, bool alone);
    // A node of the object within reach that is not being dragged.
    std::optional<geom::Vec2> stillAt(geom::Vec2 point, double reach) const;
    std::optional<NodeEdit> drop();
    void letGo();

    // Whether there is something to do it with. It can still come to nothing.
    bool can(NodeAction action) const;
    std::optional<NodeEdit> act(NodeAction action);
    std::optional<NodeEdit> addAt(const Spot& spot);  // a node, on a segment
    // The one that place() is of. What is not given stays.
    std::optional<NodeEdit> moveTo(std::optional<double> x, std::optional<double> y);

    // Cuts the outline at the chosen nodes. How it is then, only the host knows: it has no shape.
    std::optional<NodeEdit> cut() const;
    bool canCut() const; // at one of them at least: not at the ends of an open contour

    // One contour of the object, for the picture. With what is being dragged.
    struct Part {
        explicit Part(geom::Contour contour);

        geom::Contour contour;
        std::vector<geom::Node> nodes;
        geom::Chosen isNode;              // chosen
        geom::Chosen isSegment;           // these too
        std::vector<geom::Bounds> bounds; // of the segments
        bool isDragged = false;
    };
    const std::vector<Part>& parts() const { return m_grabbed ? m_dragged : m_parts; }
    // Whether the picture shows the handles of a node. Not every node has them.
    static std::array<bool, 2> showsHandles(const Part& part, std::size_t node); // in, out

private:
    struct Place {
        std::size_t part = 0;
        std::size_t index = 0;
    };
    Place nodePlace(std::size_t number) const;
    Place segmentPlace(std::size_t number) const;
    std::vector<geom::Chosen> movable() const;
    bool grabThese(std::vector<geom::Chosen> nodes, geom::Vec2 at);
    std::vector<geom::Chosen> segmentsMeant() const;

    // The same nodes and segments of a contour stay chosen as far as there are as many.
    static Part changed(const Part& before, geom::Contour contour);
    std::optional<NodeEdit> made(const char* command, QJsonObject args, std::vector<Part> parts);
    std::optional<NodeEdit> setKind(geom::Segment::Kind kind, const char* name);
    std::optional<NodeEdit> setType(geom::NodeType type, const char* name);
    std::optional<NodeEdit> remove();
    std::optional<NodeEdit> removeSegments();
    std::optional<NodeEdit> start();
    bool startsAtOtherEnd() const;
    std::optional<NodeEdit> reverse();

    proto::DrawablePtr m_object;
    std::vector<Part> m_parts;

    struct Grabbed {
        Spot spot; // a node stands for all that move
        geom::Vec2 from;
        geom::Vec2 to = from;
        bool alone = false;
        std::vector<geom::Chosen> nodes = {}; // that move
    };
    std::optional<Grabbed> m_grabbed;
    std::vector<Part> m_dragged; // the parts then
};

} // namespace hobel::shell
