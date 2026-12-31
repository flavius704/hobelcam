// SPDX-License-Identifier: EUPL-1.2
#include "shell/node_editors.h"

#include "geom/compare.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <utility>

namespace hobel::shell {
namespace {

using geom::Vec2;
using Kind = NodeEditor::Spot::Kind;

bool hasChosen(const NodeEditor& editor) {
    return editor.chosenNodes() + editor.chosenSegments() > 0;
}

void add(NodeEdits& edits, std::optional<NodeEdit> edit) {
    if (edit)
        edits.push_back(*std::move(edit));
}

} // namespace

bool NodeEditors::take(const std::vector<proto::DrawablePtr>& objects) {
    std::vector<NodeEditor> before = std::exchange(m_each, {});
    bool isOther = before.size() != objects.size();
    QHash<doc::Id, std::size_t> places;
    for (std::size_t i = 0; i < before.size(); ++i)
        places.insert(before[i].object()->id, i);
    m_each.reserve(objects.size());
    for (const proto::DrawablePtr& object : objects) {
        const auto place = places.constFind(object->id);
        if (place == places.constEnd()) {
            m_each.emplace_back();
            isOther = true;
        } else {
            isOther = isOther || *place != m_each.size();
            m_each.push_back(std::move(before[*place]));
        }
        if (m_each.back().take(object))
            isOther = true;
    }
    if (isOther)
        letGo();
    return isOther;
}

NodeEditors::Spot NodeEditors::spotAt(Vec2 point, double reach) const {
    Spot best;
    double least = 0.0;
    bool isBestChosen = false;
    for (std::size_t i = 0; i < m_each.size(); ++i) {
        const auto [spot, distance] = m_each[i].nearest(point, reach);
        if (spot.kind == Kind::None)
            continue;
        const bool isSegment = spot.kind == Kind::Segment;
        const bool isHandle = spot.kind == Kind::In || spot.kind == Kind::Out;
        // As in one object: any node goes before the segments, a node before a handle on it, and
        // of nodes on each other a chosen one before the one in front.
        // The node must stay ahead of the handle by more than what counts as equal.
        const double counted =
            isHandle ? geom::upTo(distance, 3.0 * geom::tol::kSamePoint) : distance;
        const bool isChosen = m_each[i].isChosen(spot);
        const bool isOther = best.kind == Kind::None || isSegment != (best.kind == Kind::Segment);
        if (best.kind != Kind::None) {
            if (isOther ? isSegment
                        : geom::isMore(counted, least) ||
                              (geom::isAtLeast(counted, least) && isBestChosen && !isChosen))
                continue;
        }
        best = {spot, i};
        least = isOther ? counted : std::min(least, counted);
        isBestChosen = isChosen;
    }
    return best;
}

// ---- What is chosen

void NodeEditors::choose(const Spot& spot, bool isAdding) {
    if (spot.kind == Kind::In || spot.kind == Kind::Out)
        return;
    if (!isAdding)
        chooseNone();
    if (spot.kind != Kind::None)
        m_each[spot.object].choose(spot, true);
}

void NodeEditors::chooseIn(const geom::Bounds& frame, bool isAdding) {
    for (NodeEditor& editor : m_each)
        editor.chooseIn(frame, isAdding);
}

void NodeEditors::chooseAll() {
    for (NodeEditor& editor : m_each)
        editor.chooseAll();
}

void NodeEditors::chooseNone() {
    for (NodeEditor& editor : m_each)
        editor.chooseNone();
}

bool NodeEditors::isChosen(const Spot& spot) const {
    return spot.kind != Kind::None && m_each[spot.object].isChosen(spot);
}

std::size_t NodeEditors::chosenNodes() const {
    std::size_t all = 0;
    for (const NodeEditor& editor : m_each)
        all += editor.chosenNodes();
    return all;
}

std::size_t NodeEditors::chosenSegments() const {
    std::size_t all = 0;
    for (const NodeEditor& editor : m_each)
        all += editor.chosenSegments();
    return all;
}

std::optional<Vec2> NodeEditors::place() const {
    if (chosenNodes() != 1 || chosenSegments() != 0)
        return std::nullopt;
    return std::ranges::find_if(m_each, hasChosen)->place();
}

// ---- Dragging

bool NodeEditors::grab(const Spot& spot, Vec2 at) {
    letGo();
    if (spot.kind == Kind::None || !m_each[spot.object].grab(spot, at))
        return false;
    m_grip = m_to = m_each[spot.object].grip();
    m_isAlone = false;
    if (spot.kind == Kind::Node)
        for (std::size_t i = 0; i < m_each.size(); ++i)
            if (i != spot.object)
                m_each[i].grabNodes(m_grip);
    return true;
}

bool NodeEditors::grabChosen() {
    letGo();
    for (NodeEditor& editor : m_each)
        editor.grabChosen();
    m_grip = m_to = {};
    m_isAlone = false;
    return isGrabbed();
}

bool NodeEditors::isGrabbed() const {
    return std::ranges::any_of(m_each, &NodeEditor::isGrabbed);
}

bool NodeEditors::isHandleGrabbed() const {
    return std::ranges::any_of(m_each, &NodeEditor::isHandleGrabbed);
}

IdSet NodeEditors::grabbed() const {
    IdSet all;
    for (const NodeEditor& editor : m_each)
        if (editor.isGrabbed())
            all.insert(editor.object()->id);
    return all;
}

void NodeEditors::dragTo(Vec2 to, bool alone) {
    for (std::size_t i = 0; i < m_each.size(); ++i) {
        if (!m_each[i].isGrabbed() || m_each[i].dragTo(to, alone))
            continue;
        for (std::size_t moved = 0; moved < i; ++moved)
            m_each[moved].dragTo(m_to, m_isAlone);
        return;
    }
    m_to = to;
    m_isAlone = alone;
}

std::optional<Vec2> NodeEditors::stillAt(Vec2 point, double reach) const {
    std::optional<Vec2> found;
    for (const NodeEditor& editor : m_each)
        if (const auto node = editor.stillAt(point, reach)) {
            reach = geom::distance(*node, point);
            found = node;
        }
    return found;
}

NodeEdits NodeEditors::drop() {
    NodeEdits edits;
    for (NodeEditor& editor : m_each)
        add(edits, editor.drop());
    return edits;
}

void NodeEditors::letGo() {
    for (NodeEditor& editor : m_each)
        editor.letGo();
}

// ---- Edits

bool NodeEditors::can(NodeAction action) const {
    if (isGrabbed() || std::ranges::none_of(m_each, [action](const NodeEditor& editor) {
            return editor.can(action);
        }))
        return false;
    if (action == NodeAction::Start)
        return chosenNodes() == 1;
    if (action != NodeAction::Add)
        return true;
    std::size_t segments = 0;
    for (const NodeEditor& editor : m_each)
        segments += editor.meantSegments();
    return segments == 1;
}

NodeEdits NodeEditors::act(NodeAction action) {
    NodeEdits edits;
    if (!can(action))
        return edits;
    const bool isForAll = action != NodeAction::Reverse || std::ranges::none_of(m_each, hasChosen);
    for (NodeEditor& editor : m_each)
        if (isForAll || hasChosen(editor))
            add(edits, editor.act(action));
    // The new node is the only one that is chosen, as in one object. Without its segments
    // nothing is, in the others too.
    if (action == NodeAction::Add && !edits.empty())
        for (NodeEditor& editor : m_each)
            if (editor.object() != edits.front().shape)
                editor.chooseNone();
    if (action == NodeAction::RemoveSegments && !edits.empty())
        for (NodeEditor& editor : m_each)
            if (std::ranges::find(edits, editor.object(), &NodeEdit::shape) == edits.end())
                editor.chooseNone();
    return edits;
}

NodeEdits NodeEditors::addAt(const Spot& spot) {
    NodeEdits edits;
    if (spot.kind != Kind::Segment)
        return edits;
    add(edits, m_each[spot.object].addAt(spot));
    if (!edits.empty())
        for (std::size_t i = 0; i < m_each.size(); ++i)
            if (i != spot.object)
                m_each[i].chooseNone();
    return edits;
}

NodeEdits NodeEditors::moveTo(std::optional<double> x, std::optional<double> y) {
    NodeEdits edits;
    if (place())
        add(edits, std::ranges::find_if(m_each, hasChosen)->moveTo(x, y));
    return edits;
}

} // namespace hobel::shell
