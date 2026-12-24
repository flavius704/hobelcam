// SPDX-License-Identifier: EUPL-1.2
#pragma once

// What a project should be after a list of commands, worked out from the command reference
// alone and never asked of the program. killing_recovery compares hosts and files with it.
//
// Two things the reference leaves to the program: which numbers new ids get, and the last
// digits of calculated coordinates. The model takes both from where they are seen first, as
// far as they are plausible, and from then on they have to stay the same.
#include "doc/document.h"
#include "geom/tolerance.h"
#include "proto/project_path.h"
#include "proto/view.h"
#include "support/peer.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <utility>
#include <vector>

namespace hobel::test {

using geom::Transform;
using geom::Vec2;

// ---- Content

// The highest number an id is known to have had, of sheets, layers and objects.
using Highest = std::array<std::int64_t, 3>;

struct Slot {
    doc::IdKind kind = doc::IdKind::Object;
    QString id; // empty until it was seen
    std::int64_t above = 0;
    std::int64_t atMost = doc::kLastIdNumber;
};
using SlotPtr = std::shared_ptr<Slot>;

struct Leaf {
    doc::Live live;
    std::optional<geom::Contour> outline; // exact, given or seen
    std::vector<Vec2> points;             // else roughly where its corners are, if known
    bool isStraight = true;               // keeps its corners under every transform
    // A live curve that no arcs fit exactly. How many are needed depends on the size.
    bool isApproximate = false;
    Transform matrix;
    bool isMatrixExact = false;
};
using LeafPtr = std::shared_ptr<Leaf>;

struct Node;
using NodePtr = std::shared_ptr<const Node>;
struct Node {
    SlotPtr slot;
    LeafPtr leaf; // null for a group
    std::vector<NodePtr> children;
};

struct ModelLayer {
    SlotPtr slot;
    QString name;
    QString colour = str("#000000");
    bool visible = true;
    bool locked = false;
    std::vector<NodePtr> objects = {};
};
struct ModelSheet {
    SlotPtr slot;
    QString name;
    double width = 2500;
    double height = 1250;
    SlotPtr active;
    std::vector<ModelLayer> layers;
};
struct State {
    double width = 2500; // of new sheets
    double height = 1250;
    std::vector<ModelSheet> sheets;
};
using StatePtr = std::shared_ptr<const State>;

inline std::vector<Vec2> cornersOf(const geom::Contour& contour) {
    std::vector<Vec2> all;
    for (const geom::Segment& s : contour.segments())
        all.push_back(s.start());
    if (!contour.closed())
        all.push_back(contour.end());
    return all;
}

inline bool isNear(double a, double b) {
    return std::abs(a - b) <= geom::tol::kSamePoint;
}

inline void addLeaves(const Node& node, std::vector<LeafPtr>& to) {
    if (node.leaf)
        to.push_back(node.leaf);
    for (const NodePtr& child : node.children)
        addLeaves(*child, to);
}

// ---- Comparing

// One comparison. What it learned about ids and coordinates counts only after commit(), so that
// one can try which of several states fits.
class Match {
public:
    const QString& problem() const { return m_problem; }

    bool view(const State& state, const View& seen) {
        if (state.sheets.size() != seen.sheets.size())
            return no(
                str("%1 sheets instead of %2").arg(seen.sheets.size()).arg(state.sheets.size()));
        for (std::size_t s = 0; s < state.sheets.size(); ++s) {
            const ModelSheet& sheet = state.sheets[s];
            const ViewSheet& other = seen.sheets[s];
            if (!head(sheet, other.id, other.name, other.size, other.activeLayer,
                      other.layers.size()))
                return false;
            for (std::size_t l = 0; l < sheet.layers.size(); ++l) {
                const ModelLayer& layer = sheet.layers[l];
                const ViewLayer& o = other.layers[l];
                if (!head(layer, o.id, o.name, o.colour, o.visible, o.locked, o.drawables.size()))
                    return false;
                for (std::size_t i = 0; i < layer.objects.size(); ++i)
                    if (!drawable(*layer.objects[i], *o.drawables[i]))
                        return false;
            }
        }
        return true;
    }

    bool project(const State& state, const doc::Project& seen) {
        if (state.sheets.size() != seen.sheets.size())
            return no(str("%1 sheets in the file instead of %2")
                          .arg(seen.sheets.size())
                          .arg(state.sheets.size()));
        if (seen.defaultSize != doc::Size{state.width, state.height})
            return no(str("size of new sheets"));
        for (std::size_t s = 0; s < state.sheets.size(); ++s) {
            const ModelSheet& sheet = state.sheets[s];
            const doc::Sheet& other = *seen.sheets[s];
            if (!head(sheet, other.id, other.name, other.size, other.activeLayer,
                      other.layers.size()))
                return false;
            for (std::size_t l = 0; l < sheet.layers.size(); ++l) {
                const ModelLayer& layer = sheet.layers[l];
                const doc::Layer& o = *other.layers[l];
                if (!head(layer, o.id, o.name, o.colour, o.visible, o.locked, o.objects.size()) ||
                    !objects(layer.objects, o.objects))
                    return false;
            }
        }
        return true;
    }

    bool id(const SlotPtr& slot, const QString& seen) {
        const QString known = slot->id.isEmpty() ? m_ids.value(slot.get()) : slot->id;
        if (!known.isEmpty())
            return known == seen || no(str("%1 instead of %2").arg(seen, known));
        const auto number = doc::idNumber(seen);
        if (!number || doc::kindOf(seen) != slot->kind)
            return no(str("%1 is an id of another kind").arg(seen));
        if (*number <= slot->above || *number > slot->atMost)
            return no(str("%1 is new but not between %2 and %3")
                          .arg(seen)
                          .arg(slot->above)
                          .arg(slot->atMost));
        if (m_new.contains(seen))
            return no(str("%1 twice").arg(seen));
        m_new.insert(seen);
        m_ids.insert(slot.get(), seen);
        return true;
    }

