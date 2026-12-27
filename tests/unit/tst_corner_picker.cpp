// SPDX-License-Identifier: EUPL-1.2
// Before the others, as document.h has an Id too, and the compiler warns of the second.
#include "doc/commands.h"
#include "doc/session.h"

#include "shell/corner_picker.h"

#include "doc_samples.h"
#include "geom/intersect.h"
#include "geom/path.h"
#include "geom/transform.h"

#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>
#include <random>

using namespace hobel;
using namespace hobel::shell;
using Kind = CornerPicker::Look::Kind;
using Look = CornerPicker::Look;
using geom::Contour;
using geom::Vec2;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

const PathTool& tool(const char* command) {
    for (const PathTool& one : shapeTools())
        if (str(one.command) == str(command))
            return one;
    qFatal("no %s", command);
}

Contour polygon(const std::vector<Vec2>& points, bool isClosed = true) {
    geom::ContourBuilder builder(points.front());
    for (std::size_t i = 1; i < points.size(); ++i)
        builder.lineTo(points[i]);
    return isClosed ? *builder.close() : *builder.open();
}

// From (0, 0) to (40, 40).
Contour square() {
    return polygon({{0, 0}, {40, 0}, {40, 40}, {0, 40}});
}

struct Sheet {
    std::shared_ptr<proto::View> view = std::make_shared<proto::View>();
    SheetIndex index;
    CornerPicker picker;

    explicit Sheet(std::vector<Contour> contours, bool isLocked = false) {
        proto::ViewSheet sheet;
        sheet.id = str("s1");
        sheet.size = {400.0, 400.0};
        sheet.layers.resize(1);
        sheet.layers[0].id = str("l1");
        sheet.layers[0].visible = true;
        sheet.layers[0].locked = isLocked;
        view->sheets = {sheet};
        add(std::move(contours));
    }
    void add(std::vector<Contour> contours) {
        auto made = std::make_shared<proto::Drawable>();
        auto& all = view->sheets[0].layers[0].drawables;
        made->id = str("v%1").arg(all.size() + 1);
        made->contours = std::move(contours);
        all.push_back(made);
        show();
    }
    void show() {
        view = std::make_shared<proto::View>(*view);
        index.show(view, str("s1"));
    }
    Look at(const char* command, Vec2 point, const std::optional<QJsonObject>& args) {
        return picker.at(index, point, 1.0, tool(command), args);
    }
    void keep(Vec2 point) { picker.keep(index, point, 1.0); }
};

QJsonObject radius(double r) {
    return {{str("radius"), r}};
}
QJsonObject cutter(double r, const char* side = "inside") {
    return {{str("radius"), r},
            {str("clearance"), 0.0},
            {str("side"), str(side)},
            {str("edge"), str("longer")}};
}

const doc::Registry& commands() {
    static const doc::Registry all = [] {
        doc::Registry made;
        if (!doc::addShapeCommands(made))
            qFatal("no commands");
        return made;
    }();
    return all;
}

} // namespace

class CornerPickerTest : public QObject {
    Q_OBJECT

private slots:
    void oneCorner() {
        for (const bool isTurned : {false, true}) {
            Sheet sheet({isTurned ? square().reversed() : square()});
            const Look round = sheet.at("corner.fillet", {39.5, 39.5}, radius(5));
            QCOMPARE(round.kind, Kind::Corner);
            QCOMPARE(round.object, str("v1"));
            QCOMPARE(*round.corner, (Vec2{40, 40}));
            QCOMPARE(round.args.value(str("segments")).toArray(), QJsonArray{2});
            QVERIFY(!round.args.contains(str("at")));
            QVERIFY(!round.args.contains(str("side")));
            QVERIFY(std::abs(round.cut->length() - 2.5 * std::numbers::pi) < 1e-9);

            // The same corner with another tool.
            const Look bevel =
                sheet.at("corner.chamfer", {40, 40}, QJsonObject{{str("distance"), 5.0}});
            QCOMPARE(bevel.kind, Kind::Corner);
            QVERIFY(std::abs(bevel.cut->length() - 5.0 * std::numbers::sqrt2) < 1e-9);

            // Wherever the outline begins, what is shown is the cut and nothing else.
            for (const Vec2 at : {Vec2{0, 0}, Vec2{40, 0}, Vec2{0, 40}}) {
                const Look other = sheet.at("corner.fillet", at, radius(5));
                QCOMPARE(other.corner, at);
                QVERIFY(std::abs(other.cut->length() - 2.5 * std::numbers::pi) < 1e-9);
            }

            QCOMPARE(sheet.at("corner.fillet", {40, 20}, radius(5)).kind, Kind::Nothing);
            QVERIFY(!sheet.at("corner.fillet", {40, 20}, radius(5)).isPick());
        }
    }

    // The strip may say anything about the side: only from one can a cutter not get in.
    void sideOfTheCutter() {
        // An L, of which only the corner at (20, 20) points inwards, and a hole.
        const Contour ell = polygon({{0, 0}, {60, 0}, {60, 20}, {20, 20}, {20, 60}, {0, 60}});
        const Contour hole = polygon({{5, 5}, {15, 5}, {15, 15}, {5, 15}});
        for (const bool isTurned : {false, true})
            for (const bool isHoleTurned : {false, true})
                for (const char* wish : {"inside", "outside", "nesting"}) {
                    Sheet sheet(
                        {isTurned ? ell.reversed() : ell, isHoleTurned ? hole.reversed() : hole});
                    const auto sideAt = [&](Vec2 p) {
                        const Look look = sheet.at("corner.dogbone", p, cutter(3, wish));
                        return look.kind == Kind::Corner && look.cut
                                   ? look.args.value(str("side")).toString()
                                   : QString();
                    };
                    QCOMPARE(sideAt({0, 0}), str("inside"));
                    QCOMPARE(sideAt({60, 20}), str("inside"));
                    QCOMPARE(sideAt({20, 20}), str("outside"));
                    QCOMPARE(sideAt({15, 15}), str("inside"));
                }
    }

