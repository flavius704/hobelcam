// SPDX-License-Identifier: EUPL-1.2
// What a person takes hold of and chooses of a path, and what commands become of it. The window
// shows the outcome before the host answers, so both have to be the same.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "geom/transform.h"
#include "shell/node_editor.h"
#include "shell/node_editors.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <random>

using namespace hobel;
using namespace hobel::shell;
using geom::Contour;
using geom::ContourBuilder;
using geom::Segment;
using geom::Vec2;
using Spot = NodeEditor::Spot;
using Kind = Spot::Kind;
using Action = NodeAction;

namespace {

const double kQuarter = std::tan(std::numbers::pi / 8.0); // bulge of a quarter circle

constexpr std::array kAll{Action::Line,           Action::Arc,       Action::Curve,  Action::Corner,
                          Action::Smooth,         Action::Symmetric, Action::Add,    Action::Remove,
                          Action::RemoveSegments, Action::Start,     Action::Reverse};
static_assert(kAll.size() == kNodeActions);

QString str(const char* text) {
    return QString::fromLatin1(text);
}

// Nodes 0 to 3 and segments 0 to 3.
Contour square(Vec2 corner = {0, 0}) {
    return *geom::rectangleOutline(corner, 10, 10, 0);
}

// Nodes 0 to 2 and segments 0 and 1, with handles of 3 and 6 at the smooth node (10, 0).
Contour wave() {
    return *ContourBuilder({0, 0})
                .cubicTo({0, 4}, {7, 0}, {10, 0})
                .cubicTo({16, 0}, {20, 5}, {20, 10})
                .open();
}

proto::DrawablePtr drawable(std::vector<Contour> contours, const char* id = "v1") {
    auto made = std::make_shared<proto::Drawable>();
    made->id = str(id);
    made->contours = std::move(contours);
    return made;
}

struct Editing : NodeEditor {
    explicit Editing(std::vector<Contour> contours) { take(drawable(std::move(contours))); }

    void node(std::size_t number, bool isAdding = false) { choose({Kind::Node, number}, isAdding); }
    void segment(std::size_t number, bool isAdding = false) {
        choose({Kind::Segment, number}, isAdding);
    }
    // "0 3 | 1": the chosen nodes and segments
    QString chosen() const {
        QStringList nodes;
        QStringList segments;
        int node = 0;
        int segment = 0;
        for (const Part& part : parts()) {
            for (const bool is : part.isNode)
                if (++node; is)
                    nodes << QString::number(node - 1);
            for (const bool is : part.isSegment)
                if (++segment; is)
                    segments << QString::number(segment - 1);
        }
        return nodes.join(u' ') + str(" | ") + segments.join(u' ');
    }
    // Which can be done, by their keys.
    QString able() const {
        QString all;
        for (const Action action : kAll)
            if (can(action))
                all += QChar(static_cast<int>(keyOf(action)));
        return all;
    }
};

bool isNear(Vec2 a, Vec2 b) {
    return geom::distance(a, b) < 1e-9;
}

// A host with the same path.
struct Host {
    explicit Host(std::vector<Contour> contours) {
        project.name = str("Nodes");
        project.defaultSize = {600.0, 400.0};
        project.next = {2, 2, 2};
        project.sheets = {test::sheet(
            str("s1"), str("Front"),
            {test::layer(str("l1"), str("Cut"),
                         {std::make_shared<const doc::Object>(doc::Object{
                             str("v1"), doc::Path{std::move(contours), {}, {}, {}}, {}})})})};
        session.emplace(registry(), project);
    }
    // Empty if the path is then as the window showed it.
    QString doesAsShown(const NodeEdit& edit) {
        const auto reply = session->run(edit.command, edit.args, doc::Author::Gui);
        if (!reply)
            return edit.command + u' ' + reply.error().code + u' ' + reply.error().message;
        const auto place = doc::findObject(session->project(), str("v1"));
        if (!place)
            return edit.shape->contours.empty() ? QString() : edit.command + str(": it is gone");
        return std::get<doc::Path>(place->object->content).contours == edit.shape->contours
                   ? QString()
                   : edit.command + str(": another shape");
    }
    static const doc::Registry& registry() {
        static const doc::Registry made = [] {
            doc::Registry all;
            if (!doc::addShapeCommands(all))
                qFatal("The commands do not follow the registry rules");
            return all;
        }();
        return made;
    }

    doc::Project project;
    std::optional<doc::Session> session;
};

} // namespace

class NodeEditorTest : public QObject {
    Q_OBJECT

private slots:
    // ---- Several objects

    void severalPutNodesBeforeSegments() {
        // The left side of the second one lies nearer to the pointer than any node of the first.
        NodeEditors both;
        both.take({drawable({square()}, "v1"), drawable({square({10.5, 5})}, "v2")});
        const auto spot = both.spotAt({10.4, 10}, 1.0);
        QVERIFY(spot.kind == Kind::Node);
        QCOMPARE(spot.object, std::size_t{0});
        // The other way round too.
        both.take({drawable({square({10.5, 5})}, "v2"), drawable({square()}, "v1")});
        QVERIFY(both.spotAt({10.4, 10}, 1.0).kind == Kind::Node);
        QCOMPARE(both.spotAt({10.4, 10}, 1.0).object, std::size_t{1});
    }

    void severalWithNodesOnEachOther() {
        NodeEditors both;
        both.take({drawable({square()}, "v1"), drawable({square({10, 10})}, "v2")});
        const auto front = both.spotAt({10, 10}, 1.0);
        QCOMPARE(front.object, std::size_t{1});
        both.chooseIn({{9, 9}, {11, 11}}, false);
        both.choose(front, true);
        // Only that of the lower one is still chosen.
        QCOMPARE(both.each()[0].chosenNodes(), std::size_t{1});
        QCOMPARE(both.each()[1].chosenNodes(), std::size_t{0});
        QCOMPARE(both.spotAt({10, 10}, 1.0).object, std::size_t{0});
    }