    bool outline(const LeafPtr& leaf, const geom::Contour& seen) {
        const auto found = m_outlines.find(leaf.get());
        if (leaf->outline || found != m_outlines.end())
            return (leaf->outline ? *leaf->outline : found->second) == seen || no(str("outline"));
        const std::vector<Vec2> corners = cornersOf(seen);
        if (!leaf->points.empty() && !std::ranges::equal(corners, leaf->points, [](Vec2 a, Vec2 b) {
                return isNear(a.x, b.x) && isNear(a.y, b.y);
            }))
            return no(str("corners of a new outline"));
        m_outlines.emplace(leaf.get(), seen);
        return true;
    }

    bool matrix(const LeafPtr& leaf, const Transform& seen) {
        if (std::holds_alternative<std::monostate>(leaf->live))
            return true;
        const auto found = m_matrices.find(leaf.get());
        if (leaf->isMatrixExact || found != m_matrices.end())
            return (leaf->isMatrixExact ? leaf->matrix : found->second) == seen ||
                   no(str("matrix"));
        const Transform& m = leaf->matrix;
        if (!isNear(m.a, seen.a) || !isNear(m.b, seen.b) || !isNear(m.c, seen.c) ||
            !isNear(m.d, seen.d) || !isNear(m.e, seen.e) || !isNear(m.f, seen.f))
            return no(str("a new matrix"));
        m_matrices.emplace(leaf.get(), seen);
        return true;
    }

    bool no(const QString& problem) {
        if (m_problem.isEmpty())
            m_problem = problem;
        return false;
    }

    void commit(Highest& highest) {
        for (auto i = m_ids.cbegin(); i != m_ids.cend(); ++i) {
            i.key()->id = i.value();
            auto& h = highest[std::size_t(i.key()->kind)];
            h = std::max(h, *doc::idNumber(i.value()));
        }
        for (auto& [leaf, outline] : m_outlines)
            leaf->outline = outline;
        for (auto& [leaf, matrix] : m_matrices) {
            leaf->matrix = matrix;
            leaf->isMatrixExact = true;
        }
    }

private:
    bool head(const ModelSheet& sheet, const QString& idSeen, const QString& name, doc::Size size,
              const QString& active, std::size_t layers) {
        if (!id(sheet.slot, idSeen))
            return false;
        if (sheet.name != name || doc::Size{sheet.width, sheet.height} != size)
            return no(str("name or size of %1").arg(idSeen));
        if (sheet.layers.size() != layers)
            return no(str("%1 has %2 layers instead of %3")
                          .arg(idSeen)
                          .arg(layers)
                          .arg(sheet.layers.size()));
        return id(sheet.active, active) || no(str("active layer of %1").arg(idSeen));
    }
    bool head(const ModelLayer& layer, const QString& idSeen, const QString& name,
              doc::Colour colour, bool visible, bool locked, std::size_t objects) {
        if (!id(layer.slot, idSeen))
            return false;
        const QString hex = str("#%1").arg(
            (uint(colour.red) << 16) + (uint(colour.green) << 8) + colour.blue, 6, 16, QChar(u'0'));
        if (layer.name != name || layer.colour != hex || layer.visible != visible ||
            layer.locked != locked)
            return no(str("name, colour, visible or locked of %1").arg(idSeen));
        return layer.objects.size() == objects || no(str("%1 has %2 objects instead of %3")
                                                         .arg(idSeen)
                                                         .arg(objects)
                                                         .arg(layer.objects.size()));
    }
    bool drawable(const Node& node, const Drawable& seen) {
        std::vector<LeafPtr> leaves;
        addLeaves(node, leaves);
        if (!id(node.slot, seen.id))
            return false;
        if (leaves.size() != seen.contours.size())
            return no(str("%1 has %2 contours").arg(seen.id).arg(seen.contours.size()));
        for (std::size_t i = 0; i < leaves.size(); ++i)
            if (!outline(leaves[i], seen.contours[i]))
                return no(str("of %1").arg(seen.id));
        return true;
    }
    bool objects(const std::vector<NodePtr>& nodes, const std::vector<doc::ObjectPtr>& seen) {
        if (nodes.size() != seen.size())
            return no(str("%1 objects instead of %2").arg(seen.size()).arg(nodes.size()));
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            const Node& node = *nodes[i];
            if (!id(node.slot, seen[i]->id))
                return false;
            if (const auto* path = std::get_if<doc::Path>(&seen[i]->content)) {
                if (!node.leaf || path->contours.size() != 1 || path->live != node.leaf->live)
                    return no(str("%1 is something else").arg(seen[i]->id));
                if (!outline(node.leaf, path->contours[0]) || !matrix(node.leaf, path->matrix))
                    return no(str("of %1").arg(seen[i]->id));
            } else if (node.leaf ||
                       !objects(node.children, std::get<doc::Group>(seen[i]->content).children)) {
                return no(str("group %1").arg(seen[i]->id));
            }
        }
        return true;
    }

    QString m_problem;
    QHash<Slot*, QString> m_ids;
    QSet<QString> m_new;
    std::map<Leaf*, geom::Contour> m_outlines;
    std::map<Leaf*, Transform> m_matrices;
};

// ---- Commands

// What a command makes while it runs.
struct Draft {
    Highest above{};
    std::vector<SlotPtr> made;
    std::vector<SlotPtr> ofStep; // the `id` that each step of a batch gave

