// SPDX-License-Identifier: EUPL-1.2
#include "io/svg_write.h"

#include "doc_samples.h"
#include "geom/intersect.h"
#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "io/export_shapes.h"
#include "io/svg_read.h"
#include "support/imported_text.h"
#include "support/test_main.h"

#include <QTest>

#include <cmath>
#include <numbers>
#include <random>

using namespace hobel;
using namespace hobel::io;
using namespace hobel::test;
using namespace Qt::StringLiterals;
using geom::Contour;
using geom::Segment;
using geom::Vec2;

namespace {

doc::ObjectPtr object(const doc::Id& id, std::vector<Contour> contours, doc::Live live = {}) {
    doc::Path path;
    path.contours = std::move(contours);
    path.live = std::move(live);
    return std::make_shared<const doc::Object>(doc::Object{id, std::move(path), {}});
}

// The sheet of doc_samples.h is 600 x 400.
Exported written(std::vector<doc::LayerPtr> layers) {
    return writeSvg(*sheet(u"s1"_s, u"Sheet"_s, std::move(layers)));
}

// The data of the only path, for one contour.
QByteArray dataOf(const Contour& contour) {
    const QByteArray file = written({layer(u"l1"_s, u"A"_s, {object(u"v1"_s, {contour})})}).bytes;
    const qsizetype from = file.indexOf(" d=\"");
    if (from < 0)
        return file;
    return file.mid(from + 4, file.indexOf('"', from + 4) - from - 4);
}

double farthest(const Contour& from, const Contour& to) {
    double result = 0.0;
    for (const Segment& segment : from.segments()) {
        for (int i = 0; i <= 8; ++i) {
            const Vec2 p = segment.pointAt(i / 8.0);
            double nearest = std::numeric_limits<double>::infinity();
            for (const Segment& other : to.segments())
                nearest = std::min(
                    nearest, geom::distance(p, other.pointAt(geom::nearestParameter(other, p))));
            result = std::max(result, nearest);
        }
    }
    return result;
}

QString notes(const Exported& result) {
    Imported same;
    same.notes = result.notes;
    return test::notes(same);
}

} // namespace

class TestSvgWrite : public QObject {
    Q_OBJECT
private slots:
    void wholeFile() {
        doc::Layer second = *layer(u"l2"_s, u"Holes & <slots> \"5\""_s,
                                   {object(u"v4"_s, {*geom::arcPath({20, 30}, 5, 0, 180)})});
        second.colour = {255, 128, 0};
        second.visible = false;
        second.locked = true;
        const Exported result =
            written({layer(u"l1"_s, u"Cut"_s,
                           {square(u"v1"_s, 10, 20), group(u"v2"_s, {square(u"v3"_s, 0, 0)})}),
                     std::make_shared<const doc::Layer>(second)});
        QCOMPARE(result.bytes,
                 QByteArray(
                     "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                     "<svg xmlns=\"http://www.w3.org/2000/svg\""
                     " xmlns:inkscape=\"http://www.inkscape.org/namespaces/inkscape\""
                     " xmlns:sodipodi=\"http://sodipodi.sourceforge.net/DTD/sodipodi-0.dtd\""
                     " version=\"1.1\" width=\"600mm\" height=\"400mm\" viewBox=\"0 0 600 400\">\n"
                     "<g id=\"l1\" inkscape:groupmode=\"layer\" inkscape:label=\"Cut\""
                     " fill=\"none\" stroke=\"#0000FF\" stroke-width=\"0.25\">\n"
                     " <path id=\"v1\" d=\"M10,380 L11,380 L11,379 L10,379 Z\"/>\n"
                     " <g id=\"v2\">\n"
                     "  <path id=\"v3\" d=\"M0,400 L1,400 L1,399 L0,399 Z\"/>\n"
                     " </g>\n"
                     "</g>\n"
                     "<g id=\"l2\" inkscape:groupmode=\"layer\""
                     " inkscape:label=\"Holes &amp; &lt;slots&gt; &quot;5&quot;\""
                     " style=\"display:none\" sodipodi:insensitive=\"true\""
                     " fill=\"none\" stroke=\"#FF8000\" stroke-width=\"0.25\">\n"
                     " <path id=\"v4\" d=\"M25,370 A5,5 0 0 0 15,370\"/>\n"
                     "</g>\n"
                     "</svg>\n"));
        QCOMPARE(notes(result), u"");
    }

