// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "shell/node_editor.h"
#include "shell/sheet_index.h"

namespace hobel::shell {

// What one step does to the nodes, for each object that it changes. Empty if nothing changes.
using NodeEdits = std::vector<NodeEdit>;

// The nodes of all objects that a person edits at once, as if they were those of one. Each object
// has its own editor, as the commands count the nodes of each on their own.
class NodeEditors {
public:
    // As many as one step can change (the longest project.batch).
    static constexpr std::size_t kMost = 1024;

    // The objects as the window shows them now, those in front last. What NodeEditor::take() says
    // goes for each. What is being dragged is let go if any has changed. False if none has.
    bool take(const std::vector<proto::DrawablePtr>& objects);
    const std::vector<NodeEditor>& each() const { return m_each; }
    bool isEmpty() const { return m_each.empty(); }

    struct Spot : NodeEditor::Spot {
        std::size_t object = 0; // which of each()

        friend bool operator==(const Spot&, const Spot&) = default;
    };
    // The rest is as in NodeEditor, over all objects.
    Spot spotAt(geom::Vec2 point, double reach) const;

    void choose(const Spot& spot, bool isAdding);
    void chooseIn(const geom::Bounds& frame, bool isAdding);
    void chooseAll();
    void chooseNone();
    bool isChosen(const Spot& spot) const;
    std::size_t chosenNodes() const;
    std::size_t chosenSegments() const;
    std::optional<geom::Vec2> place() const;

    // Where one of the objects cannot go, all of them stay where they were before.
    bool grab(const Spot& spot, geom::Vec2 at);
    bool grabChosen();
    bool isGrabbed() const;
    bool isHandleGrabbed() const;
    geom::Vec2 grip() const { return m_grip; }
    IdSet grabbed() const; // the objects that something is being dragged of
    void dragTo(geom::Vec2 to, bool alone);
    std::optional<geom::Vec2> stillAt(geom::Vec2 point, double reach) const;
    NodeEdits drop();
    void letGo();

    // An action is for every object where something is chosen for it. Turning round is for those
    // with anything chosen, or for all if there are none.
    bool can(NodeAction action) const;
    NodeEdits act(NodeAction action);
    NodeEdits addAt(const Spot& spot);
    NodeEdits moveTo(std::optional<double> x, std::optional<double> y);

private:
    std::vector<NodeEditor> m_each;
    // Of what is being dragged.
    geom::Vec2 m_grip;
    geom::Vec2 m_to; // where it could go last
    bool m_isAlone = false;
};

} // namespace hobel::shell