    SlotPtr make(doc::IdKind kind) {
        made.push_back(std::make_shared<Slot>(Slot{kind, {}, above[std::size_t(kind)]}));
        return made.back();
    }
};

// Null if it is refused, and the same state if it changes nothing.
using Effect = std::function<StatePtr(const StatePtr&, Draft&)>;

// Something that exists, or what an earlier step of the same batch makes.
struct Target {
    SlotPtr slot;
    std::size_t step = 0;

    SlotPtr in(const Draft& draft) const { return slot ? slot : draft.ofStep.at(step); }
    QString text() const { return slot ? slot->id : str("$%1.id").arg(step); }
};

struct Action {
    enum class Kind { Edit, Undo, Redo, Save, SaveAs };
    const char* name = "";
    QJsonObject args;
    Effect effect;
    Kind kind = Kind::Edit;
    QJsonObject controls = {};
    bool isDry = false;
    bool isRefused = false; // for a reason outside of the content
    bool overwrites = false;
    std::optional<ProjectPath> to = std::nullopt;
};

struct Place {
    std::size_t sheet = 0, layer = 0, object = 0;
};
inline std::optional<Place> placeOf(const State& state, const Slot* slot) {
    for (std::size_t s = 0; s < state.sheets.size(); ++s) {
        if (state.sheets[s].slot.get() == slot)
            return Place{s};
        for (std::size_t l = 0; l < state.sheets[s].layers.size(); ++l) {
            const ModelLayer& layer = state.sheets[s].layers[l];
            if (layer.slot.get() == slot)
                return Place{s, l};
            for (std::size_t o = 0; o < layer.objects.size(); ++o)
                if (layer.objects[o]->slot.get() == slot)
                    return Place{s, l, o};
        }
    }
    return std::nullopt;
}
inline ModelLayer& layerAt(State& state, const Place& place) {
    return state.sheets[place.sheet].layers[place.layer];
}
inline const ModelLayer& layerAt(const State& state, const Place& place) {
    return state.sheets[place.sheet].layers[place.layer];
}
inline StatePtr share(State state) {
    return std::make_shared<const State>(std::move(state));
}

inline LeafPtr transformed(const Leaf& leaf, const Transform& by, bool isSimilar) {
    auto next = std::make_shared<Leaf>();
    next->live = leaf.live;
    next->isStraight = leaf.isStraight;
    next->isApproximate =
        leaf.isApproximate ||
        (!leaf.isStraight && !isSimilar && !std::holds_alternative<std::monostate>(leaf.live));
    if (leaf.isStraight || (isSimilar && !leaf.isApproximate))
        for (Vec2 p : leaf.outline ? cornersOf(*leaf.outline) : leaf.points)
            next->points.push_back(by(p));
    next->matrix = compose(by, leaf.matrix);
    return next;
}
using LeafChange = std::function<LeafPtr(const LeafPtr&)>;
inline NodePtr changed(const Node& node, const LeafChange& change, Draft* copyInto) {
    Node next{copyInto ? copyInto->make(doc::IdKind::Object) : node.slot, nullptr, {}};
    if (node.leaf)
        next.leaf = change(node.leaf);
    for (const NodePtr& child : node.children)
        next.children.push_back(changed(*child, change, copyInto));
    return std::make_shared<const Node>(std::move(next));
}
inline LeafPtr unchanged(const LeafPtr& leaf) {
    return leaf;
}

// Those of a layer that are in `targets`, with their places, or nothing if one cannot be
// changed.
inline std::optional<std::vector<Place>> places(const State& state,
                                                const std::vector<Target>& targets,
                                                const Draft& draft, bool mayBeLocked = false) {
    std::vector<Place> all;
    for (const Target& t : targets) {
        const auto place = placeOf(state, t.in(draft).get());
        if (!place || (layerAt(state, *place).locked && !mayBeLocked))
            return std::nullopt;
        all.push_back(*place);
    }
    std::ranges::sort(all, {},
                      [](const Place& p) { return std::array{p.sheet, p.layer, p.object}; });
    return all;
}
inline QString idsOf(const std::vector<Target>& targets) {
    QStringList ids;
    for (const Target& t : targets)
        ids << t.text();
    return ids.join(u' ');
}
inline QJsonArray xy(double x, double y) {
    return {x, y};
}

inline Action transform(const char* name, QJsonObject args, const std::vector<Target>& targets,
                        const Transform& by, bool isSimilar = true) {
    args.insert(str("objects"), idsOf(targets));
    return {name, args, [=](const StatePtr& before, Draft& draft) -> StatePtr {
                const auto where = places(*before, targets, draft);
                if (!where)
                    return nullptr;
                State next = *before;
                for (const Place& p : *where) {
                    NodePtr& node = layerAt(next, p).objects[p.object];
                    node = changed(
                        *node,
                        [&](const LeafPtr& leaf) { return transformed(*leaf, by, isSimilar); },
                        nullptr);
                }
                return share(std::move(next));
            }};
}

inline Action draw(const char* name, QJsonObject args, const Target& on, Leaf leaf) {
    args.insert(str("on"), on.text());
    return {name, args, [=](const StatePtr& before, Draft& draft) -> StatePtr {
                auto place = placeOf(*before, on.in(draft).get());
                if (!place)
                    return nullptr;
                if (on.in(draft)->kind == doc::IdKind::Sheet)
                    place = placeOf(*before, before->sheets[place->sheet].active.get());
                State next = *before;
                ModelLayer& layer = layerAt(next, *place);
                if (layer.locked)
                    return nullptr;
                const SlotPtr slot = draft.make(doc::IdKind::Object);
                draft.ofStep.push_back(slot);
                layer.objects.push_back(
                    std::make_shared<const Node>(Node{slot, std::make_shared<Leaf>(leaf), {}}));
                return share(std::move(next));
            }};
}