    // The first side is the one that it sticks out of.
    void twoSides() {
        for (const bool isTurned : {false, true})
            for (const double angle : {0.0, 45.0, 200.0}) {
                const auto turn = geom::Transform::rotationDegrees(angle, {100, 100});
                const auto back = geom::Transform::rotationDegrees(-angle, {100, 100});
                const Contour shape = square().transformed(turn);
                Sheet sheet({isTurned ? shape.reversed() : shape});
                const Vec2 top = turn({15, 40});
                const Vec2 right = turn({40, 15});
                for (const bool isUp : {true, false}) {
                    QCOMPARE(sheet.at("corner.t-bone", isUp ? top : right, cutter(3)).kind,
                             Kind::Side);
                    sheet.keep(isUp ? top : right);
                    QVERIFY(std::abs(sheet.picker.kept()->length() - 40.0) < 1e-9);
                    const Look look =
                        sheet.at("corner.t-bone", isUp ? right : top, cutter(3, "outside"));
                    QCOMPARE(look.kind, Kind::Corner);
                    QVERIFY(geom::distance(*look.corner, turn({40, 40})) < 1e-9);
                    QCOMPARE(look.args.value(str("side")).toString(), str("inside"));
                    QVERIFY(!look.args.contains(str("edge")));
                    const QJsonArray near = look.args.value(str("edge_near")).toArray();
                    QVERIFY(geom::distance({near[0].toDouble(), near[1].toDouble()},
                                           turn(isUp ? Vec2{20, 40} : Vec2{40, 20})) < 1e-9);
                    const geom::Bounds cut = look.cut->transformed(back).bounds();
                    QVERIFY(std::abs((isUp ? cut.max.y : cut.max.x) - 43.0) < 1e-6);
                    QVERIFY((isUp ? cut.max.x : cut.max.y) < 40.0 + 1e-6);
                    sheet.picker.letGo();
                }
            }
    }

    void sidesThatDoNotMeet() {
        Sheet sheet({square()});
        sheet.add({polygon({{50, 0}, {90, 0}, {90, 40}, {50, 40}})});
        sheet.keep({20, 40});
        const Look again = sheet.at("corner.t-bone", {30, 40}, cutter(3));
        QCOMPARE(again.kind, Kind::Same);
        QVERIFY(!again.side); // it is marked already
        const Look apart = sheet.at("corner.t-bone", {20, 0}, cutter(3));
        QCOMPARE(apart.kind, Kind::Apart);
        QVERIFY(apart.side && !apart.corner && !apart.cut && apart.isPick());
        QCOMPARE(sheet.at("corner.t-bone", {50, 20}, cutter(3)).kind, Kind::Apart);
        QCOMPARE(sheet.at("corner.t-bone", {45, 20}, cutter(3)).kind, Kind::Nothing);
        QCOMPARE(sheet.at("corner.t-bone", {0, 20}, cutter(3)).kind, Kind::Corner);
    }

    // What looks like one side is one.
    void sidesOfPieces() {
        Sheet sheet({polygon({{20, 0}, {40, 0}, {40, 40}, {25, 40}, {10, 40}, {0, 40}, {0, 0}})});
        sheet.keep({35, 40});
        QVERIFY(std::abs(sheet.picker.kept()->length() - 40.0) < 1e-9);
        const Look look = sheet.at("corner.t-bone", {0, 10}, cutter(3));
        QCOMPARE(look.kind, Kind::Corner);
        QCOMPARE(*look.corner, (Vec2{0, 40}));
        QCOMPARE(sheet.at("corner.t-bone", {40, 10}, cutter(3)).corner, (Vec2{40, 40}));
        // Over the start of the outline.
        sheet.picker.letGo();
        sheet.keep({30, 0});
        QVERIFY(std::abs(sheet.picker.kept()->length() - 40.0) < 1e-9);
        QCOMPARE(sheet.at("corner.t-bone", {0, 10}, cutter(3)).corner, (Vec2{0, 0}));
        QCOMPARE(sheet.at("corner.t-bone", {40, 10}, cutter(3)).corner, (Vec2{40, 0}));
    }

    // Half a disc has only two, which meet twice.
    void nearerOfTwoCorners() {
        Sheet sheet({*geom::ContourBuilder({0, 0}).lineTo({40, 0}).arcTo({0, 0}, 1.0).close()});
        sheet.keep({20, 0});
        const auto on = [](double degrees) {
            const double a = degrees * std::numbers::pi / 180.0;
            return Vec2{20 + 20 * std::cos(a), 20 * std::sin(a)};
        };
        QCOMPARE(sheet.at("corner.t-bone", on(60), cutter(3)).corner, (Vec2{40, 0}));
        QCOMPARE(sheet.at("corner.t-bone", on(120), cutter(3)).corner, (Vec2{0, 0}));
    }

