// SPDX-License-Identifier: EUPL-1.2
// Review of M5-18, written from the task before the code was read closely.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/leftover.h"
#include "support/test_parts.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QTest>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <random>

using namespace hobel;
using namespace hobel::geom;
using hobel::test::layer;
using hobel::test::sheet;

namespace {

// With the address sanitizer the slowest of these takes 3.9 s alone, and other tests run beside it.
#ifdef __SANITIZE_ADDRESS__
constexpr qint64 kSlower = 6;
// All rounds of all kinds of things around take minutes. The first of them, all kinds together, go
// through the same code.
constexpr int kRoundsAround = 50;
#else
constexpr qint64 kSlower = 1;
constexpr int kRoundsAround = 200;
#endif

QString str(const char* text) {
    return QString::fromLatin1(text);
}

Contour polyline(const std::vector<Vec2>& points, bool closed) {
    ContourBuilder build(points.front());
    for (std::size_t i = 1; i < points.size(); ++i)
        build.lineTo(points[i]);
    return closed ? *build.close() : *build.open();
}

// ---- The other way to find it: points along everything drawn, and every rectangle whose free
// sides are next to one of them.

struct Sampled {
    std::vector<Vec2> points;
    std::vector<std::vector<Vec2>> closed;
};

Sampled sample(const std::vector<Contour>& drawn, int steps) {
    Sampled all;
    for (const Contour& contour : drawn) {
        std::vector<Vec2> ring;
        for (const Segment& s : contour.segments())
            for (int i = 0; i <= steps; ++i)
                ring.push_back(s.pointAt(double(i) / steps));
        all.points.insert(all.points.end(), ring.begin(), ring.end());
        if (contour.closed())
            all.closed.push_back(std::move(ring));
    }
    return all;
}

bool isInside(const std::vector<Vec2>& ring, Vec2 p) {
    bool in = false;
    for (std::size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++)
        if ((ring[i].y > p.y) != (ring[j].y > p.y) &&
            p.x < (ring[j].x - ring[i].x) * (p.y - ring[i].y) / (ring[j].y - ring[i].y) + ring[i].x)
            in = !in;
    return in;
}

// Neither nearer than `distance` to a point, along X and Y, nor inside of an outline.
bool isFree(const Sampled& drawn, const Bounds& box, double distance, double slack = 1e-7) {
    const double d = distance - slack;
    for (const Vec2 p : drawn.points)
        if (p.x > box.min.x - d && p.x < box.max.x + d && p.y > box.min.y - d &&
            p.y < box.max.y + d)
            return false;
    const Vec2 middle = (box.min + box.max) * 0.5;
    return std::ranges::none_of(drawn.closed,
                                [&](const auto& ring) { return isInside(ring, middle); });
}

struct Largest {
    double straight = 0.0;
    double any = 0.0;
};

Largest largest(const Sampled& drawn, const Bounds& sheet, double d) {
    std::vector<double> widths{sheet.width()};
    std::vector<double> x0s;
    for (const Vec2 p : drawn.points) {
        widths.push_back(p.x - d - sheet.min.x);
        widths.push_back(sheet.max.x - p.x - d);
    }
    Largest best;
    for (const double w : widths) {
        if (w <= 0.0 || w > sheet.width())
            continue;
        for (const bool isLeft : {true, false}) {
            const double x0 = isLeft ? sheet.min.x : sheet.max.x - w;
            // How far down from the top and up from the bottom it can go.
            double up = sheet.height();
            double down = sheet.height();
            for (const Vec2 p : drawn.points) {
                if (p.x <= x0 - d + 1e-9 || p.x >= x0 + w + d - 1e-9)
                    continue;
                if (p.y > sheet.min.y - d)
                    up = std::min(up, p.y - d - sheet.min.y);
                if (p.y < sheet.max.y + d)
                    down = std::min(down, sheet.max.y - p.y - d);
            }
            for (const bool isLow : {true, false}) {
                const double h = isLow ? up : down;
                if (h <= 0.0 || w * h <= best.straight)
                    continue;
                const double y0 = isLow ? sheet.min.y : sheet.max.y - h;
                if (!isFree(drawn, {{x0, y0}, {x0 + w, y0 + h}}, d))
                    continue;
                best.any = std::max(best.any, w * h);
                if (w == sheet.width() || h == sheet.height())
                    best.straight = std::max(best.straight, w * h);
            }
        }
    }
    return best;
}

double area(const std::optional<Leftover>& one) {
    return one ? one->kept.width() * one->kept.height() : 0.0;
}

QString told(const std::optional<Leftover>& one) {
    return one ? QStringLiteral("%1x%2 at %3,%4")
                     .arg(one->kept.width())
                     .arg(one->kept.height())
                     .arg(one->kept.min.x)
                     .arg(one->kept.min.y)
               : str("none");
}

// ---- With a project

const doc::Registry& registry() {
    static const doc::Registry r = [] {
        doc::Registry made;
        for (const auto add :
             {doc::addStructureCommands, doc::addDrawCommands, doc::addTransformCommands,
              doc::addArrangeCommands, doc::addShapeCommands})
            if (!add(made))
                qFatal("commands");
        return made;
    }();
    return r;
}

struct Shop {
    doc::Session session{registry(), [] {
                             doc::Project p;
                             p.name = str("Leftover");
                             p.defaultSize = {1000.0, 500.0};
                             p.next = {2, 2, 1};
                             auto one = std::make_shared<doc::Sheet>(
                                 *sheet(str("s1"), str("Front"), {layer(str("l1"), str("Parts"))}));
                             one->size = p.defaultSize;
                             p.sheets = {one};
                             return p;
                         }()};
    QJsonObject value;