// Changes one layer or sheet. `change` says whether there was anything to change, or nothing if
// the command is refused.
template <typename Change>
Action property(const char* name, QJsonObject args, const Target& target, Change change) {
    args.insert(str("id"), target.text());
    return {name, args, [=](const StatePtr& before, Draft& draft) -> StatePtr {
                const auto place = placeOf(*before, target.in(draft).get());
                if (!place)
                    return nullptr;
                State next = *before;
                const std::optional<bool> isChanged = change(next, *place);
                if (!isChanged)
                    return nullptr;
                return *isChanged ? share(std::move(next)) : before;
            }};
}
template <typename T> bool assign(T& to, const T& value) {
    if (to == value)
        return false;
    to = value;
    return true;
}

inline Action batch(const std::vector<Action>& steps) {
    QJsonArray calls;
    for (const Action& step : steps)
        calls.append(obj({{"name", step.name}, {"args", step.args}}));
    return {"project.batch", obj({{"steps", calls}}),
            [=](const StatePtr& before, Draft& draft) -> StatePtr {
                StatePtr now = before;
                for (std::size_t i = 0; now && i < steps.size(); ++i) {
                    now = steps[i].effect(now, draft);
                    draft.ofStep.resize(i + 1);
                }
                return now;
            }};
}

// ---- Random commands

class Random {
public:
    explicit Random(std::uint64_t seed) : m_engine(seed) {}

    // Not those of the standard library, which differ between its implementations.
    std::size_t below(std::size_t n) { return std::size_t(m_engine() % n); }
    int from(int low, int high) { return low + int(below(std::size_t(high - low + 1))); }
    bool chance(int percent) { return from(1, 100) <= percent; }
    double real(double low, double high) {
        return low + (high - low) * (double(m_engine() >> 11) / 9007199254740992.0);
    }
    template <typename T> const T& of(const std::vector<T>& all) { return all[below(all.size())]; }

private:
    std::mt19937_64 m_engine;
};

class Actions {
public:
    explicit Actions(Random& random) : m_random(random) {}

    // Any edit of this content, also ones that are refused or change nothing.
    Action edit(const State& state) {
        for (;;) {
            Action a = one(state);
            if (*a.name == '\0')
                continue;
            if (m_random.chance(4)) {
                a.isDry = true;
                a.controls.insert(str("dry_run"), true);
            }
            return a;
        }
    }

    // Only adds, and is never refused as long as the layers of `state` are there.
    Action drawing(const State& state) { return figure(target(anyLayer(state).slot)); }

    // Takes the host long and gives a large record.
    Action large(const State& state) {
        const Target on = target(anyLayer(state).slot);
        const int side = m_random.from(8, 22);
        const Action line = polyline(on, m_random.from(20, 60));
        std::vector<Action> steps{
            line, array(madeBy(0), side, side, m_random.real(5, 50), m_random.real(5, 50))};
        return m_random.chance(50) ? batch(steps) : polyline(on, m_random.from(2000, 9000));
    }

    static Action undo() { return {"project.undo", {}, {}, Action::Kind::Undo}; }
    static Action redo() { return {"project.redo", {}, {}, Action::Kind::Redo}; }
    static Action save(bool overwrites = false) {
        Action a{"project.save", {}, {}, Action::Kind::Save};
        if (overwrites)
            a.args.insert(str("overwrite"), true);
        a.overwrites = overwrites;
        return a;
    }
    static Action saveAs(const QString& file, const ProjectPath& to, bool overwrites) {
        Action a{"project.save-as",
                 obj({{"path", file}, {"overwrite", overwrites}}),
                 {},
                 Action::Kind::SaveAs};
        a.overwrites = overwrites;
        a.to = to;
        return a;
    }

private:
    static Target target(const SlotPtr& slot) { return {slot}; }
    static Target madeBy(std::size_t step) { return {nullptr, step}; }
    static std::vector<Target> madeBy(std::initializer_list<std::size_t> steps) {
        std::vector<Target> all;
        for (const std::size_t step : steps)
            all.push_back(madeBy(step));
        return all;
    }
    const ModelSheet& anySheet(const State& state) { return m_random.of(state.sheets); }
    const ModelLayer& anyLayer(const State& state) { return m_random.of(anySheet(state).layers); }
    double place() { return m_random.real(-3000, 3000); }
    double length() { return m_random.real(0.01, 400); }
    // Texts that files and records have to quote, count in bytes or take apart.
    QString name() {
        static const std::vector<QString> all{str("Cut"),
                                              QStringLiteral("Fräsen ⌀6 „tief“"),
                                              QStringLiteral("a<b>&\"c\"\\d"),
                                              QStringLiteral("ąčęėįšųūž"),
                                              QStringLiteral("木工 🪚 1.5"),
                                              QString(300, u'x')};
        return m_random.of(all) + u' ' + QString::number(m_random.below(1000));
    }
    QString colour() {
        return str("#%1").arg(quint32(m_random.below(1 << 24)), 6, 16, QChar(u'0'));
    }

    std::vector<Target> some(const ModelLayer& layer, std::size_t most) {
        std::vector<Target> all;
        for (const NodePtr& node : layer.objects)
            all.push_back(target(node->slot));
        while (all.size() > most || (all.size() > 1 && m_random.chance(40)))
            all.erase(all.begin() + std::ptrdiff_t(m_random.below(all.size())));
        return all;
    }