    void whyNothingIsDone() {
        Sheet sheet({square(), polygon({{100, 0}, {140, 0}, {160, 40}, {100, 40}})});
        QCOMPARE(sheet.at("corner.fillet", {40, 40}, radius(50)).why,
                 geom::CornerResult::EdgeTooShort);
        QCOMPARE(sheet.at("corner.fillet", {40, 40}, radius(50)).kind, Kind::Left);
        sheet.keep({120, 0});
        const Look slanted = sheet.at("corner.t-bone", {150, 20}, cutter(3));
        QCOMPARE(slanted.kind, Kind::Left);
        QCOMPARE(slanted.why, geom::CornerResult::NotRightAngle);
        QVERIFY(slanted.isPick() && !slanted.cut);

        // The command takes all contours of an object or none.
        Sheet open({square(), polygon({{100, 0}, {140, 0}, {140, 40}}, false)});
        QCOMPARE(open.at("corner.dogbone", {40, 40}, cutter(3)).kind, Kind::Open);
        QCOMPARE(open.at("corner.fillet", {140, 0}, radius(3)).kind, Kind::Corner);
        QCOMPARE(open.at("corner.fillet", {100, 0}, radius(3)).kind, Kind::Nothing);

        Sheet locked({square()}, true);
        QCOMPARE(locked.at("corner.fillet", {40, 40}, radius(3)).kind, Kind::Locked);
        QCOMPARE(locked.at("corner.t-bone", {40, 20}, cutter(3)).kind, Kind::Locked);
        QVERIFY(!locked.at("corner.t-bone", {40, 20}, cutter(3)).isPick());
    }

    // An open outline does not go on at its end, also if that is where it began.
    void endsThatMeet() {
        const Contour open = polygon({{0, 0}, {40, 0}, {40, 40}, {0, 40}, {0, 0}}, false);
        QVERIFY(!open.closed());
        Sheet sheet({open});
        sheet.keep({0, 20});
        QCOMPARE(sheet.at("corner.t-bone", {20, 0}, cutter(3)).kind, Kind::Apart);
        QCOMPARE(sheet.at("corner.t-bone", {20, 40}, cutter(3)).kind, Kind::Open);
        sheet.picker.letGo();
        sheet.keep({20, 0});
        QCOMPARE(sheet.at("corner.t-bone", {0, 20}, cutter(3)).kind, Kind::Apart);
    }

    // The cutter is larger by the clearance, and another tool is not the one before.
    void cutterAndTool() {
        Sheet sheet({square()});
        QJsonObject args = cutter(3);
        const double exact = sheet.at("corner.dogbone", {40, 40}, args).cut->length();
        const double rounded = sheet.at("corner.fillet", {40, 40}, args).cut->length();
        QVERIFY(std::abs(rounded - 1.5 * std::numbers::pi) < 1e-9);
        QVERIFY(std::abs(exact - rounded) > 1.0);
        args.insert(str("clearance"), 1.0);
        QVERIFY(sheet.at("corner.dogbone", {40, 40}, args).cut->length() > exact + 1.0);
    }

    // While a number is half typed the corner is still there, but no cut.
    void withoutArguments() {
        Sheet sheet({square()});
        const Look look = sheet.at("corner.fillet", {40, 40}, std::nullopt);
        QCOMPARE(look.kind, Kind::Corner);
        QVERIFY(look.corner && !look.cut);
        QVERIFY(sheet.at("corner.fillet", {40, 40}, radius(3)).cut);
        const double before = sheet.at("corner.fillet", {40, 40}, radius(3)).cut->length();
        QVERIFY(sheet.at("corner.fillet", {40, 40}, radius(6)).cut->length() > before + 1.0);
    }

    // Counted through all outlines of the object, as the command does.
    void numberOfACorner() {
        const Contour other = polygon({{40, 40}, {80, 40}, {80, 80}, {40, 80}});
        Sheet sheet({square(), other});
        const Look look = sheet.at("corner.fillet", {80, 80}, radius(5));
        QCOMPARE(look.args.value(str("segments")).toArray(), QJsonArray{6});
    }

    // An outline with one corner goes from it all the way round. A line drawn in pieces is
    // divided where the halves are most alike.
    void twoSidesOfOneCorner() {
        for (const bool isTurned : {false, true}) {
            const Contour drop = *geom::ContourBuilder({0, 0})
                                      .lineTo({40, 0})
                                      .arcTo({40, 40}, 1.0)
                                      .arcTo({0, 0}, std::tan(std::numbers::pi / 8))
                                      .close();
            Sheet sheet({isTurned ? drop.reversed() : drop});
            sheet.keep({10, 0});
            // The line and the arc after it, as that is nearer to one half than the line alone.
            QVERIFY(std::abs(sheet.picker.kept()->length() - (40.0 + 20.0 * std::numbers::pi)) <
                    1e-9);
            const Vec2 far = sheet.view->sheets[0]
                                 .layers[0]
                                 .drawables[0]
                                 ->contours[0]
                                 .segments()[isTurned ? 0 : 2]
                                 .pointAt(0.5);
            const Look look = sheet.at("corner.t-bone", far, cutter(3));
            QVERIFY(look.kind == Kind::Corner || look.kind == Kind::Left);
            QCOMPARE(*look.corner, (Vec2{0, 0}));
            QVERIFY(look.side && *look.side != *sheet.picker.kept());
            QVERIFY(std::abs(look.side->length() - 20.0 * std::numbers::pi) < 1e-9);
            QCOMPARE(sheet.at("corner.t-bone", {12, 0}, cutter(3)).kind, Kind::Same);
        }
    }

    // A single curve that comes back to its start: its halves are the two sides.
    void oneClosedCurve() {
        const Contour leaf =
            *geom::ContourBuilder({0, 0}).cubicTo({60, 0}, {0, 60}, {0, 0}).close();
        const Vec2 low = leaf.segments()[0].pointAt(0.25);
        const Vec2 high = leaf.segments()[0].pointAt(0.75);
        QVERIFY(low.y < low.x && high.x < high.y);
        for (const bool isTurned : {false, true})
            for (const bool isLowFirst : {false, true}) {
                Sheet sheet({isTurned ? leaf.reversed() : leaf});
                const Vec2 first = isLowFirst ? low : high;
                QCOMPARE(sheet.at("corner.t-bone", first, cutter(2)).kind, Kind::Side);
                sheet.keep(first);
                QVERIFY(std::abs(sheet.picker.kept()->length() - leaf.length() / 2) < 1e-6);
                QCOMPARE(sheet
                             .at("corner.t-bone",
                                 leaf.segments()[0].pointAt(isLowFirst ? 0.3 : 0.7), cutter(2))
                             .kind,
                         Kind::Same);
                const Look look = sheet.at("corner.t-bone", isLowFirst ? high : low, cutter(2));
                QCOMPARE(look.kind, Kind::Corner);
                QCOMPARE(*look.corner, (Vec2{0, 0}));
                QVERIFY(look.side && *look.side != *sheet.picker.kept());
                // It sticks out of the side that was clicked first.
                const geom::Bounds cut = look.cut->bounds();
                QVERIFY((cut.min.y < -1.9) == isLowFirst);
                QVERIFY((cut.min.x < -1.9) == !isLowFirst);
            }
    }