    QString run(const char* name, const QJsonObject& args) {
        const auto reply = session.run(str(name), args, doc::Author::Mcp);
        if (!reply) {
            value = {};
            return reply.error().code + u'@' + reply.error().argument;
        }
        value = reply.value().value;
        return doc::problems(session.project()).join(u'\n');
    }
    QString cut(double distance, bool mayTurn = false) {
        return run("path.cut-leftover", {{str("sheet"), str("s1")},
                                         {str("distance"), distance},
                                         {str("allow_corner"), mayTurn}});
    }
    QString box(const char* on, double x, double y, double w, double h) {
        return run("draw.rectangle", {{str("on"), str(on)},
                                      {str("corner"), QJsonArray{x, y}},
                                      {str("size"), QJsonArray{w, h}}});
    }
    QString where() const {
        const QJsonArray at = value.value(str("at")).toArray();
        const QJsonArray kept = value.value(str("kept")).toArray();
        return QStringLiteral("%1,%2 %3x%4")
            .arg(at[0].toDouble())
            .arg(at[1].toDouble())
            .arg(kept[0].toDouble())
            .arg(kept[1].toDouble());
    }
};

} // namespace

class ReviewLeftover : public QObject {
    Q_OBJECT

private slots:
    // Slanted, round, curved and open things anywhere on the sheet: as large as the other way
    // finds, up to the step, and never nearer than asked for.
    void isAsLargeAsPossible() {
        std::mt19937 random(20261225);
        const auto upTo = [&](double most) { return most * double(random() % 100001) / 1e5; };
        int turned = 0;
        for (int round = 0; round < 400; ++round) {
            const Vec2 low{upTo(200) - 100, upTo(200) - 100};
            const Bounds plate{low, {low.x + 100 + upTo(300), low.y + 100 + upTo(300)}};
            const double d = round % 4 == 0 ? 0.0 : upTo(25);
            std::vector<Contour> drawn;
            for (int i = 1 + int(random() % 4); i > 0; --i) {
                const double r = 2 + upTo(45);
                const Vec2 c{plate.min.x + r + upTo(plate.width() - 2 * r),
                             plate.min.y + r + upTo(plate.height() - 2 * r)};
                const auto near = [&] {
                    const double a = upTo(6.28);
                    return Vec2{c.x + r * std::cos(a), c.y + r * std::sin(a)};
                };
                switch (random() % 4) {
                case 0:
                    drawn.push_back(polyline({near(), near(), near()}, true));
                    break;
                case 1:
                    drawn.push_back(polyline({near(), near()}, false));
                    break;
                case 2: {
                    const Vec2 right{c.x + r, c.y};
                    drawn.push_back(*ContourBuilder(right)
                                         .arcTo({c.x - r, c.y}, 1.0)
                                         .arcTo(right, 1.0)
                                         .close());
                    break;
                }
                default:
                    drawn.push_back(*ContourBuilder(near()).cubicTo(near(), near(), near()).open());
                }
            }
            const Leftovers found = leftovers(drawn, plate, d);
            const Largest wanted = largest(sample(drawn, 120), plate, d);
            const double slack = 0.1 * (plate.width() + plate.height()) + 0.01;
            // Between two samples a curve goes a little further than they do.
            const double coarse = 0.6 * (plate.width() + plate.height());
            const auto why = qPrintable(QStringLiteral("%1: %2 %3, wanted %4 %5")
                                            .arg(round)
                                            .arg(area(found.straight))
                                            .arg(area(found.cornered))
                                            .arg(wanted.straight)
                                            .arg(wanted.any));
            QVERIFY(!found.isAllFree);
            QVERIFY2(std::abs(area(found.straight) - wanted.straight) < 60, why);
            const double most = std::max(area(found.straight), area(found.cornered));
            QVERIFY2(most > wanted.any - slack - 60 && most < wanted.any + coarse, why);
            const Sampled fine = sample(drawn, 1500);
            for (const auto& one : {found.straight, found.cornered})
                if (one)
                    QVERIFY2(isFree(fine, one->kept, d), why);
            turned += found.cornered.has_value();
        }
        QVERIFY(turned > 100);
    }