    Action polyline(const Target& on, int count) {
        QJsonArray points;
        std::optional<geom::ContourBuilder> contour;
        Vec2 at{place(), place()};
        for (int i = 0; i < count; ++i) {
            at = at + Vec2{m_random.real(0.5, 9), m_random.real(-9, 9)};
            points.append(xy(at.x, at.y));
            if (contour)
                contour->lineTo(at);
            else
                contour.emplace(at);
        }
        const bool isClosed = count > 2 && m_random.chance(50);
        Leaf leaf;
        leaf.outline = isClosed ? contour->close() : contour->open();
        return draw("draw.polyline", obj({{"points", points}, {"closed", isClosed}}), on, leaf);
    }

    Action figure(const Target& on) {
        const double x = place(), y = place(), w = length(), h = length();
        Leaf leaf;
        leaf.isMatrixExact = true;
        switch (m_random.below(9)) {
        case 0:
            leaf.outline = geom::ContourBuilder({x, y}).lineTo({x + w, y - h}).open();
            return draw("draw.line", obj({{"from", xy(x, y)}, {"to", xy(x + w, y - h)}}), on, leaf);
        case 1:
        case 2: {
            const double radius = m_random.chance(50) ? 0 : std::min(w, h) * 0.3;
            leaf.live = doc::RectangleShape{x, y, w, h, radius};
            if (radius > 0)
                leaf.isStraight = false;
            else
                leaf.points = {{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}};
            return draw("draw.rectangle",
                        obj({{"corner", xy(x, y)}, {"size", xy(w, h)}, {"radius", radius}}), on,
                        leaf);
        }
        case 3:
            leaf.live = doc::EllipseShape{x, y, w, w};
            leaf.points = {{x + w, y}, {x - w, y}};
            leaf.isStraight = false;
            return draw("draw.circle", obj({{"centre", xy(x, y)}, {"radius", w}}), on, leaf);
        case 4:
            leaf.live = doc::EllipseShape{x, y, w, h};
            leaf.isApproximate = true;
            leaf.isStraight = false;
            return draw("draw.ellipse", obj({{"centre", xy(x, y)}, {"radii", xy(w, h)}}), on, leaf);
        case 5: {
            const int n = m_random.from(3, 40);
            const double start = m_random.real(-360, 360);
            leaf.live = doc::PolygonShape{x, y, w, n, start};
            for (int i = 0; i < n; ++i)
                leaf.points.push_back(onCircle(x, y, w, start + 360.0 * i / n));
            return draw(
                "draw.polygon",
                obj({{"centre", xy(x, y)}, {"radius", w}, {"vertices", n}, {"angle", start}}), on,
                leaf);
        }
        case 6: {
            const int n = m_random.from(3, 30);
            const double inner = w * m_random.real(0.2, 0.9);
            leaf.live = doc::StarShape{x, y, w, inner, n, 90};
            for (int i = 0; i < 2 * n; ++i)
                leaf.points.push_back(onCircle(x, y, i % 2 == 0 ? w : inner, 90 + 180.0 * i / n));
            return draw("draw.star",
                        obj({{"centre", xy(x, y)}, {"outer", w}, {"inner", inner}, {"tips", n}}),
                        on, leaf);
        }
        case 7:
            leaf.isStraight = false;
            return draw("draw.arc",
                        obj({{"centre", xy(x, y)},
                             {"radius", w},
                             {"start", m_random.real(0, 90)},
                             {"sweep", m_random.real(5, 170)}}),
                        on, leaf);
        default:
            return polyline(on, m_random.from(2, 40));
        }
    }
    static Vec2 onCircle(double x, double y, double radius, double degrees) {
        const double a = degrees * 3.14159265358979323846 / 180;
        return {x + radius * std::cos(a), y + radius * std::sin(a)};
    }

    static Action array(const Target& target, int columns, int rows, double dx, double dy) {
        return {"transform.array",
                obj({{"objects", target.text()},
                     {"kind", "grid"},
                     {"columns", columns},
                     {"rows", rows},
                     {"spacing", xy(dx, dy)}}),
                [=](const StatePtr& before, Draft& draft) -> StatePtr {
                    const auto where = places(*before, {target}, draft);
                    if (!where)
                        return nullptr;
                    if (rows * columns == 1)
                        return before;
                    State next = *before;
                    auto& objects = layerAt(next, where->front()).objects;
                    const std::size_t at = where->front().object;
                    std::vector<NodePtr> copies;
                    for (int i = 1; i < rows * columns; ++i) {
                        const auto by =
                            Transform::translation({dx * (i % columns), dy * (i / columns)});
                        copies.push_back(changed(
                            *objects[at],
                            [&](const LeafPtr& leaf) { return transformed(*leaf, by, true); },
                            &draft));
                    }
                    objects.insert(objects.begin() + std::ptrdiff_t(at) + 1, copies.begin(),
                                   copies.end());
                    return share(std::move(next));
                }};
    }

    static int depthOf(const Node& node) {
        int deepest = 0;
        for (const NodePtr& child : node.children)
            deepest = std::max(deepest, depthOf(*child));
        return node.leaf ? 0 : deepest + 1;
    }

    Action group(const std::vector<Target>& targets) {
        return {"arrange.group", obj({{"objects", idsOf(targets)}}),
                [=](const StatePtr& before, Draft& draft) -> StatePtr {
                    const auto where = places(*before, targets, draft);
                    if (!where)
                        return nullptr;
                    State next = *before;
                    auto& objects = layerAt(next, where->front()).objects;
                    Node made{draft.make(doc::IdKind::Object), nullptr, {}};
                    draft.ofStep.push_back(made.slot);
                    for (const Place& p : *where) {
                        if (p.sheet != where->front().sheet || p.layer != where->front().layer)
                            return nullptr;
                        made.children.push_back(objects[p.object]);
                    }
                    objects[where->back().object] = std::make_shared<const Node>(std::move(made));
                    for (std::size_t i = where->size() - 1; i-- > 0;)
                        objects.erase(objects.begin() + std::ptrdiff_t((*where)[i].object));
                    return share(std::move(next));
                }};
    }