    // The same if the last digit of their places differs, whichever of them is nearer by it.
    void severalWithNodesNearlyOnEachOther() {
        const double x = 0.1 + 0.2;
        for (const double other : {std::nextafter(x, 1.0), std::nextafter(x, 0.0)}) {
            NodeEditors both;
            both.take({drawable({*ContourBuilder({x, 0}).lineTo({5, 5}).open()}, "v1"),
                       drawable({*ContourBuilder({other, 0}).lineTo({5, -5}).open()}, "v2")});
            for (const Vec2 at : {Vec2{0, 0}, Vec2{1, 0}})
                QCOMPARE(both.spotAt(at, 3).object, std::size_t{1}); // the one in front
            both.chooseIn({{0, -1}, {1, 1}}, false);
            both.choose(both.spotAt({x, 0}, 1), true);
            QCOMPARE(both.each()[0].chosenNodes(), std::size_t{1});
            QCOMPARE(both.each()[1].chosenNodes(), std::size_t{0});
            for (const Vec2 at : {Vec2{0, 0}, Vec2{1, 0}})
                QCOMPARE(both.spotAt(at, 3).object, std::size_t{0}); // the chosen one
        }
    }

    // The chosen one in front, or else the one in front, in one object and in several.
    void threeNodesNearlyOnEachOther() {
        std::array<int, 3> order{0, 1, 2};
        do {
            std::vector<Contour> lines;
            std::vector<proto::DrawablePtr> objects;
            for (std::size_t i = 0; i < 3; ++i) {
                lines.push_back(*ContourBuilder({10.1 + 4e-7 * order[i], 10})
                                     .lineTo({30, 10.0 * static_cast<double>(i)})
                                     .open());
                objects.push_back(drawable({lines.back()}, std::array{"v1", "v2", "v3"}[i]));
            }
            for (std::size_t chosen = 0; chosen < 8; ++chosen) {
                NodeEditors one;
                one.take({drawable(lines)});
                NodeEditors several;
                several.take(objects);
                std::size_t wanted = 2;
                for (std::size_t i = 0; i < 3; ++i) {
                    if ((chosen >> i & 1) == 0)
                        continue;
                    one.choose({{Kind::Node, 2 * i}, 0}, true);
                    several.choose({{Kind::Node, 0}, i}, true);
                    wanted = i;
                }
                for (const Vec2 at : {Vec2{9.6, 10}, Vec2{10.6, 10}, Vec2{10.1, 10}}) {
                    QCOMPARE(one.spotAt(at, 1).number, 2 * wanted);
                    QCOMPARE(several.spotAt(at, 1).object, wanted);
                }
            }
        } while (std::ranges::next_permutation(order).found);
    }

    // A node, a handle and a segment at one place, whichever is in front or nearer by a little.
    void severalWithAHandleNearlyOnANode() {
        for (const double beside : {-9e-7, 0.0, 9e-7}) {
            const std::array all{drawable({square({7 + beside, 0})}, "v1"),
                                 drawable({wave()}, "v2"),
                                 drawable({*ContourBuilder({7, -5}).lineTo({7, 5}).open()}, "v3")};
            std::array<std::size_t, 3> order{0, 1, 2};
            do {
                NodeEditors several;
                several.take({all[order[0]], all[order[1]], all[order[2]]});
                const auto place = [&](std::size_t what) {
                    return static_cast<std::size_t>(std::ranges::find(order, what) - order.begin());
                };
                several.choose({{Kind::Node, 1}, place(1)}, false);
                for (const Vec2 at : {Vec2{6.7, 0}, Vec2{7, 0}, Vec2{7.3, 0}, Vec2{7, 0.3}}) {
                    const auto spot = several.spotAt(at, 1);
                    QVERIFY(spot.kind == Kind::Node);
                    QCOMPARE(spot.object, place(0));
                }
            } while (std::ranges::next_permutation(order).found);
        }
        // Not if the handle is plainly nearer.
        NodeEditors apart;
        apart.take({drawable({square({7.001, 0})}, "v1"), drawable({wave()}, "v2")});
        apart.choose({{Kind::Node, 1}, 1}, false);
        QVERIFY(apart.spotAt({6.9, 0}, 1).kind == Kind::In);
        QVERIFY(apart.spotAt({7.1, 0}, 1).kind == Kind::Node);
    }

    // As in one object, even if the handle belongs to the one in front.
    void severalPutNodesBeforeHandles() {
        NodeEditors both;
        both.take({drawable({square({16, 0})}, "v1"), drawable({wave()}, "v2")});
        both.choose(both.spotAt({10, 0}, 0.5), false);
        QCOMPARE(both.each()[1].chosenNodes(), std::size_t{1});
        QVERIFY(both.spotAt({7, 0}, 0.5).kind == Kind::In);
        const auto spot = both.spotAt({16, 0}, 0.5);
        QVERIFY(spot.kind == Kind::Node);
        QCOMPARE(spot.object, std::size_t{0});
    }

    // What a drag snaps to is the nearest node that stays, whichever object it is of.
    void severalSnapToTheNearest() {
        NodeEditors all;
        all.take({drawable({square({50, 0})}, "v1"), drawable({square({51, 0})}, "v2"),
                  drawable({square()}, "v3")});
        const auto spot = all.spotAt({0, 0}, 0.5);
        QCOMPARE(spot.object, std::size_t{2});
        all.choose(spot, false);
        QVERIFY(all.grab(spot, {0, 0}));
        QCOMPARE(all.stillAt({50.2, 0}, 2.0), std::optional(Vec2{50, 0}));
        QCOMPARE(all.stillAt({50.8, 0}, 2.0), std::optional(Vec2{51, 0}));
        QVERIFY(!all.stillAt({50.5, 5}, 2.0));
    }

    void severalLetGoInAnotherOrder() {
        NodeEditors both;
        const auto one = drawable({square()}, "v1");
        const auto two = drawable({square({50, 0})}, "v2");
        QVERIFY(both.take({one, two}));
        QVERIFY(!both.take({one, two}));
        const auto spot = both.spotAt({50, 0}, 1.0);
        both.choose(spot, false);
        QVERIFY(both.grab(spot, {50, 0}));
        // What was taken hold of has another number now.
        QVERIFY(both.take({two, one}));
        QVERIFY(!both.isGrabbed());
        QCOMPARE(both.chosenNodes(), std::size_t{1});
        QVERIFY(both.isChosen(both.spotAt({50, 0}, 1.0)));
    }

