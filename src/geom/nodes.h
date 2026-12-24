// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/contour.h"
#include "geom/path.h"

#include <cstddef>
#include <optional>
#include <vector>

namespace hobel::geom {

// The points a contour is edited by. Node i is where segment i starts; an open contour has one
// more, at its end. A handle is a control point of a cubic that belongs to the node it is next
// to.

enum class NodeType {
    End, // of an open contour
    Corner,
    // The path goes on in the same direction (tol::kSmooth), whatever the segments are.
    Smooth,
    // Smooth, between two cubics whose handles are equally long.
    Symmetric,
};

enum class NodeSide { In, Out }; // the segment that ends at the node, or that starts there

struct Node {
    Vec2 at;
    NodeType type = NodeType::Corner;
    std::optional<Vec2> in = {}; // where the handles are, if the segments are cubics
    std::optional<Vec2> out = {};
};

std::size_t nodeCount(const Contour& contour);
std::vector<Node> nodesOf(const Contour& contour);

// For the functions below, `chosen` has one entry for each node, or for each segment. Nodes and
// segments that are not mentioned stay exactly as they are.
using Chosen = std::vector<bool>;

// Moves nodes with their handles. A cubic keeps the handle at its other end, and an arc its angle.
// A line or an arc whose ends come to lie on each other goes, and two lines there and back become
// one open line. Nothing if that leaves nothing.
std::optional<Contour> moveNodes(const Contour& contour, const Chosen& chosen, Vec2 by);

// Puts a handle at `to`. If the node is smooth, it stays so: the other handle turns with this one
// and keeps its length, or gets the same length if the node is symmetric. Next to a line or an
// arc, which cannot turn, this handle goes to the nearest place that keeps the direction. It never
// goes quite to the node, where it would have no direction. With
// `alone` nothing else changes, and the handle goes exactly to `to`. Nothing if there is no such
// handle, or if a segment that comes back to where it starts would become a point.
std::optional<Contour> moveHandle(const Contour& contour, std::size_t node, NodeSide side, Vec2 to,
                                  bool alone);

struct TypeOutcome {
    Contour contour;
    std::vector<std::size_t> ends; // nodes left alone because they are ends of an open contour
    // Nodes left alone because the segments beside them have no handles that could be changed,
    // because one of these segments has no length, or, for a corner, because one comes back to its
    // start and would be nothing without them.
    std::vector<std::size_t> fixed;
};

// Nodes that have the type already stay as they are, and a symmetric one counts as smooth.
//
// Corner: both handles go to the node, and a cubic with both handles at its ends becomes a line.
// Two lines there and back become one open line.
// Smooth: a handle next to a line or an arc turns to its direction. Otherwise both turn to the
// direction between theirs and keep their lengths. Between two lines, both become cubics, and
// between a line and an arc the line does.
// Symmetric: as Smooth, but lines always become cubics, and both handles get the middle of their
// lengths.
// A handle that is made, or was at its node, gets a third of the length of its segment.
TypeOutcome setNodeType(const Contour& contour, const Chosen& chosen, NodeType type);

struct AddedNode {
    Contour contour;
    std::size_t node = 0;
};

// Cuts a segment in two without changing the shape. Nothing at a node that is there already.
std::optional<AddedNode> addNode(const Contour& contour, const ContourPlace& place);

// Each run of segments between nodes that stay becomes one segment: a line if it was of lines, an
// arc if it was of arcs of one circle and is not all of it, and otherwise a cubic that keeps the
// directions at both ends of the run and is fitted to its shape. Without an end node, an open
// contour ends at the next one. Two lines there and back become one open line. With one node left,
// a closed contour becomes one cubic from it back to it, unless the run was of lines. If the node
// is smooth, that one encloses nothing. Nothing if that leaves nothing.
std::optional<Contour> removeNodes(const Contour& contour, const Chosen& chosen);

// The pieces that are left without the chosen segments, which stay exactly as they are and have the
// same direction. A closed contour opens, and its first piece starts after the first segment that
// goes. A node goes only if no segment beside it is left.
std::vector<Contour> removeSegments(const Contour& contour, const Chosen& segments);

struct KindOutcome {
    std::optional<Contour> contour; // nothing if nothing is left
    // Segments that cannot be arcs: their ends are at one place, or their middle is in line with
    // them.
    std::vector<std::size_t> notArcs;
};

// To a line: a segment whose ends lie on each other goes. To an arc: the one through the middle
// (t = 0.5). To a cubic: exact for a line; an arc becomes as many as tol::kCurve asks for.
KindOutcome setSegmentKind(const Contour& contour, const Chosen& segments, Segment::Kind kind);

// Pulls a segment by the place at `t` towards `to`. A line or an arc becomes the arc through `to`,
// or a line if that is between its ends, whatever `t` is. A cubic gets there with both handles,
// the nearer one the more, and near an end only partly, as they would go too far. Those of smooth
// nodes take the other handle along as moveHandle() does, which can keep the cubic from getting
// all the way, and `alone` means the same as there. Nothing if there is no such arc, or if a
// segment would become a point.
std::optional<Contour> bendSegment(const Contour& contour, std::size_t segment, double t, Vec2 to,
                                   bool alone);

// The same closed contour, starting at another node. Nothing if it is open.
std::optional<Contour> startAt(const Contour& contour, std::size_t node);

} // namespace hobel::geom