    static Action ungroup(const std::vector<Target>& targets) {
        return {"arrange.ungroup", obj({{"objects", idsOf(targets)}}),
                [=](const StatePtr& before, Draft& draft) -> StatePtr {
                    const auto where = places(*before, targets, draft);
                    if (!where)
                        return nullptr;
                    State next = *before;
                    for (std::size_t i = where->size(); i-- > 0;) {
                        const Place& p = (*where)[i];
                        auto& objects = layerAt(next, p).objects;
                        const NodePtr node = objects[p.object];
                        if (node->leaf)
                            return nullptr;
                        const auto at = objects.erase(objects.begin() + std::ptrdiff_t(p.object));
                        objects.insert(at, node->children.begin(), node->children.end());
                    }
                    return share(std::move(next));
                }};
    }

    static Action remove(const std::vector<Target>& targets) {
        return {"arrange.delete", obj({{"objects", idsOf(targets)}}),
                [=](const StatePtr& before, Draft& draft) -> StatePtr {
                    const auto where = places(*before, targets, draft);
                    if (!where)
                        return nullptr;
                    State next = *before;
                    for (std::size_t i = where->size(); i-- > 0;) {
                        auto& objects = layerAt(next, (*where)[i]).objects;
                        objects.erase(objects.begin() + std::ptrdiff_t((*where)[i].object));
                    }
                    return share(std::move(next));
                }};
    }

    Action copy(const std::vector<Target>& targets, const SlotPtr& to) {
        const Vec2 by{place(), place()};
        QJsonObject args = obj({{"objects", idsOf(targets)}, {"by", xy(by.x, by.y)}});
        if (to)
            args.insert(str("to"), to->id);
        return {"arrange.copy", args, [=](const StatePtr& before, Draft& draft) -> StatePtr {
                    const auto where = places(*before, targets, draft, to != nullptr);
                    if (!where)
                        return nullptr;
                    const auto goal = to ? placeOf(*before, to.get()) : std::nullopt;
                    if (to && (!goal || layerAt(*before, *goal).locked))
                        return nullptr;
                    State next = *before;
                    std::vector<NodePtr> copies;
                    for (const Place& p : *where)
                        copies.push_back(changed(
                            *layerAt(*before, p).objects[p.object],
                            [&](const LeafPtr& leaf) {
                                return transformed(*leaf, Transform::translation(by), true);
                            },
                            &draft));
                    for (std::size_t i = where->size(); i-- > 0;) {
                        if (to)
                            break;
                        auto& objects = layerAt(next, (*where)[i]).objects;
                        objects.insert(objects.begin() + std::ptrdiff_t((*where)[i].object) + 1,
                                       copies[i]);
                    }
                    if (to)
                        for (const NodePtr& node : copies)
                            layerAt(next, *goal).objects.push_back(node);
                    return share(std::move(next));
                }};
    }

    static Action convert(const std::vector<Target>& targets) {
        return {"arrange.convert-to-path", obj({{"objects", idsOf(targets)}}),
                [=](const StatePtr& before, Draft& draft) -> StatePtr {
                    const auto where = places(*before, targets, draft);
                    if (!where)
                        return nullptr;
                    bool isAny = false;
                    State next = *before;
                    for (const Place& p : *where) {
                        NodePtr& node = layerAt(next, p).objects[p.object];
                        node = changed(
                            *node,
                            [&](const LeafPtr& leaf) {
                                if (std::holds_alternative<std::monostate>(leaf->live))
                                    return leaf;
                                isAny = true;
                                auto path = std::make_shared<Leaf>(*leaf);
                                path->live = {};
                                return path;
                            },
                            nullptr);
                    }
                    return isAny ? share(std::move(next)) : before;
                }};
    }

    Action moving(const std::vector<Target>& targets) {
        const double x = place(), y = place();
        const Vec2 about{place(), place()};
        const QJsonArray centre = xy(about.x, about.y);
        switch (m_random.below(6)) {
        case 0: {
            const double angle = m_random.chance(30) ? 90 : m_random.real(1, 359);
            return transform("transform.rotate", obj({{"angle", angle}, {"about", centre}}),
                             targets, Transform::rotationDegrees(angle, about));
        }
        case 1:
            return transform("transform.mirror", obj({{"angle", 90}, {"about", centre}}), targets,
                             Transform::scaling(-1, 1, about));
        case 2: {
            const double f = m_random.real(0.6, 1.6);
            return transform("transform.scale", obj({{"x", f}, {"about", centre}}), targets,
                             Transform::scaling(f, f, about));
        }
        case 3: {
            const double fx = m_random.real(0.6, 0.9), fy = m_random.real(1.1, 1.5);
            return transform("transform.scale", obj({{"x", fx}, {"y", fy}, {"about", centre}}),
                             targets, Transform::scaling(fx, fy, about), false);
        }
        default:
            return transform("transform.move", obj({{"by", xy(x, y)}}), targets,
                             Transform::translation({x, y}));
        }
    }

    // The lowest number that is not taken, as "Layer 3".
    template <typename Items> static QString freeName(const char* kind, const Items& items) {
        for (int n = 1;; ++n) {
            const QString name = str("%1 %2").arg(str(kind)).arg(n);
            if (std::ranges::none_of(items, [&](const auto& item) { return item.name == name; }))
                return name;
        }
    }