    void severalStayTogether() {
        // Its end cannot go to its start, as nothing would be left.
        const Contour line = *ContourBuilder({50, 0}).lineTo({60, 0}).open();
        NodeEditors both;
        both.take({drawable({square()}, "v1"), drawable({line}, "v2")});
        both.choose(both.spotAt({10, 0}, 1.0), false);
        both.choose(both.spotAt({60, 0}, 1.0), true);
        QVERIFY(both.grab(both.spotAt({10, 0}, 1.0), {10, 0}));
        both.dragTo({8, 0}, false);
        both.dragTo({0, 0}, false);
        const auto edits = both.drop();
        QCOMPARE(edits.size(), std::size_t{2});
        QCOMPARE(edits[0].shape->contours[0].segments()[0].end(), Vec2(8, 0));
        QCOMPARE(edits[1].shape->contours[0].end(), Vec2(58, 0));
    }

    void severalHaveOneStart() {
        NodeEditors both;
        both.take({drawable({square()}, "v1"), drawable({square({50, 0})}, "v2")});
        both.choose(both.spotAt({10, 0}, 1.0), false);
        QVERIFY(both.can(Action::Start));
        both.choose(both.spotAt({60, 0}, 1.0), true);
        QVERIFY(!both.can(Action::Start));
        QVERIFY(both.act(Action::Start).empty());
        // A new node is chosen alone.
        const auto edits = both.addAt(both.spotAt({55, 10}, 1.0));
        QCOMPARE(edits.size(), std::size_t{1});
        QCOMPARE(both.each()[0].chosenNodes(), std::size_t{0});
    }

    void findsWhatIsThere() {
        Editing e({square(), wave()});
        // Two nodes are at (10, 0): the one in front, unless the other is chosen.
        QCOMPARE(e.spotAt({10.5, 0.5}, 1), (Spot{Kind::Node, 5}));
        e.node(1);
        QCOMPARE(e.spotAt({10.5, 0.5}, 1), (Spot{Kind::Node, 1}));
        e.node(0);
        QCOMPARE(e.spotAt({5, 0.5}, 1).kind, Kind::Segment);
        QCOMPARE(e.spotAt({5, 11.5}, 1), Spot());
        const Spot side = e.spotAt({10.5, 3}, 1);
        QCOMPARE(side.kind, Kind::Segment);
        QCOMPARE(side.number, 1u);
        QVERIFY(std::abs(side.t - 0.3) < 1e-9);
        // The nearest of the segments.
        QCOMPARE(e.spotAt({11.2, 1}, 1.5).number, 5u);
        QCOMPARE(e.spotAt({11, 1.4}, 1.5).number, 1u);
        // A node counts before a segment that is nearer.
        QCOMPARE(e.spotAt({0.9, 10}, 1), (Spot{Kind::Node, 3}));
    }

    // Handles are there only when they can be seen.
    void findsHandles() {
        Editing e({square({50, 0}), wave()});
        QVERIFY(e.spotAt({16, 0}, 0.1).kind != Kind::Out);
        e.node(5);
        QCOMPARE(e.spotAt({7, 0}, 0.1), (Spot{Kind::In, 5}));
        QCOMPARE(e.spotAt({16, 0}, 0.1), (Spot{Kind::Out, 5}));
        QVERIFY(e.spotAt({20, 5}, 0.1).kind != Kind::In);
        e.segment(5);
        QCOMPARE(e.spotAt({16, 0}, 0.1), (Spot{Kind::Out, 5}));
        QCOMPARE(e.spotAt({20, 5}, 0.1), (Spot{Kind::In, 6}));
        QVERIFY(e.spotAt({7, 0}, 0.1).kind != Kind::In);
        // One that lies on its node leaves the node to be taken.
        Editing bare({*ContourBuilder({0, 0}).cubicTo({0, 0}, {5, 5}, {10, 0}).open()});
        bare.node(0);
        QCOMPARE(bare.spotAt({0, 0}, 1), (Spot{Kind::Node, 0}));
    }

    // The ends of two lines are on each other also if the last digit differs.
    void nodesNearlyOnEachOther() {
        const double x = 0.1 + 0.2;
        const Contour first = *ContourBuilder({x, 0}).lineTo({5, 5}).open();
        const Contour second = *ContourBuilder({std::nextafter(x, 1.0), 0}).lineTo({5, -5}).open();
        for (const auto& [contours, chosen] :
             {std::pair(std::vector{first, second}, 0), std::pair(std::vector{first, second}, 2),
              std::pair(std::vector{second, first}, 0), std::pair(std::vector{second, first}, 2)}) {
            Editing editing(contours);
            for (const Vec2 at : {Vec2{0, 0}, Vec2{1, 0}}) {
                QCOMPARE(editing.spotAt(at, 3).number, std::size_t(2)); // the one in front
            }
            editing.node(std::size_t(chosen));
            for (const Vec2 at : {Vec2{0, 0}, Vec2{1, 0}})
                QCOMPARE(editing.spotAt(at, 3).number, std::size_t(chosen));
        }
    }

    // Of two nodes at one place the chosen one is taken, or the one in front.
    void nodesOnEachOther() {
        Editing e({square(), square({10, 0})});
        QCOMPARE(e.spotAt({10, 0}, 1).number, 4u);
        e.node(1);
        QCOMPARE(e.spotAt({10, 0}, 1).number, 1u);
        e.node(4, true);
        QCOMPARE(e.spotAt({10, 0}, 1).number, 4u);
    }

    void chooses() {
        Editing e({square(), wave()});
        QCOMPARE(e.chosen(), str(" | "));
        e.node(2);
        e.segment(4, true);
        e.node(6, true);
        QCOMPARE(e.chosen(), str("2 6 | 4"));
        QCOMPARE(e.chosenNodes(), 2u);
        QCOMPARE(e.chosenSegments(), 1u);
        QVERIFY(e.isChosen({Kind::Node, 6}) && !e.isChosen({Kind::Node, 4}));
        QVERIFY(e.isChosen({Kind::Segment, 4}) && !e.isChosen({Kind::Segment, 2}));
        QVERIFY(!e.isChosen({Kind::In, 6}));
        e.node(2, true); // no longer
        QCOMPARE(e.chosen(), str("6 | 4"));
        e.choose({Kind::Out, 5}, false);
        QCOMPARE(e.chosen(), str("6 | 4"));
        e.choose({}, true);
        QCOMPARE(e.chosen(), str("6 | 4"));
        e.choose({}, false);
        QCOMPARE(e.chosen(), str(" | "));

        geom::Bounds frame;
        frame.include(Vec2{9, -1});
        frame.include(Vec2{11, 11});
        e.chooseIn(frame, false);
        QCOMPARE(e.chosen(), str("1 2 5 | "));
        geom::Bounds other;
        other.include(Vec2{-1, -1});
        other.include(Vec2{1, 1});
        e.chooseIn(other, true);
        QCOMPARE(e.chosen(), str("0 1 2 4 5 | "));
        e.chooseIn(other, false);
        QCOMPARE(e.chosen(), str("0 4 | "));
        e.segment(1, true);
        e.chooseAll();
        QCOMPARE(e.chosen(), str("0 1 2 3 4 5 6 | "));
    }