    void contours_data() {
        QTest::addColumn<Contour>("contour");
        QTest::addColumn<QByteArray>("expected");
        const auto row = [](const char* name, const Contour& contour, const char* expected) {
            QTest::newRow(name) << contour << QByteArray(expected);
        };
        const auto one = [](const Segment& s) { return *Contour::fromSegments({s}, false); };
        row("open", *geom::ContourBuilder({0, 0}).lineTo({5, 0}).lineTo({5, 5}).open(),
            "M0,400 L5,400 L5,395");
        // 400 - 389.9 is 10.100000000000023.
        row("digits of rounding", *geom::ContourBuilder({0.1, 389.9}).lineTo({1e-7, 400}).open(),
            "M0.1,10.1 L0.0000001,0");
        row("negative", *geom::ContourBuilder({-1.5, 401}).lineTo({-1e-12, 0}).open(),
            "M-1.5,-1 L0,400");
        row("large", *geom::ContourBuilder({1e9, 0}).lineTo({123456789.125, 0}).open(),
            "M1000000000,400 L123456789.125,400");
        row("cubic", one(Segment::cubic({0, 400}, {1, 399}, {2, 398}, {3, 397})),
            "M0,0 C1,1 2,2 3,3");
        row("closed with a cubic",
            *geom::ContourBuilder({0, 400})
                 .lineTo({9, 400})
                 .cubicTo({9, 390}, {0, 390}, {0, 400})
                 .close(),
            "M0,0 L9,0 C9,10 0,10 0,0 Z");
        // Quarter turns, seen from below the page these go the other way round.
        const double quarter = std::tan(std::numbers::pi / 8);
        row("quarter", one(Segment::arc({10, 400}, {0, 410}, quarter)), "M10,0 A10,10 0 0 0 0,-10");
        row("quarter clockwise", one(Segment::arc({0, 410}, {10, 400}, -quarter)),
            "M0,-10 A10,10 0 0 1 10,0");
        row("half", one(Segment::arc({0, 400}, {0.2, 400}, 1)), "M0,0 A0.1,0.1 0 0 0 0.2,0");
        // Half the distance is 0.70710678118..., and the radius must not be above it.
        row("tilted half", one(Segment::arc({0, 400}, {1, 399}, 1)),
            "M0,0 A0.707106781,0.707106781 0 0 0 1,1");
        // 240 degrees in two parts of 120. The radius is 10, the middle opposite.
        row("two thirds", *geom::arcPath({0, 400}, 10, 0, 240),
            "M10,0 A10,10 0 0 0 -5,-8.660254038 A10,10 0 0 0 -5,8.660254038");
        // 1e-7 mm from a line.
        row("flat", one(Segment::arc({0, 400}, {20, 400}, 1e-8)), "M0,0 L20,0");
    }
    void contours() {
        QFETCH(const Contour, contour);
        QFETCH(const QByteArray, expected);
        QCOMPARE(dataOf(contour), expected);
    }

    // Wherever it begins, two thirds of a turn are two parts.
    void twoThirdsAnywhere() {
        for (int i = 0; i < 400; ++i) {
            const Contour arc = *geom::arcPath({0.1 * i, 400}, 6.35 + 0.1 * i, 0.9 * i, 240);
            QCOMPARE(dataOf(arc).count('A'), 2);
        }
    }

