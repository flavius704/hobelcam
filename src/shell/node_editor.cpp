// SPDX-License-Identifier: EUPL-1.2
#include "shell/node_editor.h"

#include "geom/compare.h"
#include "geom/intersect.h"
#include "geom/tolerance.h"

#include <QJsonArray>

#include <algorithm>
#include <limits>
#include <map>
#include <utility>

namespace hobel::shell {
namespace {

using geom::Chosen;
using geom::Contour;
using geom::NodeSide;
using geom::NodeType;
using geom::Segment;
using geom::Vec2;
using Spot = NodeEditor::Spot;
using Part = NodeEditor::Part;

QString text(const char* latin1) {
    return QString::fromLatin1(latin1);
}

QJsonArray json(Vec2 point) {
    return {point.x, point.y};
}

bool isAny(const Chosen& chosen) {
    return std::ranges::find(chosen, true) != chosen.end();
}

std::size_t count(const Chosen& chosen) {
    return static_cast<std::size_t>(std::ranges::count(chosen, true));
}

// The numbers of all that are chosen, counted through the contours.
QJsonArray numbers(const std::vector<Chosen>& chosen) {
    QJsonArray all;
    qint64 number = 0;
    for (const Chosen& part : chosen)
        for (const bool is : part) {
            if (is)
                all.append(number);
            ++number;
        }
    return all;
}

double distanceTo(const geom::Bounds& box, Vec2 p) {
    const double x = std::max({box.min.x - p.x, 0.0, p.x - box.max.x});
    const double y = std::max({box.min.y - p.y, 0.0, p.y - box.max.y});
    return geom::length({x, y});
}

std::size_t endOf(const Part& part, std::size_t segment) {
    return (segment + 1) % part.nodes.size();
}

// Which segments of `after` came from the chosen ones of `before`, where some were cut into
// several. None if they do not follow each other like that.
Chosen followed(const Part& before, const Contour& after) {
    const auto& old = before.contour.segments();
    const auto& now = after.segments();
    Chosen chosen(now.size(), false);
    std::size_t next = 0;
    for (std::size_t i = 0; i < old.size(); ++i) {
        do {
            if (next == now.size())
                return Chosen(now.size(), false);
            chosen[next] = before.isSegment[i];
            ++next;
        } while (now[next - 1].end() != old[i].end());
    }
    return next == now.size() ? chosen : Chosen(now.size(), false);
}

// Chooses in `after` what is chosen in `before`, which has as many nodes. The same nodes can have
// other numbers, as after undoing that a contour got another start or another direction. They are
// taken for the same if more than half of the nodes are found where they were in that way.
void follow(const Part& before, Part& after) {
    const std::size_t nodes = before.nodes.size();
    const std::size_t segments = before.isSegment.size();
    std::size_t still = 0;
    std::map<std::pair<double, double>, std::size_t> places;
    for (std::size_t i = 0; i < nodes; ++i) {
        const Vec2 at = after.nodes[i].at;
        if (at == before.nodes[i].at)
            ++still;
        places.emplace(std::pair(at.x, at.y), i);
    }
    // For each way the numbers can have changed, how many nodes speak for it: node i is node
    // i + n now, or node n - i, in both cases going round.
    std::vector<std::size_t> onward(nodes, 0);
    std::vector<std::size_t> back(nodes, 0);
    if (2 * still <= nodes)
        for (std::size_t i = 0; i < nodes; ++i) {
            const Vec2 at = before.nodes[i].at;
            const auto found = places.find({at.x, at.y});
            if (found == places.end())
                continue;
            ++onward[(found->second + nodes - i) % nodes];
            ++back[(found->second + i) % nodes];
        }
    const auto most = [&](const std::vector<std::size_t>& votes) -> std::optional<std::size_t> {
        const auto best = std::ranges::max_element(votes);
        return 2 * *best > nodes ? std::optional(std::size_t(best - votes.begin())) : std::nullopt;
    };
    const bool isClosed = after.contour.closed();
    const auto isOnward = isClosed ? most(onward) : std::nullopt;
    const auto isBack = isOnward ? std::nullopt : most(back);
    if (isBack && (isClosed || *isBack == nodes - 1)) {
        for (std::size_t i = 0; i < nodes; ++i)
            after.isNode[(*isBack + nodes - i) % nodes] = before.isNode[i];
        for (std::size_t i = 0; i < segments; ++i)
            after.isSegment[(*isBack + 2 * nodes - i - 1) % nodes] = before.isSegment[i];
        return;
    }
    // They moved on by some places, and one end is another node now.
    if (!isClosed && most(onward).value_or(0) != 0)
        return;
    const std::size_t by = isOnward.value_or(0);
    for (std::size_t i = 0; i < nodes; ++i)
        after.isNode[(i + by) % nodes] = before.isNode[i];
    for (std::size_t i = 0; i < segments; ++i)
        after.isSegment[(i + by) % nodes] = before.isSegment[i];
}

} // namespace

Qt::Key keyOf(NodeAction action) {
    switch (action) {
    case NodeAction::Line:
        return Qt::Key_L;
    case NodeAction::Arc:
        return Qt::Key_A;
    case NodeAction::Curve:
        return Qt::Key_B;
    case NodeAction::Corner:
        return Qt::Key_K;
    case NodeAction::Smooth:
        return Qt::Key_S;
    case NodeAction::Symmetric:
        return Qt::Key_Y;
    case NodeAction::Add:
        return Qt::Key_I;
    case NodeAction::Remove:
        return Qt::Key_D;
    case NodeAction::RemoveSegments:
        return Qt::Key_X;
    case NodeAction::Start:
        return Qt::Key_P;
    case NodeAction::Reverse:
        break;
    }
    return Qt::Key_R;
}

NodeEditor::Part::Part(Contour from)
    : contour(std::move(from)), nodes(geom::nodesOf(contour)), isNode(nodes.size(), false),
      isSegment(contour.segments().size(), false) {
    bounds.reserve(contour.segments().size());
    for (const Segment& segment : contour.segments())
        bounds.push_back(segment.bounds());
}

Part NodeEditor::changed(const Part& before, Contour contour) {
    Part part(std::move(contour));
    if (part.nodes.size() == before.nodes.size() &&
        part.contour.closed() == before.contour.closed()) {
        part.isNode = before.isNode;
        part.isSegment = before.isSegment;
    }
    return part;
}

bool NodeEditor::take(proto::DrawablePtr object) {
    if (object == m_object)
        return false;
    const bool isSame = object && m_object && object->id == m_object->id;
    if (isSame && object->contours == m_object->contours) {
        m_object = std::move(object);
        return false;
    }
    letGo();
    m_object = std::move(object);
    const std::vector<Part> before = std::exchange(m_parts, {});
    if (!m_object)
        return true;
    const std::vector<Contour>& contours = m_object->contours;
    m_parts.reserve(contours.size());
    for (const Contour& contour : contours)
        m_parts.emplace_back(contour);
    const auto isLike = [](const Part& a, const Part& b) {
        return a.nodes.size() == b.nodes.size() && a.contour.closed() == b.contour.closed();
    };
    if (!isSame || !std::ranges::equal(before, m_parts, isLike))
        return true;
    // A contour that is found where another one was has only changed its number.
    std::map<std::pair<double, double>, std::size_t> starts;
    const auto stayed = [&](std::size_t i) { return m_parts[i].contour == before[i].contour; };
    const auto startOf = [](const Part& part) {
        return std::pair(part.contour.start().x, part.contour.start().y);
    };
    for (std::size_t i = 0; i < m_parts.size(); ++i)
        if (!stayed(i))
            starts.emplace(startOf(m_parts[i]), i);
    std::vector<std::size_t> now(m_parts.size());
    std::vector<bool> isTaken(m_parts.size(), false);
    for (std::size_t i = 0; i < m_parts.size(); ++i) {
        now[i] = i;
        if (stayed(i))
            continue;
        const auto found = starts.find(startOf(before[i]));
        if (found == starts.end() || m_parts[found->second].contour != before[i].contour)
            continue;
        now[i] = found->second;
        isTaken[found->second] = true;
        starts.erase(found);
    }
    for (std::size_t i = 0; i < m_parts.size(); ++i)
        if (now[i] != i || !isTaken[i])
            follow(before[i], m_parts[now[i]]);
    return true;
}

// ---- What is where

NodeEditor::Place NodeEditor::nodePlace(std::size_t number) const {
    Place place{0, number};
    while (place.index >= m_parts[place.part].nodes.size())
        place.index -= m_parts[place.part++].nodes.size();
    return place;
}

NodeEditor::Place NodeEditor::segmentPlace(std::size_t number) const {
    Place place{0, number};
    while (place.index >= m_parts[place.part].isSegment.size())
        place.index -= m_parts[place.part++].isSegment.size();
    return place;
}

std::array<bool, 2> NodeEditor::showsHandles(const Part& part, std::size_t node) {
    if (part.isNode[node])
        return {true, true};
    const std::size_t segments = part.isSegment.size();
    const bool hasBefore = node > 0 || part.contour.closed();
    return {hasBefore && part.isSegment[node > 0 ? node - 1 : segments - 1],
            node < segments && part.isSegment[node]};
}

NodeEditor::Found NodeEditor::nearest(Vec2 point, double reach) const {
    using Kind = Spot::Kind;
    Spot best;
    double least = reach;
    bool isBestChosen = false;
    std::size_t first = 0;
    for (const Part& part : m_parts) {
        for (std::size_t i = 0; i < part.nodes.size(); ++i) {
            const geom::Node& node = part.nodes[i];
            const double distance = geom::distance(node.at, point);
            // Of nodes on each other one that is chosen, or else the one in front.
            const bool isNearer = geom::isLess(distance, least);
            const bool isAsNear = geom::isAtMost(distance, least);
            if (isNearer || (isAsNear && (part.isNode[i] || !isBestChosen))) {
                least = std::min(least, distance);
                isBestChosen = part.isNode[i];
                best = {Kind::Node, first + i};
            }
        }
        first += part.nodes.size();
    }
    first = 0;
    for (const Part& part : m_parts) {
        for (std::size_t i = 0; i < part.nodes.size(); ++i) {
            const auto [isIn, isOut] = showsHandles(part, i);
            // A node that has its handle on it is taken first.
            const auto look = [&](const std::optional<Vec2>& handle, Kind kind) {
                if (!handle || geom::isAtLeast(geom::distance(*handle, point), least))
                    return;
                least = geom::distance(*handle, point);
                best = {kind, first + i};
            };
            if (isIn)
                look(part.nodes[i].in, Kind::In);
            if (isOut)
                look(part.nodes[i].out, Kind::Out);
        }
        first += part.nodes.size();
    }
    if (best.kind != Kind::None)
        return {best, least};
    first = 0;
    for (const Part& part : m_parts) {
        for (std::size_t i = 0; i < part.bounds.size(); ++i) {
            const double most = geom::upTo(least); // so that the one in front is found
            if (distanceTo(part.bounds[i], point) > most)
                continue;
            const Segment& segment = part.contour.segments()[i];
            const double t = geom::nearestParameter(segment, point);
            if (const double distance = geom::distance(segment.pointAt(t), point);
                geom::isExactlyAtMost(distance, most)) {
                least = std::min(least, distance);
                best = {Kind::Segment, first + i, t};
            }
        }
        first += part.bounds.size();
    }
    return {best, least};
}

std::optional<Vec2> NodeEditor::stillAt(Vec2 point, double reach) const {
    std::optional<Vec2> found;
    for (std::size_t p = 0; p < m_parts.size(); ++p)
        for (std::size_t i = 0; i < m_parts[p].nodes.size(); ++i) {
            if (m_grabbed && !m_grabbed->nodes.empty() && m_grabbed->nodes[p][i])
                continue;
            const Vec2 at = m_parts[p].nodes[i].at;
            if (const double distance = geom::distance(at, point);
                geom::isExactlyAtMost(distance, reach)) {
                reach = distance;
                found = at;
            }
        }
    return found;
}

// ---- What is chosen

void NodeEditor::choose(const Spot& spot, bool isAdding) {
    using Kind = Spot::Kind;
    if (spot.kind == Kind::In || spot.kind == Kind::Out)
        return;
    if (!isAdding)
        chooseNone();
    if (spot.kind == Kind::None)
        return;
    const bool isNode = spot.kind == Kind::Node;
    const auto [part, index] = isNode ? nodePlace(spot.number) : segmentPlace(spot.number);
    Chosen& chosen = isNode ? m_parts[part].isNode : m_parts[part].isSegment;
    chosen[index] = !chosen[index];
}

void NodeEditor::chooseIn(const geom::Bounds& frame, bool isAdding) {
    if (!isAdding)
        chooseNone();
    for (Part& part : m_parts)
        for (std::size_t i = 0; i < part.nodes.size(); ++i)
            if (geom::isExactly(distanceTo(frame, part.nodes[i].at), 0.0))
                part.isNode[i] = true;
}

void NodeEditor::chooseAll() {
    for (Part& part : m_parts) {
        part.isNode.assign(part.isNode.size(), true);
        part.isSegment.assign(part.isSegment.size(), false);
    }
}

void NodeEditor::chooseNone() {
    for (Part& part : m_parts) {
        part.isNode.assign(part.isNode.size(), false);
        part.isSegment.assign(part.isSegment.size(), false);
    }
}

bool NodeEditor::isChosen(const Spot& spot) const {
    if (spot.kind != Spot::Kind::Node && spot.kind != Spot::Kind::Segment)
        return false;
    const bool isNode = spot.kind == Spot::Kind::Node;
    const auto [part, index] = isNode ? nodePlace(spot.number) : segmentPlace(spot.number);
    return isNode ? m_parts[part].isNode[index] : m_parts[part].isSegment[index];
}

std::size_t NodeEditor::chosenNodes() const {
    std::size_t all = 0;
    for (const Part& part : m_parts)
        all += count(part.isNode);
    return all;
}

std::size_t NodeEditor::chosenSegments() const {
    std::size_t all = 0;
    for (const Part& part : m_parts)
        all += count(part.isSegment);
    return all;
}

Vec2 NodeEditor::placeOf(const Spot& spot) const {
    using Kind = Spot::Kind;
    if (spot.kind == Kind::Segment) {
        const auto [part, index] = segmentPlace(spot.number);
        return m_parts[part].contour.segments()[index].pointAt(spot.t);
    }
    const auto [part, index] = nodePlace(spot.number);
    const geom::Node& node = m_parts[part].nodes[index];
    if (spot.kind == Kind::In)
        return node.in.value_or(node.at);
    return spot.kind == Kind::Out ? node.out.value_or(node.at) : node.at;
}

std::optional<Vec2> NodeEditor::place() const {
    if (chosenNodes() != 1 || chosenSegments() != 0)
        return std::nullopt;
    for (const Part& part : parts())
        for (std::size_t i = 0; i < part.nodes.size(); ++i)
            if (part.isNode[i])
                return part.nodes[i].at;
    return std::nullopt; // it has just been dragged onto the next one
}

std::vector<Chosen> NodeEditor::movable() const {
    std::vector<Chosen> all;
    for (const Part& part : m_parts) {
        Chosen nodes = part.isNode;
        for (std::size_t i = 0; i < part.isSegment.size(); ++i)
            if (part.isSegment[i])
                nodes[i] = nodes[endOf(part, i)] = true;
        all.push_back(std::move(nodes));
    }
    return all;
}

std::size_t NodeEditor::meantSegments() const {
    std::size_t all = 0;
    for (const Chosen& meant : segmentsMeant())
        all += count(meant);
    return all;
}

std::vector<Chosen> NodeEditor::segmentsMeant() const {
    std::vector<Chosen> all;
    for (const Part& part : m_parts) {
        Chosen segments = part.isSegment;
        for (std::size_t i = 0; i < segments.size(); ++i)
            if (part.isNode[i] && part.isNode[endOf(part, i)])
                segments[i] = true;
        all.push_back(std::move(segments));
    }
    return all;
}

// ---- Dragging

bool NodeEditor::grab(const Spot& spot, Vec2 at) {
    using Kind = Spot::Kind;
    letGo();
    if (spot.kind == Kind::None)
        return false;
    if (spot.kind == Kind::Segment) {
        m_grabbed = Grabbed{spot, at};
    } else {
        const auto [part, index] = nodePlace(spot.number);
        const geom::Node& node = m_parts[part].nodes[index];
        if (spot.kind == Kind::Node) {
            m_grabbed = Grabbed{spot, node.at};
            for (const Part& each : m_parts)
                m_grabbed->nodes.push_back(each.isNode);
        } else {
            m_grabbed = Grabbed{spot, spot.kind == Kind::In ? *node.in : *node.out};
        }
    }
    m_dragged = m_parts;
    return true;
}

bool NodeEditor::grabNodes(Vec2 at) {
    std::vector<Chosen> nodes;
    for (const Part& part : m_parts)
        nodes.push_back(part.isNode);
    return grabThese(std::move(nodes), at);
}

bool NodeEditor::grabChosen() {
    return grabThese(movable(), {});
}

bool NodeEditor::grabThese(std::vector<Chosen> nodes, Vec2 at) {
    letGo();
    if (std::ranges::none_of(nodes, isAny))
        return false;
    m_grabbed = Grabbed{{Spot::Kind::Node, 0}, at};
    m_grabbed->nodes = std::move(nodes);
    m_dragged = m_parts;
    return true;
}

bool NodeEditor::isHandleGrabbed() const {
    return m_grabbed &&
           (m_grabbed->spot.kind == Spot::Kind::In || m_grabbed->spot.kind == Spot::Kind::Out);
}

bool NodeEditor::dragTo(Vec2 to, bool alone) {
    using Kind = Spot::Kind;
    if (!m_grabbed)
        return false;
    const Spot spot = m_grabbed->spot;
    const auto put = [&](std::vector<Part> parts) {
        m_dragged = std::move(parts);
        m_grabbed->to = to;
        m_grabbed->alone = alone;
        return true;
    };
    if (spot.kind == Kind::Node) {
        std::vector<Part> parts;
        for (std::size_t p = 0; p < m_parts.size(); ++p) {
            if (!isAny(m_grabbed->nodes[p])) {
                parts.push_back(m_parts[p]);
                continue;
            }
            auto moved =
                geom::moveNodes(m_parts[p].contour, m_grabbed->nodes[p], to - m_grabbed->from);
            if (!moved)
                continue;
            parts.push_back(changed(m_parts[p], *std::move(moved)));
            parts.back().isDragged = true;
        }
        return !parts.empty() && put(std::move(parts));
    }
    const bool isBent = spot.kind == Kind::Segment;
    const auto [part, index] = isBent ? segmentPlace(spot.number) : nodePlace(spot.number);
    const Contour& contour = m_parts[part].contour;
    auto moved =
        isBent ? geom::bendSegment(contour, index, spot.t, to, alone)
               : geom::moveHandle(contour, index,
                                  spot.kind == Kind::In ? NodeSide::In : NodeSide::Out, to, alone);
    if (!moved)
        return false;
    std::vector<Part> parts = m_parts;
    parts[part] = changed(m_parts[part], *std::move(moved));
    parts[part].isDragged = true;
    return put(std::move(parts));
}

std::optional<NodeEdit> NodeEditor::drop() {
    using Kind = Spot::Kind;
    if (!m_grabbed)
        return std::nullopt;
    const Grabbed grabbed = *std::exchange(m_grabbed, std::nullopt);
    std::vector<Part> parts = std::exchange(m_dragged, {});
    for (Part& part : parts)
        part.isDragged = false;
    if (grabbed.to == grabbed.from)
        return std::nullopt;
    switch (grabbed.spot.kind) {
    case Kind::Node:
        return made("node.move",
                    {{text("nodes"), numbers(grabbed.nodes)},
                     {text("by"), json(grabbed.to - grabbed.from)}},
                    std::move(parts));
    case Kind::In:
    case Kind::Out:
        return made("node.move-handle",
                    {{text("node"), qint64(grabbed.spot.number)},
                     {text("side"), text(grabbed.spot.kind == Kind::In ? "in" : "out")},
                     {text("to"), json(grabbed.to)},
                     {text("alone"), grabbed.alone}},
                    std::move(parts));
    case Kind::Segment:
        return made("node.bend",
                    {{text("segment"), qint64(grabbed.spot.number)},
                     {text("t"), grabbed.spot.t},
                     {text("to"), json(grabbed.to)},
                     {text("alone"), grabbed.alone}},
                    std::move(parts));
    case Kind::None:
        break;
    }
    return std::nullopt;
}

void NodeEditor::letGo() {
    m_grabbed.reset();
    m_dragged.clear();
}

// ---- Edits

std::optional<NodeEdit> NodeEditor::made(const char* command, QJsonObject args,
                                         std::vector<Part> parts) {
    auto shape = std::make_shared<proto::Drawable>();
    shape->id = m_object->id;
    shape->contours.reserve(parts.size());
    for (const Part& part : parts)
        shape->contours.push_back(part.contour);
    if (shape->contours == m_object->contours)
        return std::nullopt;
    args.insert(text("object"), m_object->id);
    m_object = std::move(shape);
    m_parts = std::move(parts);
    return NodeEdit{m_object->id, text(command), std::move(args), m_object};
}

bool NodeEditor::can(NodeAction action) const {
    if (!m_object || m_parts.empty() || m_grabbed)
        return false;
    const auto isAnySegment = [&](Segment::Kind kind) {
        const std::vector<Chosen> meant = segmentsMeant();
        for (std::size_t p = 0; p < m_parts.size(); ++p)
            for (std::size_t i = 0; i < meant[p].size(); ++i)
                if (meant[p][i] && m_parts[p].contour.segments()[i].kind() != kind)
                    return true;
        return false;
    };
    const auto isCurve = [&] {
        const std::vector<Chosen> meant = segmentsMeant();
        for (std::size_t p = 0; p < m_parts.size(); ++p)
            for (std::size_t i = 0; i < meant[p].size(); ++i)
                if (meant[p][i] && m_parts[p].contour.segments()[i].kind() == Segment::Kind::Cubic)
                    return true;
        return false;
    };
    const auto isAnyNode = [&](NodeType type) {
        return std::ranges::any_of(m_parts, [&](const Part& part) {
            for (std::size_t i = 0; i < part.nodes.size(); ++i)
                if (part.isNode[i] && part.nodes[i].type != type &&
                    part.nodes[i].type != NodeType::End)
                    return true;
            return false;
        });
    };
    switch (action) {
    case NodeAction::Line:
        return isAnySegment(Segment::Kind::Line);
    case NodeAction::Arc:
        // Nothing says which way a line would bend, and how far.
        return isCurve();
    case NodeAction::Curve:
        return isAnySegment(Segment::Kind::Cubic);
    case NodeAction::Corner:
        return isAnyNode(NodeType::Corner);
    case NodeAction::Smooth:
        return isAnyNode(NodeType::Smooth);
    case NodeAction::Symmetric:
        return isAnyNode(NodeType::Symmetric);
    case NodeAction::Add:
        return meantSegments() == 1;
    case NodeAction::Remove:
        return chosenNodes() > 0;
    case NodeAction::RemoveSegments:
        return std::ranges::any_of(segmentsMeant(), isAny);
    case NodeAction::Start:
        return chosenNodes() == 1 &&
               (startsAtOtherEnd() || std::ranges::any_of(m_parts, [](const Part& part) {
                    return part.contour.closed() && isAny(part.isNode) && !part.isNode.front();
                }));
    case NodeAction::Reverse:
        return true;
    }
    return false;
}

std::optional<NodeEdit> NodeEditor::act(NodeAction action) {
    if (!can(action))
        return std::nullopt;
    switch (action) {
    case NodeAction::Line:
        return setKind(Segment::Kind::Line, "line");
    case NodeAction::Arc:
        return setKind(Segment::Kind::Arc, "arc");
    case NodeAction::Curve:
        return setKind(Segment::Kind::Cubic, "curve");
    case NodeAction::Corner:
        return setType(NodeType::Corner, "corner");
    case NodeAction::Smooth:
        return setType(NodeType::Smooth, "smooth");
    case NodeAction::Symmetric:
        return setType(NodeType::Symmetric, "symmetric");
    case NodeAction::Add: {
        const qint64 number = numbers(segmentsMeant()).first().toInteger();
        return addAt({Spot::Kind::Segment, static_cast<std::size_t>(number), 0.5});
    }
    case NodeAction::Remove:
        return remove();
    case NodeAction::RemoveSegments:
        return removeSegments();
    case NodeAction::Start:
        return start();
    case NodeAction::Reverse:
        return reverse();
    }
    return std::nullopt;
}

std::optional<NodeEdit> NodeEditor::setKind(Segment::Kind kind, const char* name) {
    const std::vector<Chosen> meant = segmentsMeant();
    std::vector<Part> parts;
    for (std::size_t p = 0; p < m_parts.size(); ++p) {
        const Part& before = m_parts[p];
        if (!isAny(meant[p])) {
            parts.push_back(before);
            continue;
        }
        auto outcome = geom::setSegmentKind(before.contour, meant[p], kind);
        if (!outcome.contour)
            continue;
        Part after = changed(before, *std::move(outcome.contour));
        if (after.nodes.size() != before.nodes.size())
            after.isSegment = followed(before, after.contour);
        parts.push_back(std::move(after));
    }
    if (parts.empty())
        return std::nullopt;
    return made("node.set-kind", {{text("segments"), numbers(meant)}, {text("kind"), text(name)}},
                std::move(parts));
}

std::optional<NodeEdit> NodeEditor::setType(NodeType type, const char* name) {
    std::vector<Chosen> nodes;
    std::vector<Part> parts;
    for (const Part& part : m_parts) {
        nodes.push_back(part.isNode);
        parts.push_back(
            isAny(part.isNode)
                ? changed(part, geom::setNodeType(part.contour, part.isNode, type).contour)
                : part);
    }
    return made("node.set-type", {{text("nodes"), numbers(nodes)}, {text("type"), text(name)}},
                std::move(parts));
}

std::optional<NodeEdit> NodeEditor::addAt(const Spot& spot) {
    if (spot.kind != Spot::Kind::Segment)
        return std::nullopt;
    const auto [p, index] = segmentPlace(spot.number);
    auto added = geom::addNode(m_parts[p].contour, {index, spot.t});
    if (!added)
        return std::nullopt;
    std::vector<Part> parts = m_parts;
    for (Part& part : parts) {
        part.isNode.assign(part.isNode.size(), false);
        part.isSegment.assign(part.isSegment.size(), false);
    }
    parts[p] = Part(std::move(added->contour));
    parts[p].isNode[added->node] = true;
    return made("node.add", {{text("segment"), qint64(spot.number)}, {text("t"), spot.t}},
                std::move(parts));
}

bool NodeEditor::canCut() const {
    return std::ranges::any_of(m_parts, [](const Part& part) {
        for (std::size_t i = 0; i < part.nodes.size(); ++i)
            if (part.isNode[i] && part.nodes[i].type != NodeType::End)
                return true;
        return false;
    });
}

std::optional<NodeEdit> NodeEditor::cut() const {
    if (chosenNodes() == 0)
        return std::nullopt;
    std::vector<Chosen> nodes;
    for (const Part& part : m_parts)
        nodes.push_back(part.isNode);
    return NodeEdit{m_object->id,
                    text("path.split"),
                    {{text("object"), m_object->id}, {text("nodes"), numbers(nodes)}},
                    {}};
}

std::optional<NodeEdit> NodeEditor::moveTo(std::optional<double> x, std::optional<double> y) {
    const auto from = place();
    if (!from || !grabChosen())
        return std::nullopt;
    const Vec2 to{x.value_or(from->x), y.value_or(from->y)};
    dragTo(m_grabbed->from + (to - *from), false);
    return drop();
}

std::optional<NodeEdit> NodeEditor::remove() {
    std::vector<Chosen> nodes;
    std::vector<Part> parts;
    for (const Part& part : m_parts) {
        nodes.push_back(part.isNode);
        if (!isAny(part.isNode))
            parts.push_back(part);
        else if (auto left = geom::removeNodes(part.contour, part.isNode))
            parts.emplace_back(*std::move(left));
    }
    return made("node.remove", {{text("nodes"), numbers(nodes)}}, std::move(parts));
}

std::optional<NodeEdit> NodeEditor::removeSegments() {
    const std::vector<Chosen> meant = segmentsMeant();
    std::vector<Part> parts;
    // Nothing is chosen in any of them, or once more would take away something else.
    for (std::size_t p = 0; p < m_parts.size(); ++p) {
        if (!isAny(meant[p])) {
            parts.emplace_back(m_parts[p].contour);
            continue;
        }
        for (Contour& piece : geom::removeSegments(m_parts[p].contour, meant[p]))
            parts.emplace_back(std::move(piece));
    }
    return made("node.remove-segments", {{text("segments"), numbers(meant)}}, std::move(parts));
}

// The command turns all contours round, so there must be no other.
bool NodeEditor::startsAtOtherEnd() const {
    return m_parts.size() == 1 && !m_parts.front().contour.closed() &&
           m_parts.front().isNode.back();
}

std::optional<NodeEdit> NodeEditor::start() {
    if (startsAtOtherEnd())
        return reverse();
    std::vector<Part> parts = m_parts;
    qint64 number = 0;
    for (Part& part : parts) {
        const auto chosen = std::ranges::find(part.isNode, true);
        if (chosen == part.isNode.end()) {
            number += qint64(part.nodes.size());
            continue;
        }
        const auto index = chosen - part.isNode.begin();
        number += index;
        auto turned = geom::startAt(part.contour, static_cast<std::size_t>(index));
        if (!turned)
            return std::nullopt;
        part = Part(*std::move(turned));
        part.isNode.front() = true;
        break;
    }
    return made("node.set-start", {{text("node"), number}}, std::move(parts));
}

std::optional<NodeEdit> NodeEditor::reverse() {
    std::vector<Part> parts;
    for (const Part& before : m_parts) {
        Part part(before.contour.reversed());
        const std::size_t n = part.nodes.size();
        for (std::size_t i = 0; i < n; ++i)
            part.isNode[part.contour.closed() ? (n - i) % n : n - 1 - i] = before.isNode[i];
        std::reverse_copy(before.isSegment.begin(), before.isSegment.end(), part.isSegment.begin());
        parts.push_back(std::move(part));
    }
    auto edit = made("node.reverse", {{text("objects"), m_object->id}}, std::move(parts));
    if (edit)
        edit->args.remove(text("object")); // this one takes several
    return edit;
}

} // namespace hobel::shell