    // The same with a short line between the corner and the curve, at either end of it. The curve
    // is nearly all of the outline, and both of its ends can be clicked.
    void shortLineAndLongCurve() {
        for (const double size : {0.002, 0.3, 6.0})
            for (int variant = 0; variant < 8; ++variant) {
                const bool isTurned = variant & 1;
                const bool isLowFirst = variant & 2;
                std::vector<geom::Segment> all{
                    geom::Segment::line({0, 0}, {size, 0}),
                    geom::Segment::cubic({size, 0}, {60 + size, 0}, {0, 60}, {0, 0})};
                const Vec2 low = all[1].pointAt(0.2);
                const Vec2 high = all[1].pointAt(0.8);
                if (variant & 4)
                    std::ranges::rotate(all, all.begin() + 1);
                const Contour leaf = *Contour::fromSegments(std::move(all), true);
                Sheet sheet({isTurned ? leaf.reversed() : leaf});
                sheet.keep(isLowFirst ? low : high);
                const double kept = sheet.picker.kept()->length();
                const Look same =
                    sheet.at("corner.t-bone", isLowFirst ? Vec2{size / 2, 0} : high, cutter(1));
                QCOMPARE(same.kind, Kind::Same);
                const Look look = sheet.at("corner.t-bone", isLowFirst ? high : low, cutter(1));
                QCOMPARE(*look.corner, (Vec2{0, 0}));
                QVERIFY(look.side);
                QVERIFY(std::abs(look.side->length() + kept - leaf.length()) < 1e-6);
                QVERIFY(std::min(look.side->length(), kept) > leaf.length() / 4);
                // The edge that was clicked first is the one that the command is told.
                const auto near = look.args.value(str("edge_near")).toArray();
                const Vec2 told{near[0].toDouble(), near[1].toDouble()};
                if (isLowFirst)
                    QVERIFY(geom::distance(told, {size / 2, 0}) < 1e-9);
                else
                    QVERIFY(told.y > told.x);
                if (size < 1.0) {
                    QVERIFY(look.kind == Kind::Corner || look.kind == Kind::Left);
                    continue;
                }
                QCOMPARE(look.kind, Kind::Corner);
                const geom::Bounds cut = look.cut->bounds();
                QVERIFY((cut.min.y < -0.9) == isLowFirst);
                QVERIFY((cut.min.x < -0.9) == !isLowFirst);
            }
    }

    // Four parts that touch. Each side of a corner is one that another part has too, but only one
    // part has both.
    void oneOfFour() {
        const auto part = [](double x, double y) {
            return polygon({{x, y}, {x + 40, y}, {x + 40, y + 40}, {x, y + 40}});
        };
        for (int which = 0; which < 4; ++which) {
            Sheet sheet({part(0, 0)});
            sheet.add({part(40, 0)});
            sheet.add({part(0, 40)});
            sheet.add({part(40, 40)});
            const Vec2 upright{40, which < 2 ? 20.0 : 60.0};
            const Vec2 level{which % 2 ? 60.0 : 20.0, 40};
            for (const bool isUprightFirst : {false, true}) {
                sheet.keep(isUprightFirst ? upright : level);
                const Look look =
                    sheet.at("corner.t-bone", isUprightFirst ? level : upright, cutter(3));
                QCOMPARE(look.kind, Kind::Corner);
                QCOMPARE(look.object, str("v%1").arg(which + 1));
                QCOMPARE(*look.corner, (Vec2{40, 40}));
                const auto near = look.args.value(str("edge_near")).toArray();
                QCOMPARE(near[isUprightFirst ? 0 : 1].toDouble(), 40.0);
            }
        }
        // Two sides of different parts that no part has both of.
        Sheet sheet({part(0, 0)});
        sheet.add({part(40, 40)});
        sheet.keep({20, 40});
        QCOMPARE(sheet.at("corner.t-bone", {40, 60}, cutter(3)).kind, Kind::Apart);
    }