    void placeOfTheOne() {
        Editing e({square(), wave()});
        QVERIFY(!e.place());
        e.node(6);
        QCOMPARE(*e.place(), (Vec2{20, 10}));
        QVERIFY(e.grab({Kind::Node, 6}, {20, 10}));
        e.dragTo({21, 12}, false);
        QCOMPARE(*e.place(), (Vec2{21, 12}));
        e.letGo();
        QCOMPARE(*e.place(), (Vec2{20, 10}));
        e.node(1, true);
        QVERIFY(!e.place());
        e.node(6);
        e.segment(1, true);
        QVERIFY(!e.place());
    }

    // The same as long as there are as many nodes, and nothing at all of another object.
    void takesTheNextState() {
        Editing e({square(), wave()});
        e.node(2);
        e.segment(4, true);
        e.take(drawable({square({1, 1}), wave()}));
        QCOMPARE(e.chosen(), str("2 | 4"));
        QVERIFY(e.grab({Kind::Node, 2}, {11, 11}));
        e.take(drawable({square({1, 1}), wave()})); // read again, but nothing has changed
        QVERIFY(e.isGrabbed());
        e.take(drawable({square({2, 1}), wave()}));
        QVERIFY(!e.isGrabbed());
        QCOMPARE(e.chosen(), str("2 | 4"));
        e.take(drawable({wave(), square()}));
        QCOMPARE(e.chosen(), str(" | "));
        e.node(1);
        e.take(drawable({wave(), square()}, "v2"));
        QCOMPARE(e.chosen(), str(" | "));
        // As many nodes, but one more segment.
        const Contour open = *ContourBuilder({0, 0}).lineTo({10, 0}).lineTo({10, 10}).open();
        const Contour closed = *ContourBuilder({0, 0}).lineTo({10, 0}).lineTo({10, 10}).close();
        e.take(drawable({open}));
        e.node(1);
        e.take(drawable({closed}));
        QCOMPARE(e.chosen(), str(" | "));
        e.take(nullptr);
        QVERIFY(e.parts().empty());
        QCOMPARE(e.able(), QString());
        QCOMPARE(e.spotAt({0, 0}, 10), Spot());
    }

    // The same nodes with other numbers, which is what undoing a new start or direction gives.
    void followsOtherNumbers() {
        const auto five = [](std::size_t start, bool isBack, Vec2 last = {0, 10}) {
            const std::vector<Vec2> at = {{0, 0}, {10, 0}, {15, 5}, {10, 10}, last};
            const auto node = [&](std::size_t i) {
                return at[(isBack ? start + 5 - i : start + i) % 5];
            };
            ContourBuilder made(node(0));
            for (std::size_t i = 1; i < 5; ++i)
                made.lineTo(node(i));
            return *made.close();
        };
        // The second node and the side from there to the third.
        for (std::size_t start = 0; start < 5; ++start)
            for (const bool isBack : {false, true}) {
                Editing e({wave(), five(0, false)});
                const std::size_t before = e.parts()[0].nodes.size();
                const std::size_t sides = e.parts()[0].isSegment.size();
                e.node(before + 1);
                e.segment(sides + 1, true);
                // One of them has moved as well.
                e.take(drawable({wave(), five(start, isBack, {-3, 12})}));
                const std::size_t node = isBack ? (start + 5 - 1) % 5 : (1 + 5 - start) % 5;
                const std::size_t side = isBack ? (start + 5 - 2) % 5 : node;
                QCOMPARE(e.chosen(), QString::number(before + node) + str(" | ") +
                                         QString::number(sides + side));
            }
        // An open one can only have been reversed.
        const auto line = [](std::vector<double> at) {
            ContourBuilder made({at[0], 0});
            for (std::size_t i = 1; i < at.size(); ++i)
                made.lineTo({at[i], 0});
            return *made.open();
        };
        Editing e({line({0, 10, 20, 30})});
        e.node(1);
        e.segment(0, true);
        e.take(drawable({line({30, 20, 10, 0})}));
        QCOMPARE(e.chosen(), str("2 | 2"));
        // Moved by one side along itself, or without its last node and with a new first one, which
        // looks the same. The chosen node may be gone, so none is.
        e.take(drawable({line({40, 30, 20, 10})}));
        QCOMPARE(e.chosen(), str(" | "));
        // Most are where others were, but the other way round and with a new end.
        Editing other({line({0, 10, 20, 30})});
        other.node(0);
        other.segment(2, true);
        other.take(drawable({line({20, 10, 0, 40})}));
        QCOMPARE(other.chosen(), str("0 | 2"));
        // A square moved by one side: two nodes are where others were, and that is not enough.
        Editing moved({square()});
        moved.node(1);
        moved.take(drawable({square({10, 0})}));
        QCOMPARE(moved.chosen(), str("1 | "));
    }

