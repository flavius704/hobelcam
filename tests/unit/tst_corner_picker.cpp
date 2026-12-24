// SPDX-License-Identifier: EUPL-1.2
#include "shell/corner_picker.h"

#include "geom/path.h"
#include "geom/transform.h"

#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <numbers>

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
            QCOMPARE(round.args.value(str("at")).toArray(), (QJsonArray{QJsonArray{40.0, 40.0}}));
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
        for (const Result why :
             {Result::NoCorner, Result::Reachable, Result::EdgeTooShort, Result::CutsContour,
              Result::NotRightAngle, Result::NoFit, Result::CubicEdge}) {
            Look look;
            look.kind = Kind::Left;
            look.why = why;
            all << cornerHint(sides, true, look);
        }
        QVERIFY(!all.contains(QString()));
        QCOMPARE(all.removeDuplicates(), 0);
    }
};

HOBEL_TEST_MAIN(CornerPickerTest)
#include "tst_corner_picker.moc"