    // Review of 78ca346. Loops with one right angle, turned anyhow, cut anywhere into up to five
    // pieces, started anywhere and run through both ways. Any two places that belong to different
    // sides cut the corner, and the cut sticks out of the side that was clicked first.
    void loopsInAnyPieces() {
        std::mt19937 random(20261227);
        const auto any = [&](double low, double high) {
            return std::uniform_real_distribution(low, high)(random);
        };
        int corners = 0;
        for (int run = 0; run < 400; ++run) {
            const double wide = any(40, 120);
            const double high = any(40, 120);
            geom::Segment rest = geom::Segment::cubic({0, 0}, {wide, 0}, {0, high}, {0, 0});
            std::vector<geom::Segment> all;
            for (int cuts = std::uniform_int_distribution(0, 4)(random); cuts > 0; --cuts) {
                const auto [first, second] = rest.split(any(0.05, 0.95));
                all.push_back(first);
                rest = second;
            }
            all.push_back(rest);
            std::ranges::rotate(
                all, all.begin() + std::uniform_int_distribution(0, int(all.size()) - 1)(random));
            const auto turn = geom::Transform::rotationDegrees(any(0, 360), {});
            Contour loop = Contour::fromSegments(std::move(all), true)->transformed(turn);
            if (run % 2)
                loop = loop.reversed();
            const geom::Segment curve =
                geom::Segment::cubic({0, 0}, {wide, 0}, {0, high}, {0, 0}).transformed(turn)[0];
            const Vec2 along = turn({1, 0});
            const Vec2 up = turn({0, 1});
            // The sides meet somewhere in the middle half of the length.
            const auto until = [&](double t) { return curve.split(t).first.length(); };
            double t = 0;
            do
                t = any(0.02, 0.5);
            while (until(t) > 0.24 * curve.length());
            const Vec2 low = curve.pointAt(t);
            do
                t = any(0.5, 0.98);
            while (until(t) < 0.76 * curve.length());
            const Vec2 far = curve.pointAt(t);
            for (const bool isLowFirst : {true, false}) {
                const auto told = str("Run %1, %2 pieces, %3")
                                      .arg(run)
                                      .arg(loop.segments().size())
                                      .arg(isLowFirst);
                Sheet sheet({loop});
                sheet.keep(isLowFirst ? low : far);
                const auto kept = sheet.picker.kept();
                QVERIFY2(kept, qPrintable(told));
                const Look look = sheet.at("corner.t-bone", isLowFirst ? far : low, cutter(1.5));
                QVERIFY2(look.corner && geom::distance(*look.corner, {0, 0}) < 1e-6,
                         qPrintable(told + str(" kind %1").arg(int(look.kind))));
                QVERIFY2(look.side, qPrintable(told));
                QVERIFY2(std::abs(look.side->length() + kept->length() - loop.length()) < 1e-3,
                         qPrintable(told));
                if (look.kind != Kind::Corner)
                    continue;
                ++corners;
                double below = 0;
                double left = 0;
                for (const geom::Segment& one : look.cut->segments())
                    for (int i = 0; i <= 8; ++i) {
                        const Vec2 p = one.pointAt(i / 8.0);
                        below = std::min(below, p.x * up.x + p.y * up.y);
                        left = std::min(left, p.x * along.x + p.y * along.y);
                    }
                QVERIFY2((below < -1.3) == isLowFirst, qPrintable(told));
                QVERIFY2((left < -1.3) == !isLowFirst, qPrintable(told));
            }
        }
        qInfo() << "Cut" << corners << "of 800";
        QVERIFY(corners > 400);
    }

    // Review of 78ca346. A part that lies on another one, or shares a side with one that is turned
    // the other way round. What is cut has to have both sides.
    void partsOnEachOther() {
        const Contour wide = polygon({{0, 0}, {80, 0}, {80, 40}, {0, 40}});
        for (const bool isTurned : {false, true})
            for (const bool isWideInFront : {false, true}) {
                const Contour narrow = isTurned ? square().reversed() : square();
                Sheet sheet({isWideInFront ? narrow : wide});
                sheet.add({isWideInFront ? wide : narrow});
                const QString small = str(isWideInFront ? "v1" : "v2");
                // Only the narrow one has the side at 40; the lower side both have.
                for (const bool isSharedFirst : {false, true}) {
                    sheet.keep(isSharedFirst ? Vec2{20, 0} : Vec2{40, 20});
                    const Look look = sheet.at(
                        "corner.t-bone", isSharedFirst ? Vec2{40, 20} : Vec2{20, 0}, cutter(3));
                    QCOMPARE(look.kind, Kind::Corner);
                    QCOMPARE(look.object, small);
                    QCOMPARE(*look.corner, (Vec2{40, 0}));
                }
                // And only the wide one the side at 80.
                sheet.keep({60, 0});
                const Look look = sheet.at("corner.t-bone", {80, 20}, cutter(3));
                QCOMPARE(look.kind, Kind::Corner);
                QCOMPARE(look.object, str(isWideInFront ? "v2" : "v1"));
                // At 0,0 both have both.
                sheet.keep({20, 0});
                QCOMPARE(sheet.at("corner.t-bone", {0, 20}, cutter(3)).kind, Kind::Corner);
            }
    }

    // One without any corner is one side, wherever it is clicked.
    void circleIsOneSide() {
        Sheet sheet({*geom::ContourBuilder({0, 0}).arcTo({40, 0}, 1.0).arcTo({0, 0}, 1.0).close()});
        for (const Vec2 first : {Vec2{20, 20}, Vec2{20, -20}}) {
            sheet.keep(first);
            for (const Vec2 second : {Vec2{20, 20}, Vec2{20, -20}})
                QCOMPARE(sheet.at("corner.t-bone", second, cutter(3)).kind, Kind::Same);
        }
    }