    void dragsNodes() {
        Editing e({square(), wave()});
        e.node(1);
        e.node(5, true);
        QVERIFY(e.grab({Kind::Node, 5}, {10.2, 0.1})); // not taken right in its middle
        QCOMPARE(e.grip(), (Vec2{10, 0}));
        QVERIFY(!e.isHandleGrabbed());
        e.dragTo({12, 3}, false);
        QCOMPARE(e.parts()[0].nodes[1].at, (Vec2{12, 3}));
        QCOMPARE(e.parts()[1].nodes[1].at, (Vec2{12, 3}));
        QCOMPARE(*e.parts()[1].nodes[1].out, (Vec2{18, 3}));
        QVERIFY(e.parts()[0].isDragged && e.parts()[1].isDragged);
        QCOMPARE(e.chosen(), str("1 5 | "));
        QCOMPARE(e.object()->contours[0], square()); // not done yet
        const auto edit = e.drop();
        QVERIFY(edit && !e.isGrabbed());
        QCOMPARE(edit->command, str("node.move"));
        QCOMPARE(edit->args, (QJsonObject{{str("object"), str("v1")},
                                          {str("nodes"), QJsonArray{1, 5}},
                                          {str("by"), QJsonArray{2, 3}}}));
        QCOMPARE(e.object(), edit->shape);
        QCOMPARE(e.parts()[0].contour, edit->shape->contours[0]);
        QVERIFY(!e.parts()[0].isDragged);

        // Back to where it was, and not moved at all, are nothing.
        QVERIFY(e.grab({Kind::Node, 5}, {12, 3}));
        e.dragTo({15, 3}, false);
        e.dragTo({12, 3}, false);
        QVERIFY(!e.drop());
        QVERIFY(e.grab({Kind::Node, 5}, {12, 3}));
        QVERIFY(!e.drop());
        QVERIFY(!e.grab({}, {0, 0}));
        QVERIFY(!e.drop());
    }

    // The ends of chosen segments go too.
    void dragsSegments() {
        Editing e({square(), wave()});
        QVERIFY(!e.grabChosen());
        e.segment(3);
        e.node(6, true);
        QVERIFY(e.grabChosen());
        e.dragTo(e.grip() + Vec2{-1, 1}, false);
        const auto edit = e.drop();
        QCOMPARE(edit->args[str("nodes")].toArray(), (QJsonArray{0, 3, 6}));
        QCOMPARE(edit->args[str("by")].toArray(), (QJsonArray{-1, 1}));
        QCOMPARE(e.chosen(), str("6 | 3"));
    }

    // It is not left out of the picture where it cannot go.
    void staysWhereItCan() {
        Editing e({*ContourBuilder({0, 0}).lineTo({10, 0}).open()});
        e.node(1);
        QVERIFY(e.grab({Kind::Node, 1}, {10, 0}));
        e.dragTo({4, 0}, false);
        e.dragTo({0, 0}, false);
        QCOMPARE(e.parts()[0].contour.end(), (Vec2{4, 0}));
        QCOMPARE(e.drop()->args[str("by")].toArray(), (QJsonArray{-6, 0}));
        // One of several contours can go altogether.
        Editing two({*ContourBuilder({0, 0}).lineTo({10, 0}).open(), square()});
        two.node(1);
        QVERIFY(two.grab({Kind::Node, 1}, {10, 0}));
        two.dragTo({0, 0}, false);
        QCOMPARE(two.parts().size(), 1u);
        QVERIFY(!two.place());
        two.drop();
        QCOMPARE(two.object()->contours, std::vector{square()});
    }

    void dragsHandles() {
        Editing e({square(), wave()});
        e.node(5);
        QVERIFY(e.grab({Kind::Out, 5}, {16, 0}));
        QVERIFY(e.isHandleGrabbed());
        QCOMPARE(e.grip(), (Vec2{16, 0}));
        e.dragTo({10, 6}, false);
        QVERIFY(isNear(*e.parts()[1].nodes[1].in, {10, -3}));
        e.dragTo({10, 6}, true);
        QCOMPARE(*e.parts()[1].nodes[1].in, (Vec2{7, 0}));
        QCOMPARE(e.chosen(), str("5 | "));
        const auto edit = e.drop();
        QCOMPARE(edit->command, str("node.move-handle"));
        QCOMPARE(edit->args, (QJsonObject{{str("object"), str("v1")},
                                          {str("node"), 5},
                                          {str("side"), str("out")},
                                          {str("to"), QJsonArray{10, 6}},
                                          {str("alone"), true}}));
        QVERIFY(e.grab({Kind::In, 5}, {7, 0}));
        e.dragTo({6, 1}, false);
        QCOMPARE(e.drop()->args[str("side")].toString(), str("in"));
    }

    void bends() {
        Editing e({square(), wave()});
        QVERIFY(e.grab({Kind::Segment, 4, 0.25}, {3, 1}));
        QVERIFY(!e.isHandleGrabbed());
        QCOMPARE(e.grip(), (Vec2{3, 1}));
        e.dragTo({3, 5}, true);
        QVERIFY(isNear(e.parts()[1].contour.segments()[0].pointAt(0.25), {3, 5}));
        const auto edit = e.drop();
        QCOMPARE(edit->command, str("node.bend"));
        QCOMPARE(edit->args, (QJsonObject{{str("object"), str("v1")},
                                          {str("segment"), 4},
                                          {str("t"), 0.25},
                                          {str("to"), QJsonArray{3, 5}},
                                          {str("alone"), true}}));

        // Back to where it was taken is nothing, though that is beside the line.
        QVERIFY(e.grab({Kind::Segment, 0, 0.3}, {3, 0.2}));
        e.dragTo({3, 4}, false);
        e.dragTo({3, 0.2}, false);
        QVERIFY(!e.drop());
        QCOMPARE(e.object(), edit->shape);
    }

    // An edit that would change nothing is none, and is not sent.
    void changesNothing() {
        // Two arcs that meet at a corner cannot do so smoothly.
        Editing e(
            {*ContourBuilder({0, 0}).arcTo({10, 0}, kQuarter).arcTo({20, 0}, kQuarter).open()});
        const auto before = e.object();
        e.node(1);
        QVERIFY(e.can(NodeAction::Smooth));
        QVERIFY(!e.act(NodeAction::Smooth));
        QCOMPARE(e.object(), before);
    }

    void snapsToOtherNodes() {
        Editing e({square(), wave()});
        QCOMPARE(*e.stillAt({10.5, 0.1}, 1), (Vec2{10, 0}));
        QVERIFY(!e.stillAt({12, 0}, 1));
        e.node(1);
        QVERIFY(e.grab({Kind::Node, 1}, {10, 0}));
        QCOMPARE(*e.stillAt({10.5, 0.1}, 1), (Vec2{10, 0})); // that of the wave
        e.node(5, true);
        QVERIFY(e.grab({Kind::Node, 1}, {10, 0}));
        QVERIFY(!e.stillAt({10.5, 0.1}, 1));
        QCOMPARE(*e.stillAt({10.5, 9}, 2), (Vec2{10, 10}));
    }

