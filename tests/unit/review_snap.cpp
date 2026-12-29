// SPDX-License-Identifier: EUPL-1.2
// The reviewer's own tests of what the pointer snaps to.
#include "geom/shapes.h"
#include "shell/sheet_index.h"
#include "support/test_main.h"
#include "support/work_timer.h"

#include <QTest>

#include <algorithm>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <vector>

using namespace hobel;
using namespace hobel::shell;
using Kind = Snap::Kind;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

geom::Contour line(geom::Vec2 a, geom::Vec2 b) {
    return *geom::ContourBuilder(a).lineTo(b).open();
}

geom::Contour box(geom::Vec2 corner, double width, double height) {
    return *geom::ContourBuilder(corner)
                .lineTo({corner.x + width, corner.y})
                .lineTo({corner.x + width, corner.y + height})
                .lineTo({corner.x, corner.y + height})
                .close();
}

proto::DrawablePtr drawable(const QString& id, geom::Contour contour) {
    auto made = std::make_shared<proto::Drawable>();
    made->id = id;
    made->contours = {std::move(contour)};
    return made;
}

proto::ViewLayer layer(const char* id, std::vector<proto::DrawablePtr> drawables) {
    proto::ViewLayer made;
    made.id = str(id);
    made.visible = true;
    made.locked = false;
    made.drawables = std::move(drawables);
    return made;
}

std::shared_ptr<proto::View> view(std::vector<proto::ViewLayer> layers, double side) {
    auto made = std::make_shared<proto::View>();
    proto::ViewSheet sheet;
    sheet.id = str("s1");
    sheet.size = {side, side};
    sheet.layers = std::move(layers);
    made->sheets = {sheet};
    return made;
}

} // namespace

class ReviewSnap : public QObject {
    Q_OBJECT

private slots:
    // Of two outlines within reach it is the nearer one, whichever was drawn first.
    void theNearerOutline_data() {
        QTest::addColumn<bool>("isNearerFirst");
        QTest::newRow("the nearer one drawn first") << true;
        QTest::newRow("the nearer one drawn last") << false;
    }
    void theNearerOutline() {
        QFETCH(const bool, isNearerFirst);
        const auto near = drawable(str("v1"), line({20, 50.5}, {120, 50.5}));
        const auto far = drawable(str("v2"), line({20, 49}, {120, 49}));
        SheetIndex index;
        index.show(
            view({layer("l1", isNearerFirst ? std::vector{near, far} : std::vector{far, near})},
                 200),
            str("s1"));
        const auto snap = index.snap({40, 50}, 2);
        QVERIFY(snap && snap->kind == Kind::Outline);
        QCOMPARE(snap->point.y, 50.5);
    }

    // The same at every size: what is seen on the screen is what counts.
    void atEveryZoom_data() {
        QTest::addColumn<double>("scale");
        for (const double scale : {1e-4, 1e-2, 1.0, 1e2, 1e4})
            QTest::addRow("%g", scale) << scale;
    }
    void atEveryZoom() {
        QFETCH(const double, scale);
        const auto at = [&](double x, double y) { return geom::Vec2{x * scale, y * scale}; };
        SheetIndex index;
        index.show(view({layer("l1", {drawable(str("v1"), box(at(20, 20), 40 * scale, 30 * scale)),
                                      drawable(str("v2"), line(at(30, 10), at(30, 45)))})},
                        200 * scale),
                   str("s1"));
        const double close = 1e-9 * std::max(1.0, scale);
        const auto finds = [&](geom::Vec2 from, Kind kind, geom::Vec2 to) {
            const auto snap = index.snap(from, 2 * scale);
            return snap && snap->kind == kind && geom::distance(snap->point, to) <= close;
        };
        QVERIFY(finds(at(21, 21), Kind::End, at(20, 20)));
        QVERIFY(finds(at(41, 19), Kind::Middle, at(40, 20)));
        QVERIFY(finds(at(41, 36), Kind::Centre, at(40, 35)));
        QVERIFY(finds(at(31, 21), Kind::Crossing, at(30, 20)));
        QVERIFY(finds(at(55, 21), Kind::Outline, at(55, 20)));
        QVERIFY(!index.snap(at(55, 23), 2 * scale));
    }

    // What moves is found nowhere, not even where it crosses what stays.
    void nothingOfWhatMoves() {
        std::mt19937 random(7);
        std::uniform_real_distribution<double> place(10, 150);
        std::vector<proto::DrawablePtr> all;
        std::vector<proto::DrawablePtr> staying;
        IdSet moving;
        for (int i = 0; i < 60; ++i) {
            all.push_back(
                drawable(str("v%1").arg(i), i % 3 ? box({place(random), place(random)}, 20, 9)
                                                  : line({place(random), place(random)},
                                                         {place(random), place(random)})));
            if (i % 2)
                staying.push_back(all.back());
            else
                moving.insert(all.back()->id);
        }
        SheetIndex index;
        index.show(view({layer("l1", all)}, 200), str("s1"));
        SheetIndex alone;
        alone.show(view({layer("l1", staying)}, 200), str("s1"));
        int found = 0;
        for (int i = 0; i < 3000; ++i) {
            const geom::Vec2 point{place(random), place(random)};
            const auto snap = index.snap(point, 1.5, &moving);
            QCOMPARE(snap, alone.snap(point, 1.5));
            found += snap.has_value();
        }
        QVERIFY(found > 100);
    }

    // Everything within reach, as when one looks at a large drawing from far away.
    void manyWithinReach() {
        std::vector<proto::DrawablePtr> all;
        for (int i = 0; i < 100000; ++i)
            all.push_back(
                drawable(str("v%1").arg(i), box({double(i % 400) * 5, double(i / 400) * 5}, 6, 6)));
        SheetIndex index;
        index.show(view({layer("l1", std::move(all))}, 2000), str("s1"));
        qint64 longest = 0;
        for (const double reach : {0.5, 5.0, 50.0, 5000.0}) {
            const hobel::test::WorkTimer timer;
            QVERIFY(index.snap({1000.2, 600.2}, reach).has_value());
            longest = std::max(longest, timer.elapsed());
        }
        QVERIFY2(longest < (hobel::test::kIsSanitized ? 10 : 1) * 2000,
                 qPrintable(str("%1 ms").arg(longest)));
    }
};

HOBEL_TEST_MAIN(ReviewSnap)
#include "review_snap.moc"