    // As isAsLargeAsPossible, with things that hang over the edges, lie beside the sheet, touch
    // it or the distance around it, or surround it, and with any distance up to more than the
    // sheet.
    void isAsLargeWithAnythingAround_data() {
        QTest::addColumn<QString>("kinds");
        QTest::newRow("lines") << str("lp");
        QTest::newRow("boxes that touch") << str("b");
        QTest::newRow("rings around") << str("rRb");
        QTest::newRow("circles") << str("c");
        QTest::newRow("cubics") << str("k");
        QTest::newRow("all") << str("lpbrRck");
    }
    void isAsLargeWithAnythingAround() {
        QFETCH(QString, kinds);
        std::mt19937 random(20261226);
        const auto upTo = [&](double most) { return most * double(random() % 100001) / 1e5; };
        int wrong = 0;
        int free = 0;
        int turned = 0;
        QString first;
        for (int round = 0; round < kRoundsAround; ++round) {
            const Vec2 low{upTo(200) - 100, upTo(200) - 100};
            const Bounds plate{low, {low.x + 50 + upTo(100), low.y + 50 + upTo(100)}};
            const double d = std::array{
                0.0, upTo(10), upTo(40), 0.0, upTo(10), upTo(300)}[std::size_t(round % 6)];
            const Bounds reach{{low.x - d, low.y - d}, {plate.max.x + d, plate.max.y + d}};
            const auto anywhere = [&](double beside) {
                return Vec2{plate.min.x - beside + upTo(plate.width() + 2 * beside),
                            plate.min.y - beside + upTo(plate.height() + 2 * beside)};
            };
            std::vector<Contour> drawn;
            for (int i = 1 + int(random() % 3); i > 0; --i) {
                const Vec2 c = anywhere(60);
                const double r = 5 + upTo(90);
                const auto near = [&] {
                    return Vec2{c.x + upTo(2 * r) - r, c.y + upTo(2 * r) - r};
                };
                switch (kinds[int(random() % unsigned(kinds.size()))].toLatin1()) {
                case 'l':
                    drawn.push_back(polyline({near(), near()}, false));
                    break;
                case 'p':
                    drawn.push_back(polyline({near(), near(), near(), near()}, true));
                    break;
                case 'b': {
                    // Sides on those of the sheet and of the area around it.
                    const std::array xs{reach.min.x - 30, reach.min.x, plate.min.x,     c.x,
                                        plate.max.x,      reach.max.x, reach.max.x + 30};
                    const std::array ys{reach.min.y - 30, reach.min.y, plate.min.y,     c.y,
                                        plate.max.y,      reach.max.y, reach.max.y + 30};
                    const double x0 = xs[random() % 7];
                    const double x1 = xs[random() % 7];
                    const double y0 = ys[random() % 7];
                    const double y1 = ys[random() % 7];
                    if (x0 != x1 && y0 != y1)
                        drawn.push_back(polyline({{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}, true));
                    break;
                }
                case 'r': {
                    // Around all of it, or nearly.
                    const double out = upTo(60) - 5;
                    drawn.push_back(polyline({{reach.min.x - out, reach.min.y - out},
                                              {reach.max.x + out, reach.min.y - out},
                                              {reach.max.x + out, reach.max.y + out},
                                              {reach.min.x - out, reach.max.y + out}},
                                             true));
                    break;
                }
                case 'R':
                    // The same round, so that it cuts corners off or not.
                    [[fallthrough]];
                case 'c': {
                    const double by = kinds.contains(u'R') ? upTo(400) : r;
                    drawn.push_back(*ContourBuilder({c.x + by, c.y})
                                         .arcTo({c.x - by, c.y}, 1.0)
                                         .arcTo({c.x + by, c.y}, 1.0)
                                         .close());
                    break;
                }
                default:
                    drawn.push_back(*ContourBuilder(near()).cubicTo(near(), near(), near()).open());
                }
            }
            if (drawn.empty())
                continue;
            // Every half a millimetre, and only what counts.
            const double each = 0.5;
            Sampled seen;
            for (const Contour& contour : drawn) {
                std::vector<Vec2> ring;
                for (const Segment& s : contour.segments()) {
                    const int steps = 1 + int(3 * s.length() / each); // a circle may be a point
                    for (int i = 0; i <= steps; ++i)
                        ring.push_back(s.pointAt(double(i) / steps));
                }
                Vec2 last{1e9, 1e9};
                for (const Vec2 p : ring)
                    if (p.x > reach.min.x + 1e-7 && p.x < reach.max.x - 1e-7 &&
                        p.y > reach.min.y + 1e-7 && p.y < reach.max.y - 1e-7 &&
                        std::max(std::abs(p.x - last.x), std::abs(p.y - last.y)) > each / 2) {
                        seen.points.push_back(p);
                        last = p;
                    }
                if (contour.closed())
                    seen.closed.push_back(std::move(ring));
            }
            const Leftovers found = leftovers(drawn, plate, d);
            const Largest wanted = largest(seen, plate, d);
            const double slack = (each + 0.1) * (plate.width() + plate.height()) + 0.1;
            QStringList bad;
            if (found.isAllFree) {
                ++free;
                if (!seen.points.empty() || std::ranges::any_of(seen.closed, [&](const auto& ring) {
                        return isInside(ring, (plate.min + plate.max) * 0.5);
                    }))
                    bad << str("not free");
                if (found.straight || found.cornered)
                    bad << str("a line though free");
            } else {
                if (area(found.straight) < wanted.straight - slack)
                    bad << str("straight too small");
                if (std::max(area(found.straight), area(found.cornered)) < wanted.any - slack)
                    bad << str("too small");
                if (found.cornered && area(found.cornered) <= area(found.straight))
                    bad << str("a corner for nothing");
            }
            for (const auto& one : {found.straight, found.cornered})
                if (one) {
                    if (!isFree(seen, one->kept, d, 1e-5))
                        bad << str("too near");
                    const Bounds& k = one->kept;
                    if (k.min.x < plate.min.x || k.min.y < plate.min.y || k.max.x > plate.max.x ||
                        k.max.y > plate.max.y)
                        bad << str("off the sheet");
                    for (const Vec2 p : one->line)
                        if ((p.x != k.min.x && p.x != k.max.x) ||
                            (p.y != k.min.y && p.y != k.max.y))
                            bad << str("a line beside it");
                }
            turned += found.cornered.has_value();
            if (bad.isEmpty())
                continue;
            ++wrong;
            if (first.isEmpty()) {
                first = QStringLiteral("round %1, sheet %2,%3 %4x%5, distance %6: %7. %8, %9.")
                            .arg(round)
                            .arg(plate.min.x)
                            .arg(plate.min.y)
                            .arg(plate.width())
                            .arg(plate.height())
                            .arg(d)
                            .arg(bad.join(str(", ")), told(found.straight), told(found.cornered));
                first += QStringLiteral(" Possible: %1, %2. Outlines from")
                             .arg(wanted.straight)
                             .arg(wanted.any);
                for (const Contour& contour : drawn)
                    first += QStringLiteral(" %1,%2 to %3,%4;")
                                 .arg(contour.bounds().min.x)
                                 .arg(contour.bounds().min.y)
                                 .arg(contour.bounds().max.x)
                                 .arg(contour.bounds().max.y);
            }
        }
        qInfo() << free << "free," << turned << "with a corner," << wrong << "wrong";
        QVERIFY2(wrong == 0, qPrintable(first));
    }

    // Circles beside the sheet. Their boxes reach further than they do.
    void looksAtCirclesAndNotTheirBoxes_data() {
        QTest::addColumn<Vec2>("centre");
        QTest::addColumn<double>("radius");
        QTest::addColumn<double>("least");
        // Off the corner, 29 mm from the sheet along both axes, and so not in the way.
        QTest::newRow("off the corner") << Vec2{-100, -100} << 100.0 << 880.0 * 880.0;
        // Beside the left edge. Within 20 mm of the sheet it goes from y = 448.7 up.
        QTest::newRow("beside an edge") << Vec2{-100, 500} << 95.0 << 880.0 * 428.5;
    }
    void looksAtCirclesAndNotTheirBoxes() {
        QFETCH(Vec2, centre);
        QFETCH(double, radius);
        QFETCH(double, least);
        const Bounds plate{{0, 0}, {1000, 1000}};
        const auto circle = [](Vec2 c, double r) {
            return *ContourBuilder({c.x + r, c.y})
                        .arcTo({c.x - r, c.y}, 1.0)
                        .arcTo({c.x + r, c.y}, 1.0)
                        .close();
        };
        const auto box = [](double x, double y, double w, double h) {
            return polyline({{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}}, true);
        };
        std::vector parts{box(900, 0, 100, 1000), box(0, 900, 1000, 100)};
        QCOMPARE(told(leftovers(parts, plate, 20).cornered), str("880x880 at 0,0"));
        parts.push_back(circle(centre, radius));
        const auto found = leftovers(parts, plate, 20);
        QVERIFY2(area(found.cornered) >= least, qPrintable(told(found.cornered)));
    }

    // An outline that runs exactly at the distance is not too near.
    void passesAtTheDistance() {
        const Bounds plate{{0, 0}, {1000, 500}};
        for (const double d : {0.0, 20.0})
            for (const auto& [a, b] : {std::pair{Vec2{-d, 0}, Vec2{-d, 500}},
                                       std::pair{Vec2{1000 + d, 900}, Vec2{1000 + d, -900}},
                                       std::pair{Vec2{-90, -d}, Vec2{1500, -d}},
                                       std::pair{Vec2{10, 500 + d}, Vec2{90, 500 + d}}})
                QVERIFY(leftovers({polyline({a, b}, false)}, plate, d).isAllFree);
    }

    // The width is given by a box and the height by a slanted line there, so the height shows the
    // step: 0.1 mm, and a hundred-thousandth of the longer side of a large sheet.
    void keepsToTheStep_data() {
        QTest::addColumn<double>("side");
        QTest::addColumn<double>("step");
        QTest::newRow("1 m") << 1e3 << 0.1;
        QTest::newRow("100 m") << 1e5 << 1.0;
    }
    void keepsToTheStep() {
        QFETCH(double, side);
        QFETCH(double, step);
        for (int i = 0; i < 40; ++i) {
            const double w = side * (0.3 + 0.0037 * i);
            const auto found =
                leftovers({polyline({{0, side}, {side, 0}}, false),
                           polyline({{w, 0}, {side, 0}, {side, side}, {w, side}}, true)},
                          {{0, 0}, {side, side}}, 0);
            QVERIFY(found.cornered);
            const Bounds& kept = found.cornered->kept;
            const double best = side - w;
            QVERIFY(kept.width() * kept.height() <= w * best + 1e-6 * side);
            // One of the two sides can give way.
            QVERIFY2(kept.width() * kept.height() >= w * best - 1.001 * step * std::max(w, best),
                     qPrintable(QStringLiteral("%1: %2").arg(w).arg(told(found.cornered))));
        }
    }

    // Slanted things that hang over the edge of the sheet. What of them is beside the sheet and
    // further away than the distance is not in the way of anything.
    void hangsOverTheEdge_data() {
        QTest::addColumn<std::vector<Contour>>("drawn");
        const auto box = [](double x, double y, double w, double h) {
            return polyline({{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}}, true);
        };
        // On the sheet it goes from 0, 500 to 250, 750, and beside it down to -500, 0.
        const auto bar = polyline({{-500, 0}, {250, 750}, {200, 800}, {-550, 50}}, true);
        QTest::newRow("a bar") << std::vector{bar};
        QTest::newRow("a bar and a box at the right") << std::vector{bar, box(900, 900, 100, 100)};
        QTest::newRow("a bar and a full right side") << std::vector{bar, box(800, 0, 200, 1000)};
        // On the sheet it goes from 0, 500 to 100, 1000 only.
        QTest::newRow("an open line") << std::vector{polyline({{0, 500}, {900, 5000}}, false)};
    }
    void hangsOverTheEdge() {
        QFETCH(std::vector<Contour>, drawn);
        const Bounds plate{{0, 0}, {1000, 1000}};
        const Leftovers found = leftovers(drawn, plate, 10);
        const Largest wanted = largest(sample(drawn, 1000), plate, 10);
        const auto why = qPrintable(QStringLiteral("%1, %2. Possible: %3, with a corner %4")
                                        .arg(told(found.straight), told(found.cornered))
                                        .arg(wanted.straight)
                                        .arg(wanted.any));
        QVERIFY2(std::max(area(found.straight), area(found.cornered)) > wanted.any - 3000, why);
        QVERIFY2(area(found.straight) > wanted.straight - 3000, why);
    }

    // "Of two that are equally large, the one further right and then further up."
    void takesTheRightOneOfTwo() {
        const auto box = [](double x, double y, double w, double h) {
            return polyline({{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}}, true);
        };
        const Leftovers found =
            leftovers({box(0, 0, 300, 300), box(700, 700, 300, 300)}, {{0, 0}, {1000, 1000}}, 0);
        QCOMPARE(told(found.straight), str("none"));
        QCOMPARE(told(found.cornered), str("700x700 at 300,0"));
    }

    void takesAnyCoordinates() {
        const auto far = polyline({{-1e9, -1e9}, {1e9, 1e9 - 3}}, false);
        const auto arc =
            *ContourBuilder({-1e9, 5e2}).arcTo({1e9, 5e2}, 1e-7).arcTo({-1e9, 5e2}, 0.5).close();
        for (const auto& drawn : {std::vector{far}, std::vector{arc}, std::vector{far, arc}})
            for (const double d : {0.0, 1e-9, 20.0, 1e4, 1e9, 1e300, 1.7e308}) {
                const Leftovers found = leftovers(drawn, {{0, 0}, {1e3, 1e3}}, d);
                for (const auto& one : {found.straight, found.cornered})
                    if (one)
                        QVERIFY(one->kept.min.x >= 0 && one->kept.max.x <= 1e3 &&
                                one->kept.min.y >= 0 && one->kept.max.y <= 1e3);
            }
        const auto speck = polyline({{0.4, 0.4}, {0.4 + 1e-7, 0.4}}, false);
        QCOMPARE(told(leftovers({speck}, {{0, 0}, {1, 1}}, 0).straight), str("0.6x1 at 0.4,0"));
    }

    // One slanted line across larger and larger sheets. A sheet may have 1e6 mm. That size is
    // in since the step grows with the sheet: before, it took more than 45 s and 1 GB.
    void largeSheetsAreQuick_data() {
        QTest::addColumn<double>("side");
        for (const double side : {1e4, 1e5, 1e6})
            QTest::addRow("%.0f mm", side) << side;
    }
    void largeSheetsAreQuick() {
        QFETCH(double, side);
        QElapsedTimer timer;
        timer.start();
        leftovers({polyline({{0, 0}, {side, side - 1}}, false)}, {{0, 0}, {side, side}}, 20);
        qInfo() << timer.elapsed() << "ms";
        QVERIFY(timer.elapsed() < 2000 * kSlower);
    }
    // Round things that lie one in the other or cross each other, on small and on large sheets.
    void manyCirclesAreQuick_data() {
        QTest::addColumn<double>("side");
        QTest::addColumn<bool>("isShared");
        for (const double side : {2.5e3, 1e6})
            for (const bool isShared : {false, true})
                QTest::addRow("%.0f mm, %s", side, isShared ? "through one point" : "one middle")
                    << side << isShared;
    }
    void manyCirclesAreQuick() {
        QFETCH(double, side);
        QFETCH(bool, isShared);
        // Through one point each costs about 10 ms: every next one is nearer to a corner.
        const int count = isShared ? 10 : 2000;
        std::vector<Contour> drawn;
        for (int i = 1; i <= count; ++i) {
            const double r = side * 0.7 * i / count;
            const Vec2 c{side / 2 + (isShared ? r : 0.0), side / 2};
            drawn.push_back(*ContourBuilder({c.x + r, c.y})
                                 .arcTo({c.x - r, c.y}, 1.0)
                                 .arcTo({c.x + r, c.y}, 1.0)
                                 .close());
        }
        QElapsedTimer timer;
        timer.start();
        leftovers(drawn, {{0, 0}, {side, side}}, 20);
        qInfo() << timer.elapsed() << "ms";
        QVERIFY(timer.elapsed() < 2000 * kSlower);
    }
    // Curves that touch the edge of the area that counts, from outside or a little over it.
    void touchesTheEdge_data() {
        QTest::addColumn<int>("kind");
        QTest::addColumn<double>("distance");
        const std::array names{"circle", "flat arc", "cubic"};
        for (int kind = 0; kind < 3; ++kind)
            for (const double d : {0.0, 1e-7, 1e-6, 20.0, 3000.0})
                QTest::addRow("%s, %g mm", names[std::size_t(kind)], d) << kind << d;
    }
    void touchesTheEdge() {
        QFETCH(int, kind);
        QFETCH(double, distance);
        const Bounds plate{{0, 0}, {1000, 1000}};
        for (int side = 0; side < 4; ++side)
            for (const double over : {-1e-3, -1e-6, -1e-9, 0.0, 1e-9, 1e-3, 0.2, 5.0}) {
                // Drawn for the left edge, its furthest point at y = 400, then turned.
                const double x = over - distance;
                const auto at = [&](double px, double py) {
                    const Vec2 p{px - 500, py - 500};
                    const std::array turned{p, Vec2{-p.y, p.x}, Vec2{-p.x, -p.y}, Vec2{p.y, -p.x}};
                    return turned[std::size_t(side)] + Vec2{500, 500};
                };
                const auto drawn = [&] {
                    if (kind == 0)
                        return *ContourBuilder(at(x - 100, 300))
                                    .arcTo(at(x - 100, 500), 1.0)
                                    .arcTo(at(x - 100, 300), 1.0)
                                    .close();
                    if (kind == 1)
                        return *ContourBuilder(at(x - 0.5, 300))
                                    .arcTo(at(x - 0.5, 500), 0.005)
                                    .open();
                    return *ContourBuilder(at(x - 30, 200))
                                .cubicTo(at(x + 10, 300), at(x + 10, 500), at(x - 30, 600))
                                .open();
                }();
                const Leftovers found = leftovers({drawn}, plate, distance);
                const auto why = QStringLiteral("side %1, over by %2: %3, %4")
                                     .arg(side)
                                     .arg(over)
                                     .arg(told(found.straight), told(found.cornered));
                QVERIFY2(found.isAllFree == (over < 1e-6), qPrintable(why));
                if (!found.isAllFree)
                    QVERIFY2(std::abs(area(found.straight) - 1000 * (1000 - over)) < 1e-2 ||
                                 distance > 1000,
                             qPrintable(why));
            }
    }

    // A circle that passes diagonally by the corner of the area, by much less than its box.
    void touchesTheCorner() {
        for (const double over : {-1e-3, -1e-4, -1e-5, 1e-5, 1e-4, 1e-3}) {
            const double c = -20 + (over - 100) / std::numbers::sqrt2;
            // Not cut in halves just where it is nearest.
            const Vec2 way{100 * std::cos(0.3), 100 * std::sin(0.3)};
            const auto drawn = *ContourBuilder(Vec2{c, c} + way)
                                    .arcTo(Vec2{c, c} - way, 1.0)
                                    .arcTo(Vec2{c, c} + way, 1.0)
                                    .close();
            const auto found = leftovers({drawn}, {{0, 0}, {1000, 1000}}, 20);
            QVERIFY2(found.isAllFree == (over < 0), qPrintable(QString::number(over)));
        }
    }

    // Thousands that run along the edge of what counts, over and under it.
    void alongTheEdgeIsQuick_data() {
        QTest::addColumn<int>("kind");
        QTest::addColumn<double>("side");
        for (const double side : {2.5e3, 1e6})
            for (int kind = 0; kind < 3; ++kind)
                QTest::addRow("%.0f mm, kind %d", side, kind) << kind << side;
    }
    void alongTheEdgeIsQuick() {
        QFETCH(int, kind);
        QFETCH(double, side);
        std::vector<Contour> drawn;
        const int count = 2000;
        for (int i = 0; i < count; ++i) {
            const double over = 1e-3 * (i % 40 - 20) + 1e-5;
            const double x = -20 + over;
            const double r = side * (0.1 + 0.3 * i / count);
            const double y = side * 0.5 + i * 0.01;
            if (kind == 0)
                drawn.push_back(*ContourBuilder({x - r, y - r})
                                     .arcTo({x - r, y + r}, 1.0)
                                     .arcTo({x - r, y - r}, 1.0)
                                     .close());
            else if (kind == 1)
                drawn.push_back(
                    *ContourBuilder({x - 1e-2, y - r}).arcTo({x - 1e-2, y + r}, 1e-2 / r).open());
            else
                drawn.push_back(
                    *ContourBuilder({x - 1e-2, y - r})
                         .cubicTo({x + 5e-2, y - r / 3}, {x - 5e-2, y + r / 3}, {x + 1e-2, y + r})
                         .open());
        }
        QElapsedTimer timer;
        timer.start();
        leftovers(drawn, {{0, 0}, {side, side}}, 20);
        qInfo() << timer.elapsed() << "ms";
        QVERIFY(timer.elapsed() < 2000 * kSlower);
    }

    // Circles through one point that begin anywhere, so that the point nearest to a corner is not
    // one of the few by which they are put in order.
    void anyOrderIsQuick_data() {
        QTest::addColumn<double>("side");
        QTest::addColumn<double>("turn");
        for (const double side : {2.5e3, 1e6})
            for (const double turn : {0.0, 11.25, 22.5, 30.0})
                QTest::addRow("%.0f mm, %g degrees", side, turn) << side << turn;
    }
    void anyOrderIsQuick() {
        QFETCH(double, side);
        QFETCH(double, turn);
        const Vec2 way{std::cos(turn * std::numbers::pi / 180),
                       std::sin(turn * std::numbers::pi / 180)};
        std::vector<Contour> drawn;
        for (int i = 1; i <= 2000; ++i) {
            const double r = side * 0.7 * i / 2000;
            const Vec2 c{side / 2 + r, side / 2};
            drawn.push_back(*ContourBuilder(c + way * r)
                                 .arcTo(c - way * r, 1.0)
                                 .arcTo(c + way * r, 1.0)
                                 .close());
        }
        QElapsedTimer timer;
        timer.start();
        leftovers(drawn, {{0, 0}, {side, side}}, 20);
        qInfo() << timer.elapsed() << "ms";
        QVERIFY(timer.elapsed() < 5000 * kSlower);
    }

    // So far out that neighbouring numbers are further apart than what counts as thin.
    void endsFarOut_data() {
        QTest::addColumn<double>("distance");
        QTest::addColumn<bool>("isCubic");
        for (const double d : {1e8, 1e9, 1e10, 1e12, 1e15})
            for (const bool isCubic : {false, true})
                QTest::addRow("%g, %s", d, isCubic ? "cubic" : "arc") << d << isCubic;
    }
    void endsFarOut() {
        QFETCH(double, distance);
        QFETCH(bool, isCubic);
        const double d = distance;
        for (const double y : {500.0, d * 0.3}) {
            ContourBuilder build({-d * 1.1, y});
            const auto drawn =
                isCubic
                    ? *build.cubicTo({-d * 1.01, y + 300}, {-d * 0.99, y + 0.7 * d}, {-d * 0.9, y})
                           .open()
                    : *build.arcTo({-d * 0.9, y + 0.1 * d}, 0.7).open();
            leftovers({drawn}, {{0, 0}, {1000, 1000}}, d);
        }
    }

    // Lines through one point, each nearer to a corner on one side and further on the other.
    void aFanIsQuick() {
        std::vector<Contour> drawn;
        for (int i = 1; i < 2000; ++i)
            drawn.push_back(
                polyline({{0, 2500.0 * i / 2000}, {2500, 2500 - 2500.0 * i / 2000}}, false));
        QElapsedTimer timer;
        timer.start();
        leftovers(drawn, {{0, 0}, {2500, 2500}}, 0);
        qInfo() << timer.elapsed() << "ms";
        QVERIFY(timer.elapsed() < 2000 * kSlower);
    }
    // A distance that no sheet has room for.
    void largeDistancesAreQuick() {
        QElapsedTimer timer;
        timer.start();
        leftovers({polyline({{-1e5, 1e5}, {1e5, -1e5}}, false)}, {{0, 0}, {1000, 1000}}, 1e5);
        qInfo() << timer.elapsed() << "ms";
        QVERIFY(timer.elapsed() < 2000 * kSlower);
    }

    // Hatching across a whole sheet, a line for each millimetre.
    void hatchingIsQuick() {
        for (const double slope : {1.0, -1.0})
            for (const bool isTurned : {false, true}) {
                std::vector<Contour> drawn;
                for (int i = 0; i < 3500; ++i) {
                    const double at = isTurned ? 3500 - i : i;
                    // From one edge to another, as clipped to the sheet.
                    const double x0 = std::max(0.0, at - 1250);
                    const double x1 = std::min(2500.0, at);
                    const auto y = [&](double x) { return slope < 0 ? at - x : 1250 - (at - x); };
                    if (x1 - x0 > 1)
                        drawn.push_back(polyline({{x0, y(x0)}, {x1, y(x1)}}, false));
                }
                QElapsedTimer timer;
                timer.start();
                leftovers(drawn, {{0, 0}, {2500, 1250}}, 20);
                qInfo() << "slope" << slope << isTurned << timer.elapsed() << "ms";
                QVERIFY(timer.elapsed() < 5000 * kSlower);
            }
    }

    // ---- The command

    // Run again, it says the same and changes nothing, whatever is on which layer.
    void isSettledAfterOnce() {
        Shop shop;
        QCOMPARE(shop.box("l1", 0, 0, 100, 100), QString());
        QCOMPARE(shop.cut(10), QString());
        QCOMPARE(shop.where(), str("110,0 890x500"));
        // Something of somebody else on the layer of the line, which is then hidden.
        QCOMPARE(shop.box("l2", 300, 0, 100, 400), QString());
        QCOMPARE(shop.run("layer.show", {{str("id"), str("l2")}, {str("visible"), false}}),
                 QString());
        QCOMPARE(shop.cut(10), QString());
        const QString first = shop.where();
        const auto revision = shop.session.revision();
        QCOMPARE(shop.cut(10), QString());
        QCOMPARE(shop.where(), first);
        QCOMPARE(shop.session.revision(), revision);
    }

    void isSettledWithAnyDistance() {
        std::mt19937 random(7);
        for (int round = 0; round < 60; ++round) {
            Shop shop;
            for (int i = 0; i < 3; ++i)
                QCOMPARE(shop.box("l1", double(random() % 9000) / 13, double(random() % 4000) / 13,
                                  10 + double(random() % 1000) / 7,
                                  10 + double(random() % 900) / 7),
                         QString());
            const double d = double(random() % 300) / 11;
            for (const bool mayTurn : {true, false}) {
                QCOMPARE(shop.cut(d, mayTurn), QString());
                const auto revision = shop.session.revision();
                const QString first = shop.value.contains(str("at")) ? shop.where() : QString();
                QCOMPARE(shop.cut(d, mayTurn), QString());
                QCOMPARE(shop.session.revision(), revision);
                QCOMPARE(shop.value.contains(str("at")) ? shop.where() : QString(), first);
            }
        }
    }

    // Hidden or not, what else is on the layer of the line counts, also while there is no line.
    void isSettledWithoutALine() {
        Shop shop;
        QCOMPARE(shop.box("l1", 0, 0, 100, 100), QString());
        QCOMPARE(shop.cut(10), QString());
        QCOMPARE(shop.box("l2", 200, 50, 750, 400), QString());
        QCOMPARE(shop.run("layer.show", {{str("id"), str("l2")}, {str("visible"), false}}),
                 QString());
        for (const double d : {60.0, 10.0, 60.0}) {
            QCOMPARE(shop.cut(d), QString());
            const QJsonObject said = shop.value;
            const auto before = shop.session.project().sheets;
            QCOMPARE(shop.cut(d), QString());
            QCOMPARE(shop.session.project().sheets, before);
            QCOMPARE(shop.value.value(str("kept")), said.value(str("kept")));
        }
    }

    // A part that stands exactly at the distance beside the sheet, up to rounding, is not in the
    // way, and no line runs along the edge for it.
    void drawsNoLineOnTheEdge() {
        const auto box = [](double x, double y, double w, double h) {
            return polyline({{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}}, true);
        };
        int onEdge = 0;
        QString first;
        for (int i = 1; i < 200; ++i) {
            const double w = 0.1 * i;
            const double x = -20.1 - w;
            const auto found = leftovers({box(x, 10, w, 100)}, {{0, 0}, {1000, 500}}, 20.1);
            if (found.isAllFree)
                continue;
            ++onEdge;
            if (first.isEmpty() && found.straight)
                first = QStringLiteral("a box %1 wide: ").arg(w) + told(found.straight) +
                        QStringLiteral(", at x = %1").arg(found.straight->line[0].x, 0, 'g', 17);
        }
        QVERIFY2(onEdge == 0, qPrintable(QStringLiteral("%1 of 199, %2").arg(onEdge).arg(first)));
    }

    // The line on its layer is known by its shape. What only resembles it is somebody else's.
    void leavesWhatResemblesItsLine() {
        const auto points = [](std::initializer_list<QJsonArray> all) {
            QJsonArray made;
            for (const QJsonArray& one : all)
                made.append(one);
            return made;
        };
        Shop shop;
        QCOMPARE(shop.box("l1", 0, 0, 100, 100), QString());
        QCOMPARE(shop.cut(10), QString());
        const auto draw = [&](const QJsonArray& all) {
            return shop.run("draw.polyline", {{str("on"), str("l2")}, {str("points"), all}});
        };
        // Slanted, folded onto one line, and with one slanted half.
        QCOMPARE(draw(points({{200, 0}, {210, 500}})), QString());
        QCOMPARE(draw(points({{300, 0}, {300, 50}, {300, 490}})), QString());
        QCOMPARE(draw(points({{400, 0}, {400, 50}, {420, 500}})), QString());
        QCOMPARE(shop.cut(10), QString());
        QCOMPARE(shop.where(), str("430,0 570x500"));
        QCOMPARE(shop.session.project().sheets[0]->layers[1]->objects.size(), std::size_t(4));
    }

    // What is on the hidden layer is told only if it stays there unseen.
    void tellsWhatStaysUnseen() {
        Shop shop;
        const auto show = [&](bool isShown) {
            return shop.run("layer.show", {{str("id"), str("l2")}, {str("visible"), isShown}});
        };
        QCOMPARE(shop.box("l1", 0, 0, 100, 100), QString());
        QCOMPARE(shop.cut(10), QString());
        QCOMPARE(shop.box("l2", 0, 0, 1000, 500), QString());
        QCOMPARE(shop.box("l2", 300, 0, 100, 100), QString());
        // Shown, it can be seen, also when the line goes.
        QCOMPARE(shop.cut(10), QString());
        QVERIFY(shop.value.contains(str("removed")));
        QVERIFY(!shop.value.contains(str("unseen")));
        QCOMPARE(show(false), QString());
        QCOMPARE(shop.cut(10), QString());
        QCOMPARE(shop.value.value(str("unseen")).toInteger(), 2);
        QCOMPARE(shop.value.value(str("hidden")).toInteger(), 0);
        QVERIFY(!shop.session.project().sheets[0]->layers[1]->visible);
        // The line of an earlier call is not one of the others.
        Shop again;
        QCOMPARE(again.box("l1", 0, 0, 100, 100), QString());
        QCOMPARE(again.cut(10), QString());
        QCOMPARE(again.box("l2", 0, 0, 1000, 500), QString());
        QCOMPARE(again.run("layer.show", {{str("id"), str("l2")}, {str("visible"), false}}),
                 QString());
        QCOMPARE(again.cut(10), QString());
        QVERIFY(again.value.contains(str("removed")));
        QCOMPARE(again.value.value(str("unseen")).toInteger(), 1);
    }

    // A line that gets its corner has one piece more, and a full project no room for it.
    void keepsToTheMostSegments() {
        Shop shop;
        doc::Project full = shop.session.project();
        ContourBuilder build({0, 0});
        // Two boxes with four pieces each and the straight line come on top.
        for (std::int64_t i = 0; i < doc::kMostSegments - 9; ++i)
            build.lineTo({double(i % 2 + 1), double(i % 3)});
        doc::Path path;
        path.contours.push_back(*build.open());
        auto hidden = std::make_shared<doc::Layer>(*layer(
            str("l2"), str("Hidden"),
            {std::make_shared<const doc::Object>(doc::Object{str("v1"), std::move(path), {}})}));
        hidden->visible = false;
        auto one = std::make_shared<doc::Sheet>(*full.sheets[0]);
        one->layers.push_back(hidden);
        full.sheets = {one};
        full.next = {2, 3, 2};
        doc::Session session(registry(), full);
        const auto run = [&](const char* name, const QJsonObject& args) {
            const auto reply = session.run(str(name), args, doc::Author::Mcp);
            return reply ? QString() : reply.error().code;
        };
        const auto box = [&](double width, double height) {
            return run("draw.rectangle", {{str("on"), str("l1")},
                                          {str("corner"), QJsonArray{0, 0}},
                                          {str("size"), QJsonArray{width, height}}});
        };
        const auto pieces = [&] {
            std::size_t all = 0;
            for (const auto& each : session.project().sheets[0]->layers)
                for (const auto& object : each->objects)
                    for (const Contour& contour : std::get<doc::Path>(object->content).contours)
                        all += contour.segments().size();
            return std::int64_t(all);
        };
        QCOMPARE(box(100, 500), QString());
        QCOMPARE(box(800, 50), QString());
        const auto cut = [&](bool mayTurn) {
            return run(
                "path.cut-leftover",
                {{str("sheet"), str("s1")}, {str("distance"), 10}, {str("allow_corner"), mayTurn}});
        };
        QCOMPARE(cut(false), QString());
        QCOMPARE(pieces(), doc::kMostSegments);
        cut(true); // refused or not, but never too many
        QVERIFY2(pieces() <= doc::kMostSegments, qPrintable(QString::number(pieces())));
    }

    // One step back and forth, also when a line changes and when it goes.
    void eachIsOneStep() {
        Shop shop;
        QCOMPARE(shop.box("l1", 0, 0, 100, 100), QString());
        std::vector<doc::Project> states{shop.session.project()};
        QCOMPARE(shop.cut(10), QString());
        states.push_back(shop.session.project());
        QCOMPARE(shop.cut(30), QString());
        states.push_back(shop.session.project());
        QCOMPARE(shop.cut(2000), QString());
        QCOMPARE(shop.value.value(str("removed")).toString(), str("v2"));
        states.push_back(shop.session.project());
        for (std::size_t i = 3; i-- > 0;) {
            QCOMPARE(shop.run("project.undo", {}), QString());
            QCOMPARE(shop.session.project().sheets, states[i].sheets);
        }
        for (std::size_t i = 1; i < 4; ++i) {
            QCOMPARE(shop.run("project.redo", {}), QString());
            QCOMPARE(shop.session.project().sheets, states[i].sheets);
        }
    }
};

HOBEL_PARTS_TEST_MAIN(ReviewLeftover)
#include "review_leftover.moc"