    // Lines have no line to become, corners no corner, and so on.
    void knowsWhatCanBeDone() {
        Editing e({square(), wave()});
        QCOMPARE(e.able(), str("R"));
        e.node(0); // already where it starts
        QCOMPARE(e.able(), str("SYDR"));
        e.node(1);
        QCOMPARE(e.able(), str("SYDPR"));
        e.node(2, true); // with the side between them
        QCOMPARE(e.able(), str("BSYIDXR"));
        e.node(5);
        QCOMPARE(e.able(), str("KYDR"));
        e.node(4); // an end
        QCOMPARE(e.able(), str("DR"));
        e.segment(5);
        QCOMPARE(e.able(), str("LAIXR"));
        e.segment(0, true);
        QCOMPARE(e.able(), str("LABXR"));
        e.chooseAll();
        QCOMPARE(e.able(), str("LABKSYDXR"));
        QVERIFY(e.grabChosen());
        QCOMPARE(e.able(), QString());
        QVERIFY(!e.act(Action::Remove));
    }

    void acts() {
        const auto args = [](const NodeEdit& edit) {
            QJsonObject rest = edit.args;
            if (rest.take(str("object")) != str("v1"))
                return QJsonObject();
            return rest;
        };
        Editing e({square(), wave()});
        e.segment(1);
        auto edit = e.act(Action::Curve);
        QCOMPARE(edit->command, str("node.set-kind"));
        QCOMPARE(args(*edit),
                 (QJsonObject{{str("segments"), QJsonArray{1}}, {str("kind"), str("curve")}}));
        QCOMPARE(e.chosen(), str(" | 1"));
        QCOMPARE(e.object()->contours[0].segments()[1].kind(), Segment::Kind::Cubic);

        e.node(2);
        edit = e.act(Action::Smooth);
        QCOMPARE(edit->command, str("node.set-type"));
        QCOMPARE(args(*edit),
                 (QJsonObject{{str("nodes"), QJsonArray{2}}, {str("type"), str("smooth")}}));

        // In the middle of the only one, and the new node is chosen.
        e.segment(0);
        edit = e.act(Action::Add);
        QCOMPARE(edit->command, str("node.add"));
        QCOMPARE(args(*edit), (QJsonObject{{str("segment"), 0}, {str("t"), 0.5}}));
        QCOMPARE(e.chosen(), str("1 | "));
        edit = e.act(Action::Start);
        QCOMPARE(edit->command, str("node.set-start"));
        QCOMPARE(args(*edit), (QJsonObject{{str("node"), 1}}));
        QCOMPARE(e.chosen(), str("0 | "));
        QCOMPARE(e.object()->contours[0].start(), (Vec2{5, 0}));

        e.node(2, true);
        e.segment(6, true);
        edit = e.act(Action::Reverse);
        QCOMPARE(edit->command, str("node.reverse"));
        QCOMPARE(edit->args, (QJsonObject{{str("objects"), str("v1")}}));
        // The same ones, with their new numbers: the square's 0 and 3, and the wave's first.
        QCOMPARE(e.chosen(), str("0 3 | 5"));
        QCOMPARE(e.object()->contours[1].start(), (Vec2{20, 10}));

        edit = e.act(Action::Remove);
        QCOMPARE(edit->command, str("node.remove"));
        QCOMPARE(args(*edit), (QJsonObject{{str("nodes"), QJsonArray{0, 3}}}));

        e.chooseAll();
        edit = e.act(Action::Remove);
        QVERIFY(edit->shape->contours.empty());
    }

    void removesSegments() {
        Editing e({square(), wave()});
        QVERIFY(!e.act(Action::RemoveSegments));
        e.segment(1);
        e.segment(5, true);
        auto edit = e.act(Action::RemoveSegments);
        QCOMPARE(edit->command, str("node.remove-segments"));
        QCOMPARE(edit->args,
                 (QJsonObject{{str("object"), str("v1")}, {str("segments"), QJsonArray{1, 5}}}));
        QCOMPARE(
            e.object()->contours,
            (std::vector{
                *ContourBuilder({10, 10}).lineTo({0, 10}).lineTo({0, 0}).lineTo({10, 0}).open(),
                *ContourBuilder({0, 0}).cubicTo({0, 4}, {7, 0}, {10, 0}).open()}));
        // Nothing is chosen, so that once more does not take away what is beside the gap.
        QCOMPARE(e.chosen(), str(" | "));
        QVERIFY(!e.can(Action::RemoveSegments));

        // Also those between two chosen nodes.
        e.node(1);
        e.node(2, true);
        edit = e.act(Action::RemoveSegments);
        QCOMPARE(edit->args[str("segments")].toArray(), QJsonArray{1});
        QCOMPARE(e.parts().size(), std::size_t(3));
        e.chooseAll();
        edit = e.act(Action::RemoveSegments);
        QVERIFY(edit->shape->contours.empty());
        QVERIFY(e.parts().empty());
    }

    void addsAndMoves() {
        Editing e({square(), wave()});
        const auto edit = e.addAt({Kind::Segment, 1, 0.2});
        QCOMPARE(edit->command, str("node.add"));
        QCOMPARE(edit->args[str("segment")].toInt(), 1);
        QCOMPARE(edit->args[str("t")].toDouble(), 0.2);
        QCOMPARE(e.chosen(), str("2 | "));
        QVERIFY(!e.addAt({Kind::Node, 1}));
        const auto moved = e.moveTo(14, 3);
        QCOMPARE(moved->args[str("by")].toArray(), (QJsonArray{4, 1}));
        QCOMPARE(*e.place(), (Vec2{14, 3}));
        QVERIFY(!e.moveTo(14, 3));
        QVERIFY(e.moveTo({}, 5));
        QCOMPARE(*e.place(), (Vec2{14, 5}));
        QVERIFY(e.moveTo(13, {}));
        QCOMPARE(*e.place(), (Vec2{13, 5}));
        e.chooseAll();
        QVERIFY(!e.moveTo(0, 0));
    }

    // An arc that becomes two curves stays chosen as both.
    void followsWhatIsCut() {
        const Contour arc =
            *ContourBuilder({0, 0}).arcTo({50, 50}, kQuarter).lineTo({0, 50}).open();
        Editing e({square(), arc});
        e.segment(4);
        QVERIFY(e.act(Action::Curve));
        QVERIFY(e.object()->contours[1].segments().size() > 2);
        QStringList all;
        for (std::size_t i = 0; i + 1 < e.object()->contours[1].segments().size(); ++i)
            all << QString::number(4 + i);
        QCOMPARE(e.chosen(), str(" | ") + all.join(u' '));
    }