    // Where two objects have a side in common, the other side says which of them is meant, in
    // both orders.
    void sideInCommon() {
        for (const bool isInFront : {false, true}) {
            const Contour right = polygon({{40, 0}, {80, 0}, {80, 40}, {40, 40}});
            Sheet sheet({isInFront ? right : square()});
            sheet.add({isInFront ? square() : right});
            const QString left = isInFront ? str("v2") : str("v1");
            const Vec2 common{40, 20};
            for (const Vec2 own : {Vec2{20, 40}, Vec2{60, 40}})
                for (const bool isCommonFirst : {false, true}) {
                    sheet.picker.letGo();
                    sheet.keep(isCommonFirst ? common : own);
                    const Look look =
                        sheet.at("corner.t-bone", isCommonFirst ? own : common, cutter(3));
                    QCOMPARE(look.kind, Kind::Corner);
                    QCOMPARE(*look.corner, (Vec2{40, 40}));
                    QCOMPARE(look.object == left, own.x < 40);
                }
        }
        // The side that is marked is that of the same object, also where the other one is longer.
        for (const bool isInFront : {false, true}) {
            const Contour tall = polygon({{40, -20}, {80, -20}, {80, 60}, {40, 60}});
            Sheet sheet({isInFront ? tall : square()});
            sheet.add({isInFront ? square() : tall});
            sheet.keep({20, 40});
            const Look look = sheet.at("corner.t-bone", {40, 20}, cutter(3));
            QCOMPARE(look.kind, Kind::Corner);
            QVERIFY(look.side && std::abs(look.side->length() - 40.0) < 1e-9);
        }
        // Just beside the corner the first side is near too, but it makes no corner with itself.
        Sheet beside({square()});
        beside.add({polygon({{40, 0}, {80, 0}, {80, 40}, {40, 40}})});
        beside.keep({40, 20});
        const Look own = beside.at("corner.t-bone", {39.5, 39.8}, cutter(3));
        QCOMPARE(own.kind, Kind::Corner);
        QCOMPARE(own.object, str("v1"));
        // Only if they do lie on each other.
        Sheet apart({square()});
        apart.add({polygon({{40.5, 0}, {80, 0}, {80, 40}, {40.5, 40}})});
        apart.keep({40, 20});
        QCOMPARE(apart.at("corner.t-bone", {60, 40}, cutter(3)).kind, Kind::Apart);
    }