    Action addLayer(const Target& sheet) {
        const QString given = m_random.chance(70) ? name() : QString();
        const QString shade = m_random.chance(50) ? colour() : QString();
        QJsonObject args = obj({{"sheet", sheet.text()}});
        if (!given.isEmpty())
            args.insert(str("name"), given);
        if (!shade.isEmpty())
            args.insert(str("colour"), shade);
        const bool isLowest = m_random.chance(30);
        if (isLowest)
            args.insert(str("position"), 0);
        return {"layer.add", args, [=](const StatePtr& before, Draft& draft) -> StatePtr {
                    const auto place = placeOf(*before, sheet.in(draft).get());
                    if (!place)
                        return nullptr;
                    State next = *before;
                    auto& layers = next.sheets[place->sheet].layers;
                    ModelLayer layer{draft.make(doc::IdKind::Layer),
                                     given.isEmpty() ? freeName("Layer", layers) : given};
                    if (!shade.isEmpty())
                        layer.colour = shade;
                    draft.ofStep.push_back(layer.slot);
                    layers.insert(isLowest ? layers.begin() : layers.end(), layer);
                    return share(std::move(next));
                }};
    }

    Action onLayers(const State& state) {
        const ModelSheet& sheet = anySheet(state);
        const ModelLayer& layer = m_random.of(sheet.layers);
        const Target id = target(layer.slot);
        switch (m_random.below(9)) {
        case 0: {
            const QString text = m_random.chance(10) ? layer.name : name();
            return property(
                "layer.rename", obj({{"name", text}}), id,
                [=](State& s, const Place& p) { return assign(layerAt(s, p).name, text); });
        }
        case 1: {
            const QString text = colour();
            return property(
                "layer.colour", obj({{"colour", text}}), id,
                [=](State& s, const Place& p) { return assign(layerAt(s, p).colour, text); });
        }
        case 2: {
            // Mostly unlocks, or soon everything would be refused.
            const bool locks = !layer.locked && m_random.chance(50);
            return property(
                "layer.lock", obj({{"locked", locks}}), id,
                [=](State& s, const Place& p) { return assign(layerAt(s, p).locked, locks); });
        }
        case 3: {
            const bool shows = m_random.chance(50);
            return property(
                "layer.show", obj({{"visible", shows}}), id,
                [=](State& s, const Place& p) { return assign(layerAt(s, p).visible, shows); });
        }
        case 4:
            return property("layer.set-active", {}, id, [](State& s, const Place& p) {
                return assign(s.sheets[p.sheet].active, layerAt(s, p).slot);
            });
        case 5: {
            const std::size_t to = m_random.below(sheet.layers.size());
            return property("layer.reorder", obj({{"position", qint64(to)}}), id,
                            [=](State& s, const Place& p) -> std::optional<bool> {
                                auto& layers = s.sheets[p.sheet].layers;
                                if (to >= layers.size()) // another client removed one
                                    return std::nullopt;
                                const ModelLayer moved = layers[p.layer];
                                layers.erase(layers.begin() + std::ptrdiff_t(p.layer));
                                layers.insert(layers.begin() + std::ptrdiff_t(to), moved);
                                return p.layer != to;
                            });
        }
        case 6: {
            const bool withObjects = m_random.chance(30);
            return {"layer.remove", obj({{"id", id.text()}, {"with_objects", withObjects}}),
                    [=](const StatePtr& before, Draft&) -> StatePtr {
                        const auto p = placeOf(*before, id.slot.get());
                        if (!p || before->sheets[p->sheet].layers.size() == 1)
                            return nullptr;
                        const ModelLayer& gone = layerAt(*before, *p);
                        if (!gone.objects.empty() && (!withObjects || gone.locked))
                            return nullptr;
                        State next = *before;
                        ModelSheet& on = next.sheets[p->sheet];
                        on.layers.erase(on.layers.begin() + std::ptrdiff_t(p->layer));
                        if (on.active == gone.slot)
                            on.active = on.layers[p->layer > 0 ? p->layer - 1 : 0].slot;
                        return share(std::move(next));
                    }};
        }
        case 7: {
            const Target into = target(m_random.of(sheet.layers).slot);
            if (into.slot == id.slot)
                return {};
            return {"layer.merge", obj({{"id", id.text()}, {"into", into.text()}}),
                    [=](const StatePtr& before, Draft&) -> StatePtr {
                        const auto p = placeOf(*before, id.slot.get());
                        const auto to = placeOf(*before, into.slot.get());
                        if (!p || !to || p->sheet != to->sheet)
                            return nullptr;
                        const ModelLayer gone = layerAt(*before, *p);
                        State next = *before;
                        ModelLayer& goal = layerAt(next, *to);
                        if (!gone.objects.empty() && (gone.locked || goal.locked))
                            return nullptr;
                        goal.objects.insert(goal.objects.end(), gone.objects.begin(),
                                            gone.objects.end());
                        ModelSheet& on = next.sheets[p->sheet];
                        if (on.active == gone.slot)
                            on.active = into.slot;
                        on.layers.erase(on.layers.begin() + std::ptrdiff_t(p->layer));
                        return share(std::move(next));
                    }};
        }
        default:
            return addLayer(target(sheet.slot));
        }
    }