    void keysDiffer() {
        QSet<Qt::Key> keys;
        for (const Action action : kAll)
            keys << keyOf(action);
        QCOMPARE(std::size_t(keys.size()), kNodeActions);
    }

    // Whatever is done, the host does the same with the path.
    void asTheHostDoesIt() {
        std::mt19937 random(11);
        const auto pick = [&](std::size_t count) {
            return std::uniform_int_distribution<std::size_t>(0, count - 1)(random);
        };
        std::uniform_real_distribution<double> place(-5, 25);
        std::size_t done = 0;
        QSet<QString> commands;
        for (int run = 0; run < 150; ++run) {
            const std::vector<Contour> contours{
                square(), wave(),
                *ContourBuilder({3, 3}).lineTo({20, 3}).arcTo({25, 8}, kQuarter).close()};
            Editing e(contours);
            Host host(contours);
            for (int step = 0; step < 15 && !e.parts().empty(); ++step) {
                std::size_t nodes = 0;
                std::size_t segments = 0;
                for (const NodeEditor::Part& part : e.parts()) {
                    nodes += part.isNode.size();
                    segments += part.isSegment.size();
                }
                const std::size_t node = pick(nodes);
                const std::size_t segment = pick(segments);
                if (pick(2))
                    e.node(node, pick(2) == 1);
                else
                    e.segment(segment, pick(2) == 1);
                const Vec2 to{place(random), place(random)};
                std::optional<NodeEdit> edit;
                const auto drag = [&] {
                    e.dragTo({place(random), place(random)}, false);
                    e.dragTo({place(random), place(random)}, pick(2) == 1);
                    return e.drop();
                };
                switch (pick(5)) {
                case 0:
                    if (e.grabChosen())
                        edit = drag();
                    break;
                case 1: {
                    const Spot spot = e.spotAt(to, 4);
                    if (spot.kind != Kind::Node && e.grab(spot, to))
                        edit = drag();
                    break;
                }
                case 2:
                    edit = e.addAt({Kind::Segment, segment, place(random) / 40.0 + 0.2});
                    break;
                default:
                    edit = e.act(kAll[pick(kAll.size())]);
                }
                if (!edit)
                    continue;
                ++done;
                commands << edit->command;
                QCOMPARE(host.doesAsShown(*edit), QString());
            }
        }
        QVERIFY(done > 800);
        QCOMPARE(commands.size(), 10);
    }

    // ---- Review of e55ff8d

    void startsAnOpenOneAtItsOtherEnd() {
        const Contour open = *ContourBuilder({0, 0}).lineTo({10, 0}).lineTo({10, 10}).open();
        Editing e({open});
        e.node(0);
        QVERIFY(!e.can(Action::Start));
        e.node(1);
        QVERIFY(!e.can(Action::Start));
        e.node(2);
        QVERIFY(e.can(Action::Start));
        const auto edit = e.act(Action::Start);
        QCOMPARE(edit->command, str("node.reverse"));
        QCOMPARE(e.object()->contours[0].start(), (Vec2{10, 10}));
        QCOMPARE(e.chosen(), str("0 | "));
        // With others it would turn them round as well.
        Editing two({open, square()});
        two.node(2);
        QVERIFY(!two.can(Action::Start));
    }

    // The two long sides cross in their middle, which is where a node is added.
    void addsToTheChosenOfTwoThatCross() {
        const Contour bow =
            *ContourBuilder({0, 0}).lineTo({10, 10}).lineTo({10, 0}).lineTo({0, 10}).close();
        for (const std::size_t segment : {std::size_t(0), std::size_t(2)}) {
            Editing e({bow});
            e.segment(segment);
            const auto edit = e.act(Action::Add);
            QVERIFY(edit);
            const auto& now = edit->shape->contours[0].segments();
            QCOMPARE(now.size(), std::size_t(5));
            QCOMPARE(now[segment].start(), bow.segments()[segment].start());
            QCOMPARE(now[segment].end(), Vec2(5, 5));
        }
    }

    // As in many drawings from other programs, there is the same outline twice.
    void addsToTheChosenOfTwoOnEachOther() {
        Editing e({square(), square()});
        e.segment(5);
        const auto edit = e.act(Action::Add);
        QVERIFY(edit);
        QCOMPARE(edit->shape->contours[0].segments().size(), std::size_t(4));
        QCOMPARE(edit->shape->contours[1].segments().size(), std::size_t(5));
    }

    // Someone else took the first node away and put one behind the last, in one view.
    void followsAnOpenContourThatMovedOn() {
        const auto open = [](std::vector<Vec2> points) {
            ContourBuilder builder(points.front());
            for (std::size_t i = 1; i < points.size(); ++i)
                builder.lineTo(points[i]);
            return *builder.open();
        };
        Editing e({open({{0, 0}, {10, 0}, {20, 5}, {30, 0}, {40, 5}})});
        e.node(2); // (20, 5)
        e.take(drawable({open({{10, 0}, {20, 5}, {30, 0}, {40, 5}, {50, 0}})}));
        const auto place = e.place();
        QVERIFY(!place || *place == Vec2(20, 5));
    }

    // The contours have changed places.
    void followsContoursInAnotherOrder() {
        Editing e({square(), square({50, 0})});
        e.node(2); // (10, 10)
        e.take(drawable({square({50, 0}), square()}));
        const auto place = e.place();
        QVERIFY(!place || *place == Vec2(10, 10));
    }

    // Far away and very small.
    void dragsFarAway() {
        for (const double far : {0.0, 1e5, 1e8})
            for (const double size : {0.01, 1.0, 1e4}) {
                std::vector<Contour> contours{*geom::rectangleOutline({far, -far}, size, size, 0)};
                Editing e(contours);
                Host host(contours);
                const std::vector<Vec2> places{{far + 1.5 * size, 0.3 * size - far},
                                               {far + 0.5 * size, -0.25 * size - far},
                                               {far + 0.1 * size, -0.5 * size - far}};
                for (const Vec2 to : places)
                    for (const Kind kind : {Kind::Node, Kind::Segment}) {
                        e.choose({kind, 1, 0.5}, false);
                        QVERIFY(e.grab({kind, 1, 0.5}, e.parts()[0].nodes[1].at));
                        e.dragTo(to, false);
                        if (const auto edit = e.drop())
                            QCOMPARE(host.doesAsShown(*edit), QString());
                    }
            }
    }