    // Outlines of one object that touch, cover each other or run the other way: what is shown is
    // what the command does to this one, and to no other.
    void severalOutlines() {
        std::mt19937 random(20261225);
        const auto pick = [&](int n) { return int(random() % unsigned(n)); };
        int cuts = 0;
        for (int round = 0; round < 80; ++round) {
            std::vector<Contour> all;
            for (int i = 0; i < 2 + pick(3); ++i) {
                const double x = 20.0 * pick(3);
                const double y = 20.0 * pick(3);
                const double w = 20.0 * (1 + pick(2));
                std::vector<Vec2> points{{x, y}, {x + w, y}, {x + w, y + 20}, {x, y + 20}};
                std::rotate(points.begin(), points.begin() + pick(4), points.end());
                const Contour made = polygon(points);
                all.push_back(pick(2) ? made : made.reversed());
            }
            for (const char* command : {"corner.fillet", "corner.dogbone", "corner.t-bone"}) {
                Sheet sheet({all});
                const Vec2 at = all[std::size_t(pick(int(all.size())))]
                                    .segments()[std::size_t(pick(4))]
                                    .start();
                QJsonObject args = str(command) == str("corner.fillet") ? radius(3) : cutter(3);
                if (str(command) == str("corner.dogbone"))
                    args.remove(str("edge"));
                if (str(command) == str("corner.t-bone"))
                    sheet.keep(at + Vec2{pick(2) ? 5.0 : -5.0, 0});
                const Look look = sheet.at(
                    command, str(command) == str("corner.t-bone") ? at + Vec2{0, 5} : at, args);
                if (look.kind != Kind::Corner)
                    continue;
                doc::Project project = hobel::test::emptyProject();
                project.next.object = 2;
                doc::Path path;
                path.contours = all;
                project.sheets = {hobel::test::sheet(
                    str("s1"), str("One"),
                    {hobel::test::layer(str("l1"), str("Cut"),
                                        {std::make_shared<const doc::Object>(
                                            doc::Object{str("v1"), std::move(path), {}})})})};
                doc::Session session(commands(), std::move(project));
                QJsonObject given = look.args;
                given.insert(str("objects"), look.object);
                const auto reply = session.run(str(command), given, doc::Author::Mcp);
                QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message));
                QCOMPARE(reply.value().value.value(str("treated")).toInt(), 1);
                const auto& made = std::get<doc::Path>(
                    doc::findObject(session.project(), str("v1"))->object->content);
                int changed = 0;
                for (std::size_t i = 0; i < all.size(); ++i) {
                    if (made.contours[i] == all[i])
                        continue;
                    ++changed;
                    const auto& now = made.contours[i].segments();
                    for (const geom::Segment& piece : look.cut->segments())
                        QVERIFY(std::ranges::any_of(now, [&](const geom::Segment& s) {
                            return geom::distance(s.pointAt(0.5), piece.pointAt(0.5)) < 1e-9;
                        }));
                }
                QCOMPARE(changed, 1);
                ++cuts;
            }
        }
        QVERIFY2(cuts > 100, qPrintable(QString::number(cuts)));
    }

    // Outlines with one corner: whichever way they run and wherever they start, a click close to
    // the corner on each of its edges makes it.
    void oneCornerAnyStart() {
        std::mt19937 random(7);
        const auto between = [&](double low, double high) {
            return std::uniform_real_distribution(low, high)(random);
        };
        for (int round = 0; round < 60; ++round) {
            // From the corner to the right, round an arc of 270 degrees, and back from above. The
            // lines are in pieces.
            const double r = between(5, 60);
            std::vector<geom::Segment> all;
            const auto pieces = [&](Vec2 from, Vec2 to) {
                const int n = 1 + round % 4;
                for (int i = 0; i < n; ++i)
                    all.push_back(geom::Segment::line(from + (to - from) * (double(i) / n),
                                                      from + (to - from) * (double(i + 1) / n)));
            };
            pieces({0, 0}, {r, 0});
            all.push_back(geom::Segment::arc({r, 0}, {0, r}, std::tan(3 * std::numbers::pi / 8)));
            pieces({0, r}, {0, 0});
            std::ranges::rotate(all, all.begin() + long(random() % all.size()));
            Contour drop = *Contour::fromSegments(std::move(all), true);
            if (round % 2)
                drop = drop.reversed();
            Sheet sheet({drop});
            for (const bool isTurned : {false, true}) {
                sheet.picker.letGo();
                sheet.keep(isTurned ? Vec2{0, 2} : Vec2{2, 0});
                const Look look =
                    sheet.at("corner.t-bone", isTurned ? Vec2{2, 0} : Vec2{0, 2}, cutter(1));
                QCOMPARE(look.kind, Kind::Corner);
                QCOMPARE(*look.corner, (Vec2{0, 0}));
            }
        }
    }

    // Neither side of it is the inside, and the command leaves it alone.
    void bowTie() {
        Sheet sheet({polygon({{0, 0}, {40, 40}, {40, 0}, {0, 40}})});
        const Look look = sheet.at("corner.dogbone", {40, 40}, cutter(3));
        QCOMPARE(look.kind, Kind::Crossed);
        QVERIFY(!look.cut && look.corner);
        QVERIFY(sheet.at("corner.fillet", {40, 40}, radius(3)).cut);
    }

    // A side that was clicked while its object was about to change is looked for again.
    void heldSideThatChanges() {
        Sheet sheet({square()});
        sheet.add({polygon({{50, 0}, {90, 0}, {90, 40}, {50, 40}})});
        auto& all = sheet.view->sheets[0].layers[0].drawables;
        const auto change = [&](Contour contour) {
            auto& now = sheet.view->sheets[0].layers[0].drawables;
            auto made = std::make_shared<proto::Drawable>(*now[0]);
            made->contours = {std::move(contour)};
            now[0] = made;
            sheet.show();
        };
        QCOMPARE(all.size(), std::size_t(2));
        sheet.picker.keep(sheet.index, {20, 40}, 1.0, true);
        QCOMPARE(*sheet.picker.keptAt(), (Vec2{20, 40}));
        change(polygon({{0, 0}, {40, 0}, {40, 30}, {30, 40}, {0, 40}}));
        sheet.picker.check(sheet.index, true);
        QVERIFY(std::abs(sheet.picker.kept()->length() - 30.0) < 1e-9);
        change(square());
        sheet.picker.check(sheet.index, false);
        QVERIFY(std::abs(sheet.picker.kept()->length() - 40.0) < 1e-9);
        sheet.picker.expectChange();
        change(square());
        sheet.picker.check(sheet.index, false);
        QVERIFY(sheet.picker.kept());
        // Now nothing of the person's own is on its way any more.
        change(square());
        sheet.picker.check(sheet.index, false);
        QVERIFY(!sheet.picker.kept());

        // Once it is as it was to become, or if it was none of the person's own, it is not either.
        for (const bool wasChanging : {true, false}) {
            sheet.picker.keep(sheet.index, {20, 40}, 1.0, wasChanging);
            sheet.picker.check(sheet.index, !wasChanging);
            QVERIFY(sheet.picker.kept());
            change(square());
            sheet.picker.check(sheet.index, true);
            QVERIFY(!sheet.picker.kept());
        }

        // Also gone if there is nothing, or something else.
        for (const double x : {200.0, 0.0}) {
            sheet.picker.keep(sheet.index, {20, 40}, 1.0, true);
            QVERIFY(sheet.picker.kept());
            if (x == 0.0)
                sheet.add({square()});
            change(polygon({{200, 0}, {240, 0}, {240, 40}, {200, 40}}));
            sheet.picker.check(sheet.index, true);
            QVERIFY(!sheet.picker.kept());
            change(square());
        }
    }

    void heldSideThatIsGone() {
        Sheet sheet({square()});
        sheet.add({polygon({{50, 0}, {90, 0}, {90, 40}, {50, 40}})});
        sheet.keep({20, 40});
        // Another object may change.
        auto& all = sheet.view->sheets[0].layers[0].drawables;
        all[1] = std::make_shared<proto::Drawable>(*all[1]);
        sheet.show();
        sheet.picker.check(sheet.index);
        QVERIFY(sheet.picker.kept());
        auto& now = sheet.view->sheets[0].layers[0].drawables;
        now[0] = std::make_shared<proto::Drawable>(*now[0]);
        sheet.show();
        QCOMPARE(sheet.at("corner.t-bone", {40, 20}, cutter(3)).kind, Kind::Side);
        QVERIFY(!sheet.picker.kept());
    }

    // Of a curve drawn with short lines and a corner beside it, the corner.
    void sharpBeforeFlat() {
        std::vector<Vec2> points{{0, 0}, {40, 0}, {40, 40}};
        for (int i = 1; i < 10; ++i)
            points.push_back({40 - 0.3 * i, 40 + 0.05 * i * i});
        points.push_back({0, 60});
        Sheet sheet({polygon(points)});
        QCOMPARE(sheet.at("corner.fillet", {39.7, 40.05}, radius(0.1)).corner, (Vec2{40, 40}));
        // Where there is no other, a flat one will do.
        QVERIFY(sheet.at("corner.fillet", {37.8, 42.5}, radius(0.1)).corner);
    }

    void hints() {
        const PathTool& corner = tool("corner.fillet");
        const PathTool& sides = tool("corner.t-bone");
        QStringList all{cornerHint(corner, false), cornerHint(sides, false),
                        cornerHint(sides, true)};
        for (const Kind kind : {Kind::Locked, Kind::Apart, Kind::Open}) {
            Look look;
            look.kind = kind;
            all << cornerHint(sides, true, look);
        }
        using Result = geom::CornerResult;
        for (const Result why : {Result::NoCorner, Result::Reachable, Result::EdgeTooShort,
                                 Result::CutsContour, Result::NotRightAngle, Result::NoFit}) {
            Look look;
            look.kind = Kind::Left;
            look.why = why;
            all << cornerHint(sides, true, look);
        }
        QVERIFY(!all.contains(QString()));
        QCOMPARE(all.removeDuplicates(), 0);
    }

    // Whatever the outline, what is shown is what the command then does, and where it says why
    // not, the command does nothing for the same reason.
    void showsWhatTheCommandDoes_data() {
        QTest::addColumn<double>("scale");
        QTest::newRow("tiny") << 0.02;
        QTest::newRow("usual") << 1.0;
        QTest::newRow("huge") << 2000.0;
    }
    void showsWhatTheCommandDoes() {
        QFETCH(double, scale);
        std::mt19937 random(20261224);
        const auto between = [&](double low, double high) {
            return std::uniform_real_distribution(low, high)(random);
        };
        const std::map<geom::CornerResult, QString> reasons{
            {geom::CornerResult::NoCorner, str("no_corner")},
            {geom::CornerResult::Reachable, str("reachable")},
            {geom::CornerResult::EdgeTooShort, str("edge_too_short")},
            {geom::CornerResult::CutsContour, str("cuts_contour")},
            {geom::CornerResult::NotRightAngle, str("not_right_angle")},
            {geom::CornerResult::NoFit, str("no_fit")}};
        int cuts = 0;
        int left = 0;
        for (int round = 0; round < 60; ++round) {
            const bool isSquare = round % 3 == 0; // else there is hardly a T-bone
            const int n = isSquare ? 4 : 3 + round % 6;
            const double turn = between(0.0, 2.0 * std::numbers::pi);
            std::vector<Vec2> points;
            for (int i = 0; i < n; ++i) {
                const double a = turn + 2.0 * std::numbers::pi * i / n;
                const double r = scale * (isSquare ? 20.0 : between(5.0, 30.0));
                points.push_back({100 * scale + r * std::cos(a), 100 * scale + r * std::sin(a)});
            }
            geom::ContourBuilder builder(points[0]);
            for (int i = 1; i <= n; ++i) {
                const Vec2 to = points[std::size_t(i % n)];
                if (!isSquare && random() % 4 == 0)
                    builder.arcTo(to, between(-0.6, 0.6));
                else if (i < n)
                    builder.lineTo(to);
            }
            Contour contour = *builder.close();
            if (random() % 2)
                contour = contour.reversed();
            for (const char* command :
                 {"corner.fillet", "corner.chamfer", "corner.dogbone", "corner.t-bone"})
                for (std::size_t vertex = 0; vertex < contour.segments().size(); ++vertex) {
                    const auto& all = contour.segments();
                    const Vec2 at = all[vertex].start();
                    if (std::abs(geom::turnAt(contour, vertex)) < 0.3)
                        continue; // too flat to be pointed at, or one side with the next
                    const double size = scale * between(0.2, 6.0);
                    const bool isTurned = random() % 2;
                    QJsonObject args = cutter(size, isTurned ? "outside" : "nesting");
                    if (str(command) == str("corner.fillet"))
                        args = radius(size);
                    if (str(command) == str("corner.dogbone"))
                        args.remove(str("edge"));
                    if (str(command) == str("corner.chamfer"))
                        args = {{str("distance"), size}};
                    Sheet sheet({contour});
                    const double reach = 1e-3 * scale;
                    Look look;
                    if (str(command) == str("corner.t-bone")) {
                        const std::size_t before = (vertex + all.size() - 1) % all.size();
                        Vec2 first = all[before].pointAt(0.9);
                        Vec2 second = all[vertex].pointAt(0.1);
                        if (isTurned)
                            std::swap(first, second);
                        sheet.picker.keep(sheet.index, first, reach);
                        look = sheet.picker.at(sheet.index, second, reach, tool(command), args);
                        if (look.kind == Kind::Same || look.kind == Kind::Nothing)
                            continue;
                    } else {
                        look = sheet.picker.at(sheet.index, at, reach, tool(command), args);
                    }
                    QVERIFY(look.kind == Kind::Corner || look.kind == Kind::Left);
                    QCOMPARE(*look.corner, at);

                    doc::Project project = hobel::test::emptyProject();
                    project.next.object = 2;
                    doc::Path path;
                    path.contours = {contour};
                    project.sheets = {hobel::test::sheet(
                        str("s1"), str("One"),
                        {hobel::test::layer(str("l1"), str("Cut"),
                                            {std::make_shared<const doc::Object>(
                                                doc::Object{str("v1"), std::move(path), {}})})})};
                    doc::Session session(commands(), std::move(project));
                    QJsonObject given = look.args;
                    given.insert(str("objects"), look.object);
                    const auto reply = session.run(str(command), given, doc::Author::Mcp);
                    QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message));
                    const QJsonObject& value = reply.value().value;
                    const auto& made = std::get<doc::Path>(
                        doc::findObject(session.project(), str("v1"))->object->content);
                    if (look.kind == Kind::Left) {
                        ++left;
                        QCOMPARE(value.value(str("treated")).toInt(), 0);
                        QCOMPARE(value.value(str("skipped"))[0][str("reason")].toString(),
                                 reasons.at(look.why));
                        QCOMPARE(made.contours[0], contour);
                        continue;
                    }
                    ++cuts;
                    QVERIFY(look.cut);
                    QCOMPARE(value.value(str("treated")).toInt(), 1);
                    QCOMPARE(value.value(str("skipped_total")).toInt(), 0);
                    // All that is new is shown, and nothing else.
                    std::size_t shown = 0;
                    for (const geom::Segment& s : made.contours[0].segments()) {
                        const Vec2 middle = s.pointAt(0.5);
                        const bool isOld = std::ranges::any_of(all, [&](const auto& edge) {
                            return geom::distance(
                                       edge.pointAt(geom::nearestParameter(edge, middle)),
                                       middle) <= 1e-6;
                        });
                        const bool isShown = std::ranges::count(look.cut->segments(), s) > 0;
                        shown += isShown;
                        QVERIFY(isOld != isShown);
                    }
                    QCOMPARE(shown, look.cut->segments().size());
                }
        }
        QVERIFY(cuts > 500 && left > 100);
    }
};

HOBEL_TEST_MAIN(CornerPickerTest)
#include "tst_corner_picker.moc"