    void circles() {
        const Contour circle = *geom::ellipseOutline({50, 60}, 5, 5, {});
        const Contour hole = *geom::ellipseOutline({50, 60}, 2, 2, {});
        const QByteArray one = written({layer(u"l1"_s, u"A"_s, {object(u"v1"_s, {circle})})}).bytes;
        QVERIFY2(one.contains(" <circle id=\"v1\" cx=\"50\" cy=\"340\" r=\"5\"/>\n"), one);
        // One object has to stay one.
        const QByteArray ring =
            written({layer(u"l1"_s, u"A"_s, {object(u"v1"_s, {circle, hole})})}).bytes;
        QVERIFY2(!ring.contains("<circle") && ring.count("<path") == 1 && ring.count('Z') == 2,
                 ring);

        QVERIFY(wholeCircle(circle));
        QVERIFY(wholeCircle(circle.reversed()));
        QVERIFY(!wholeCircle(*geom::arcPath({0, 0}, 5, 0, 359)));
        // A lens, a slot, and half a disc.
        QVERIFY(!wholeCircle(
            *geom::ContourBuilder({0, 0}).arcTo({10, 0}, 0.5).arcTo({0, 0}, 0.5).close()));
        QVERIFY(!wholeCircle(*geom::ContourBuilder({0, 0})
                                  .arcTo({10, 0}, 1)
                                  .lineTo({10, 5})
                                  .arcTo({0, 5}, 1)
                                  .close()));
        QVERIFY(!wholeCircle(*geom::ContourBuilder({0, 0}).arcTo({10, 0}, 1).close()));
        // Three arcs of different lengths.
        const auto at = [](double degrees) {
            const double a = degrees * std::numbers::pi / 180;
            return Vec2{7 * std::cos(a) - 3, 7 * std::sin(a) + 1};
        };
        const auto bulge = [](double degrees) {
            return std::tan(degrees * std::numbers::pi / 720);
        };
        const auto found = wholeCircle(*geom::ContourBuilder(at(10))
                                            .arcTo(at(110), bulge(100))
                                            .arcTo(at(140), bulge(30))
                                            .arcTo(at(10), bulge(230))
                                            .close());
        QVERIFY(found);
        QVERIFY(geom::distance(found->centre, {-3, 1}) < 1e-12);
        QVERIFY(std::abs(found->radius - 7) < 1e-12);
        // A short arc does not say exactly where the centre is, a long one does.
        const auto uneven = wholeCircle(*geom::ContourBuilder(at(10))
                                             .arcTo(at(10.01), bulge(0.01))
                                             .arcTo(at(200), bulge(189.99))
                                             .arcTo(at(10), bulge(170))
                                             .close());
        QVERIFY(uneven);
        QVERIFY(geom::distance(uneven->centre, {-3, 1}) < 1e-12);
        // Twice around, and there and back.
        QVERIFY(!wholeCircle(*geom::ContourBuilder(at(0))
                                  .arcTo(at(180), 1)
                                  .arcTo(at(0), 1)
                                  .arcTo(at(180), 1)
                                  .arcTo(at(0), 1)
                                  .close()));
        QVERIFY(
            !wholeCircle(*geom::ContourBuilder(at(0)).arcTo(at(180), 1).arcTo(at(0), -1).close()));
    }

    void reported() {
        doc::TextShape text;
        text.text = u"abc"_s;
        doc::UnknownShape gear;
        gear.kind = u"gear"_s;
        const Contour outline =
            std::get<doc::Path>(square(u"v9"_s, 0, 0, 5)->content).contours.at(0);
        const Exported result =
            written({layer(u"l1"_s, u"a\tb\nc\rd \x01 "_s + QChar(0xd800) + u" \U0001F600"_s,
                           {object(u"v1"_s, {outline}, text), object(u"v2"_s, {outline}, gear),
                            group(u"v3"_s, {object(u"v4"_s, {outline}, text)}),
                            object(u"v5"_s, {outline}, doc::RectangleShape{0, 0, 5, 5, 0}),
                            object(u"v6"_s, {outline}, doc::CurveTextShape{outline})}),
                     layer(u"l2"_s, u"plain"_s)});
        QCOMPARE(notes(result), u"namesx1 outlines(curvetext)x1 outlines(gear)x1 outlines(text)x2");
        QVERIFY(result.bytes.contains("\"a&#9;b&#10;c&#13;d "));
        // The reader makes one space of any white space in a name.
        const Imported back = readSvg(result.bytes);
        QVERIFY(!back.error);
        QCOMPARE(back.layers.at(0).name, u"a b c d \uFFFD \uFFFD \U0001F600"_s);
        QCOMPARE(back.layers.at(1).name, u"plain"_s);
    }