    // The same as the host for outlines out of the ordinary: with one and two nodes, on each
    // other, with a node on a segment, tiny and far away.
    void oddOnesAsTheHost() {
        std::mt19937 random(20261224);
        const auto pick = [&](std::size_t n) {
            return std::uniform_int_distribution<std::size_t>(0, n - 1)(random);
        };
        const std::vector<Contour> circle{
            *ContourBuilder({0, 0}).arcTo({10, 0}, 1.0).arcTo({0, 0}, 1.0).close()};
        const std::vector<Contour> loop{
            *ContourBuilder({0, 0}).cubicTo({10, 10}, {-10, 10}, {0, 0}).close()};
        const std::vector<Contour> half{
            *ContourBuilder({0, 0}).lineTo({10, 0}).arcTo({0, 0}, 1.0).close()};
        const std::vector<Contour> single{*ContourBuilder({0, 0}).lineTo({10, 0}).open()};
        const std::vector<Contour> through{*ContourBuilder({0, 0})
                                                .lineTo({10, 0})
                                                .lineTo({10, 10})
                                                .lineTo({5, 10})
                                                .lineTo({5, 0})
                                                .lineTo({5, -5})
                                                .open()};
        const std::vector<Contour> doubled{square(), square(), square().reversed()};
        std::size_t done = 0;
        for (const auto& odd : {circle, loop, half, single, through, doubled})
            for (const auto& [far, size] : {std::pair(0.0, 1.0), std::pair(0.0, 1e-3),
                                            std::pair(1e7, 1.0), std::pair(-1e6, 1e3)})
                for (int run = 0; run < 40; ++run) {
                    std::vector<Contour> contours;
                    for (const Contour& contour : odd)
                        contours.push_back(
                            contour.transformed(geom::Transform::scaling(size, size))
                                .transformed(geom::Transform::translation({far, -far})));
                    Editing e(contours);
                    Host host(contours);
                    std::uniform_real_distribution<double> around(-5 * size, 15 * size);
                    const auto place = [&] {
                        return Vec2{far + around(random), around(random) - far};
                    };
                    for (int step = 0; step < 8 && !e.parts().empty(); ++step) {
                        std::size_t nodes = 0;
                        std::size_t segments = 0;
                        for (const NodeEditor::Part& part : e.parts()) {
                            nodes += part.isNode.size();
                            segments += part.isSegment.size();
                        }
                        if (pick(2))
                            e.node(pick(nodes), pick(2) == 1);
                        else
                            e.segment(pick(segments), pick(2) == 1);
                        std::optional<NodeEdit> edit;
                        switch (pick(4)) {
                        case 0:
                            if (e.grabChosen()) {
                                e.dragTo({around(random), around(random)}, false);
                                edit = e.drop();
                            }
                            break;
                        case 1: {
                            const Spot spot{Kind::Segment, pick(segments),
                                            0.05 + 0.1 * double(pick(10))};
                            if (e.grab(spot, place())) {
                                e.dragTo(place(), pick(2) == 1);
                                edit = e.drop();
                            }
                            break;
                        }
                        default:
                            edit = e.act(kAll[pick(kAll.size())]);
                        }
                        if (!edit)
                            continue;
                        ++done;
                        QCOMPARE(host.doesAsShown(*edit), QString());
                    }
                }
        QVERIFY(done > 2000);
    }

    // ---- Review of fccffe2

    void startsOddOnesAtTheirOtherEnd() {
        const Contour single = *ContourBuilder({0, 0}).lineTo({10, 0}).open();
        const Contour bow = *ContourBuilder({0, 0}).arcTo({10, 0}, 1.0).open();
        // Its ends are at one place, but it is open.
        const Contour around =
            *ContourBuilder({0, 0}).lineTo({10, 0}).lineTo({10, 10}).lineTo({0, 0}).open();
        for (const Contour& one : {single, bow, around, wave()}) {
            Editing e({one});
            Host host({one});
            const std::size_t last = geom::nodeCount(one) - 1;
            e.node(0);
            QVERIFY(!e.can(Action::Start));
            QVERIFY(!e.act(Action::Start));
            e.node(last, true); // both
            QVERIFY(!e.can(Action::Start));
            e.node(last);
            QVERIFY(e.can(Action::Start));
            const auto edit = e.act(Action::Start);
            QVERIFY(edit);
            QCOMPARE(host.doesAsShown(*edit), QString());
            QCOMPARE(edit->shape->contours[0], one.reversed());
            QCOMPARE(e.chosen(), str("0 | "));
            QCOMPARE(*e.place(), one.end());
            QVERIFY(!e.can(Action::Start));
        }
        // Not if there are others, whichever of them is the open one.
        Editing two({single, single});
        for (std::size_t node = 0; node < 4; ++node) {
            two.node(node);
            QVERIFY(!two.can(Action::Start));
            QVERIFY(!two.act(Action::Start));
        }
    }

    // Someone else changes the order of the contours, and one or two of them. Whatever is chosen
    // afterwards is where a chosen one was, unless its own contour is the one that changed.
    void followsAnyOrder() {
        std::mt19937 random(20261225);
        const auto pick = [&](std::size_t n) {
            return std::uniform_int_distribution<std::size_t>(0, n - 1)(random);
        };
        for (int run = 0; run < 3000; ++run) {
            const std::size_t count = 2 + pick(5);
            std::vector<Contour> contours;
            for (std::size_t i = 0; i < count; ++i)
                contours.push_back(square({20.0 * double(i), 0}));
            Editing e(contours);
            const std::size_t node = pick(4 * count);
            e.node(node);
            const Vec2 was = *e.place();
            std::vector<Contour> now = contours;
            std::size_t changed = count;
            if (pick(2)) { // one that is not the chosen one gets a new place
                changed = pick(count);
                if (changed == node / 4)
                    changed = count;
                else
                    now[changed] = square({20.0 * double(changed) + 3, 50});
            }
            std::ranges::shuffle(now, random);
            e.take(drawable(now));
            const auto place = e.place();
            QVERIFY2(place, qPrintable(QString::number(run)));
            QCOMPARE(*place, was);
        }
    }
};

HOBEL_TEST_MAIN(NodeEditorTest)
#include "tst_node_editor.moc"