    Action onSheets(const State& state) {
        const ModelSheet& sheet = anySheet(state);
        const Target id = target(sheet.slot);
        switch (m_random.below(6)) {
        case 0: {
            const QString text = name();
            return property(
                "sheet.rename", obj({{"name", text}}), id,
                [=](State& s, const Place& p) { return assign(s.sheets[p.sheet].name, text); });
        }
        case 1: {
            const double w = m_random.real(100, 3000), h = m_random.real(100, 3000);
            return property("sheet.resize", obj({{"size", xy(w, h)}}), id,
                            [=](State& s, const Place& p) {
                                s.sheets[p.sheet].width = w;
                                s.sheets[p.sheet].height = h;
                                return true;
                            });
        }
        case 2: {
            const std::size_t to = m_random.below(state.sheets.size());
            return property("sheet.reorder", obj({{"position", qint64(to)}}), id,
                            [=](State& s, const Place& p) -> std::optional<bool> {
                                if (to >= s.sheets.size()) // another client removed one
                                    return std::nullopt;
                                const ModelSheet moved = s.sheets[p.sheet];
                                s.sheets.erase(s.sheets.begin() + std::ptrdiff_t(p.sheet));
                                s.sheets.insert(s.sheets.begin() + std::ptrdiff_t(to), moved);
                                return p.sheet != to;
                            });
        }
        case 3:
            return {"sheet.remove", obj({{"id", id.text()}}),
                    [=](const StatePtr& before, Draft&) -> StatePtr {
                        const auto p = placeOf(*before, id.slot.get());
                        if (!p || before->sheets.size() == 1)
                            return nullptr;
                        State next = *before;
                        next.sheets.erase(next.sheets.begin() + std::ptrdiff_t(p->sheet));
                        return share(std::move(next));
                    }};
        case 4: {
            std::size_t objects = 0;
            for (const ModelLayer& layer : sheet.layers)
                objects += layer.objects.size();
            if (objects > 600 || state.sheets.size() > 5)
                return {};
            const QString text = name();
            return {"sheet.duplicate", obj({{"id", id.text()}, {"name", text}}),
                    [=](const StatePtr& before, Draft& draft) -> StatePtr {
                        const auto p = placeOf(*before, id.slot.get());
                        if (!p)
                            return nullptr;
                        ModelSheet copy = before->sheets[p->sheet];
                        copy.slot = draft.make(doc::IdKind::Sheet);
                        copy.name = text;
                        for (ModelLayer& layer : copy.layers) {
                            const SlotPtr old =
                                std::exchange(layer.slot, draft.make(doc::IdKind::Layer));
                            if (copy.active == old)
                                copy.active = layer.slot;
                            for (NodePtr& node : layer.objects)
                                node = changed(*node, unchanged, &draft);
                        }
                        State next = *before;
                        next.sheets.insert(next.sheets.begin() + std::ptrdiff_t(p->sheet) + 1,
                                           copy);
                        return share(std::move(next));
                    }};
        }
        default:
            if (state.sheets.size() > 5)
                return {};
            const QString text = m_random.chance(50) ? name() : QString();
            return {"sheet.add", text.isEmpty() ? QJsonObject() : obj({{"name", text}}),
                    [=](const StatePtr& before, Draft& draft) -> StatePtr {
                        State next = *before;
                        ModelSheet made;
                        made.slot = draft.make(doc::IdKind::Sheet);
                        made.name = text.isEmpty() ? freeName("Sheet", next.sheets) : text;
                        made.width = next.width;
                        made.height = next.height;
                        made.layers.push_back({draft.make(doc::IdKind::Layer), str("Layer 1")});
                        made.active = made.layers[0].slot;
                        next.sheets.push_back(made);
                        return share(std::move(next));
                    }};
        }
    }

    Action onObjects(const State& state) {
        const ModelLayer& layer = anyLayer(state);
        const std::vector<Target> targets = some(layer, 6);
        if (targets.empty())
            return {};
        switch (m_random.below(10)) {
        case 0: {
            for (const NodePtr& node : layer.objects)
                if (depthOf(*node) > 4)
                    return {};
            return group(targets);
        }
        case 1: {
            std::vector<Target> groups;
            for (const NodePtr& node : layer.objects)
                if (!node->leaf && groups.size() < 3)
                    groups.push_back(target(node->slot));
            return groups.empty() ? ungroup({targets[0]}) : ungroup(groups);
        }
        case 2:
            return remove(targets);
        case 3:
            return copy(targets, m_random.chance(50) ? anyLayer(state).slot : nullptr);
        case 4:
            return convert(targets);
        case 5:
            return array(targets[0], m_random.from(1, 4), m_random.from(1, 4), length(), length());
        default:
            return moving(targets);
        }
    }

    Action several(const State& state) {
        const Target on = target(anyLayer(state).slot);
        std::vector<Action> steps;
        switch (m_random.below(4)) {
        case 0:
            steps = {figure(on), figure(on), group(madeBy({0, 1})), moving(madeBy({2}))};
            break;
        case 1:
            steps = {addLayer(target(anySheet(state).slot)), figure(madeBy(0)), figure(madeBy(0)),
                     moving(madeBy({2, 1}))};
            break;
        case 2:
            steps = {figure(on), array(madeBy(0), 2, 3, length(), length())};
            break;
        default:
            for (int i = m_random.from(1, 12); i > 0; --i)
                steps.push_back(figure(on));
        }
        if (m_random.chance(25))
            steps.push_back(nowhere());
        return batch(steps);
    }

    // Names something that no project has.
    Action nowhere() {
        const auto nothing =
            std::make_shared<Slot>(Slot{doc::IdKind::Object, str("v900000000000000")});
        return m_random.chance(50) ? remove({target(nothing)}) : moving({target(nothing)});
    }

    Action one(const State& state) {
        const int kind = m_random.from(1, 100);
        if (kind <= 30)
            return figure(m_random.chance(20) ? target(anySheet(state).slot)
                                              : target(anyLayer(state).slot));
        if (kind <= 60)
            return onObjects(state);
        if (kind <= 75)
            return onLayers(state);
        if (kind <= 82)
            return onSheets(state);
        if (kind <= 94)
            return several(state);
        if (kind <= 96)
            return large(state);
        return nowhere();
    }

    Random& m_random;
};

} // namespace hobel::test