    void readAgain() {
        std::mt19937_64 random(20261223);
        const auto between = [&](double low, double high) {
            return low + (high - low) * double(random() >> 11) * 0x1p-53;
        };
#ifdef __SANITIZE_ADDRESS__
        const int rounds = 100; // all of them take over two minutes there
#else
        const int rounds = 400;
#endif
        for (int round = 0; round < rounds; ++round) {
            const double size = std::pow(10.0, between(-1, 5));
            const auto point = [&] { return Vec2{between(-size, size), between(-size, size)}; };
            const auto bulge = [&] {
                const double kinds[] = {
                    between(-1, 1),      between(-8, 8), 1.0, -1.0, 1.0 + between(-1e-5, 1e-5),
                    between(-1e-6, 1e-6)};
                return kinds[random() % std::size(kinds)];
            };
            std::vector<doc::LayerPtr> layers;
            std::vector<Contour> contours;
            for (int l = 0; l < 3; ++l) {
                std::vector<doc::ObjectPtr> objects;
                for (int o = 0; o < 4; ++o) {
                    geom::ContourBuilder builder(point());
                    const int count = 2 + int(random() % 5);
                    for (int i = 0; i < count; ++i) {
                        const Vec2 end = point();
                        switch (random() % 3) {
                        case 0:
                            builder.lineTo(end);
                            break;
                        case 1:
                            builder.arcTo(end, bulge());
                            break;
                        default:
                            builder.cubicTo(point(), point(), end);
                        }
                    }
                    std::optional<Contour> contour =
                        random() % 2 ? builder.close() : builder.open();
                    QVERIFY(contour);
                    contours.push_back(*contour);
                    objects.push_back(object(u"v%1"_s.arg(contours.size()), {*contour}));
                }
                doc::Layer made = *layer(u"l%1"_s.arg(l + 1), u"Layer %1"_s.arg(l), objects);
                made.colour = {std::uint8_t(random()), std::uint8_t(random()),
                               std::uint8_t(random())};
                made.visible = random() % 2;
                made.locked = random() % 2;
                layers.push_back(std::make_shared<const doc::Layer>(made));
            }
            const Imported back = readSvg(written(layers).bytes);
            QVERIFY(!back.error);
            QVERIFY2(back.notes.empty(), qPrintable(test::notes(back)));
            QCOMPARE(back.layers.size(), layers.size());
            std::size_t next = 0;
            for (std::size_t l = 0; l < layers.size(); ++l) {
                const ImportedLayer& got = back.layers[l];
                QCOMPARE(got.name, layers[l]->name);
                QVERIFY(got.colour == layers[l]->colour);
                QCOMPARE(got.visible, layers[l]->visible);
                QCOMPARE(got.locked, layers[l]->locked);
                QCOMPARE(got.objects.size(), layers[l]->objects.size());
                for (const ImportedObject& one : got.objects) {
                    const Contour& before = contours[next++];
                    QCOMPARE(one.contours.size(), std::size_t(1));
                    const Contour& after = one.contours.front();
                    QCOMPARE(after.closed(), before.closed());
                    const double far = std::max(farthest(before, after), farthest(after, before));
                    QVERIFY2(far < 2 * geom::tol::kSamePoint,
                             qPrintable(u"%1 of %2: "_s.arg(far).arg(size) + outline(before)));
                }
            }
        }
    }
};

HOBEL_TEST_MAIN(TestSvgWrite)
#include "tst_svg_write.moc"
