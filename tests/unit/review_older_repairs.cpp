// SPDX-License-Identifier: EUPL-1.2
// Checks of three repairs: simplifying what goes to and fro, subtracting only the contours that
// reach an object, and trimming on a hidden layer.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/boolean.h"
#include "geom/fit.h"
#include "geom/shapes.h"
#include "support/test_main.h"
#include "support/work_timer.h"

#include <QJsonArray>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>
#include <set>

using namespace hobel;
using namespace hobel::doc;
using geom::BooleanOperation;
using geom::Contour;
using geom::FillRule;
using geom::Region;
using geom::Segment;
using geom::Vec2;
using hobel::test::layer;
using hobel::test::sheet;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        for (const auto add : {addStructureCommands, addDrawCommands, addTransformCommands,
                               addArrangeCommands, addShapeCommands})
            if (const auto added = add(made); !added)
                qFatal("The commands do not follow the registry rules: %s",
                       qPrintable(added.error().message));
        return made;
    }();
    return r;
}

// s1 with l1 Cut and l2 Mark, s2 with l3. Objects drawn count from v1.
Project blank() {
    Project p;
    p.name = str("Paths");
    p.defaultSize = {600.0, 400.0};
    p.next = {3, 4, 1};
    p.sheets = {sheet(str("s1"), str("Front"),
                      {layer(str("l1"), str("Cut")), layer(str("l2"), str("Mark"))}),
                sheet(str("s2"), str("Back"), {layer(str("l3"), str("Cut"))})};
    return p;
}

struct Drawing {
    Session session{registry(), blank()};
    QJsonObject value;

    // "accepted", or the code and the argument at fault.
    QString run(const char* name, const QJsonObject& args) {
        const auto reply = session.run(str(name), args, Author::Mcp);
        if (!reply) {
            value = {};
            return reply.error().code + u'@' + reply.error().argument;
        }
        value = reply.value().value;
        const QStringList unsound = problems(session.project());
        return unsound.isEmpty() ? str("accepted") : unsound.join(u'\n');
    }
};

#define ACCEPTED(call) QCOMPARE(call, str("accepted"))

ObjectPtr object(int id, std::vector<Contour> contours) {
    return std::make_shared<Object>(
        Object{QStringLiteral("v%1").arg(id), Path{std::move(contours), {}, {}, {}}, {}});
}

Drawing drawing(std::vector<ObjectPtr> cut, std::vector<ObjectPtr> mark = {}) {
    Project p = blank();
    p.next.object = int(cut.size() + mark.size()) + 1;
    p.sheets[0] = sheet(str("s1"), str("Front"),
                        {layer(str("l1"), str("Cut"), std::move(cut)),
                         layer(str("l2"), str("Mark"), std::move(mark))});
    return Drawing{Session{registry(), std::move(p)}, {}};
}

#ifdef __SANITIZE_ADDRESS__
const int kRuns = 6;
const int kSlower = 12;
#else
const int kRuns = 60;
const int kSlower = 1;
#endif

Contour through(const std::vector<Vec2>& points, bool closed) {
    std::vector<Segment> lines;
    for (std::size_t i = 0; i + 1 < points.size(); ++i)
        lines.push_back(Segment::line(points[i], points[i + 1]));
    if (closed && points.back() != points.front())
        lines.push_back(Segment::line(points.back(), points.front()));
    return *Contour::fromSegments(std::move(lines), closed);
}

// The corners in order; of a closed contour the first comes again at the end.
std::vector<Vec2> cornersOf(const Contour& contour) {
    std::vector<Vec2> all{contour.segments().front().start()};
    for (const Segment& s : contour.segments())
        all.push_back(s.end());
    return all;
}

double toLine(Vec2 p, Vec2 a, Vec2 b) {
    const Vec2 d = b - a;
    const double square = dot(d, d);
    const double t = square == 0.0 ? 0.0 : std::clamp(dot(p - a, d) / square, 0.0, 1.0);
    return geom::distance(p, a + d * t);
}

// Whether `after` goes through corners of `before` in their order, with each one left out within
// the tolerance of the line that takes its place. Then both are near each other all along. A
// corner can come several times, so all the places it could be are followed.
bool leavesOutOnlyNear(const std::vector<Vec2>& before, const std::vector<Vec2>& after,
                       double tolerance) {
    if (after.front() != before.front() || after.back() != before.back())
        return false;
    // A closed one with three corners may have the third only to have an inside.
    if (after.size() == 4 && after.front() == after.back())
        return std::ranges::all_of(before, [&](Vec2 p) {
            return std::min({toLine(p, after[0], after[1]), toLine(p, after[1], after[2]),
                             toLine(p, after[2], after[3])}) <= tolerance * (1.0 + 1e-9);
        });
    std::set<std::size_t> at{0};
    for (std::size_t k = 1; k < after.size(); ++k) {
        std::set<std::size_t> next;
        for (const std::size_t i : at)
            for (std::size_t j = i + 1; j < before.size(); ++j) {
                if (before[j] == after[k])
                    next.insert(j);
                if (toLine(before[j], before[i], after[k]) > tolerance * (1.0 + 1e-9))
                    break;
            }
        at = std::move(next);
    }
    return at.contains(before.size() - 1);
}

// The plain rule: always the farthest corner. How many corners it keeps.
std::vector<Vec2> byTheFarthest(const std::vector<Vec2>& points, double tolerance) {
    std::vector<char> keep(points.size(), 0);
    keep.front() = keep.back() = 1;
    std::vector<std::pair<std::size_t, std::size_t>> open{{0, points.size() - 1}};
    while (!open.empty()) {
        const auto [a, b] = open.back();
        open.pop_back();
        double most = geom::distance(points[a], points[b]) <= 1e-6 ? 1e-6 : tolerance;
        std::size_t at = a;
        for (std::size_t i = a + 1; i < b; ++i)
            if (const double d = toLine(points[i], points[a], points[b]); d > most) {
                most = d;
                at = i;
            }
        if (at == a)
            continue;
        keep[at] = 1;
        open.push_back({a, at});
        open.push_back({at, b});
    }
    std::vector<Vec2> kept;
    for (std::size_t i = 0; i < points.size(); ++i)
        if (keep[i])
            kept.push_back(points[i]);
    return kept;
}

using Points = std::vector<Vec2>;

// A line in `strokes` strokes with corners between their ends, all a little off.
Points strokes(int count, int between, double off, const std::function<double(int)>& length,
               std::mt19937& random) {
    std::uniform_real_distribution<double> little(-off, off);
    Points all;
    for (int i = 0; i < count; ++i)
        for (int k = 0; k <= between; ++k) {
            const double along = double(i % 2 ? between - k : k) / between;
            all.push_back({i * 0.4 + little(random), along * length(i) + little(random)});
        }
    return all;
}

Points spiral(int turns, int perTurn, double step) {
    Points all;
    for (int i = 0; i <= turns * perTurn; ++i) {
        const double angle = 2.0 * std::numbers::pi * i / perTurn;
        const double radius = 1.0 + step * i / perTurn;
        all.push_back({radius * std::cos(angle), radius * std::sin(angle)});
    }
    return all;
}

const char* const kToAndFro[] = {
    "hatch",       "triangle hatch", "random hatch", "growing twofold", "star from one point",
    "on one line", "spiral",         "waves"};

// About n corners of the shapes above.
Points toAndFro(int shape, int n, std::mt19937& random) {
    std::uniform_real_distribution<double> u(0.0, 1.0);
    const double off = 0.01;
    const int count = n / 5;
    Points p;
    switch (shape) {
    case 0:
        return strokes(count, 4, off, [](int) { return 50.0; }, random);
    case 1:
        return strokes(count, 4, off, [&](int i) { return 1.0 + 70.0 * i / count; }, random);
    case 2:
        return strokes(count, 4, off, [&](int) { return 50.0 * u(random); }, random);
    case 3:
        return strokes(
            count, 4, off, [&](int i) { return std::ldexp(0.01, 18 * i / count); }, random);
    case 4:
        for (int i = 0; i < n / 2; ++i) {
            const double radius = 10.0 + 30.0 * i / n;
            p.push_back({0.0, 0.0});
            p.push_back({radius * std::cos(12.0 * i / n), radius * std::sin(12.0 * i / n)});
        }
        return p;
    case 5:
        for (int i = 0; i < n; ++i)
            p.push_back({i % 2 ? 10.0 + 30.0 * i / n : 3.0 * i / n, 0.0});
        return p;
    case 6:
        return spiral(n / 30, 30, 0.7);
    default:
        for (int i = 0; i < n; ++i)
            p.push_back({i * 0.05, 5.0 * std::sin(i * 0.4)});
        return p;
    }
}

double areaOf(const std::vector<Contour>& contours) {
    double all = 0.0;
    for (const Contour& contour : contours)
        all += contour.signedArea();
    return all;
}

} // namespace

class ReviewOlderRepairs : public QObject {
    Q_OBJECT

private slots:
    void simplifyToAndFro_data() {
        QTest::addColumn<int>("shape");
        for (int i = 0; i < 8; ++i)
            QTest::newRow(kToAndFro[i]) << i;
    }
    void simplifyToAndFro() {
        QFETCH(int, shape);
        std::mt19937 random(unsigned(461 + shape));
        for (const double tolerance : {0.001, 0.02, 0.5})
            for (const bool closed : {false, true}) {
                const Points p = toAndFro(shape, 3500, random);
                const Contour contour = through(p, closed);
                const Contour simple = geom::simplify(contour, tolerance);
                const Points before = cornersOf(contour);
                const Points after = cornersOf(simple);
                const Points plain = byTheFarthest(before, tolerance);
                const QByteArray which = QByteArray::number(tolerance) +
                                         (closed ? " closed " : " open ") +
                                         QByteArray::number(int(before.size())) + " to " +
                                         QByteArray::number(int(after.size())) + ", plain " +
                                         QByteArray::number(int(plain.size()));
                if (qEnvironmentVariableIsSet("REVIEW_SAY"))
                    qInfo("%s %s", which.constData(), after == plain ? "same" : "other");
                QCOMPARE(simple.closed(), closed);
                QVERIFY2(!closed || simple.segments().size() >= 3, which);
                QVERIFY2(leavesOutOnlyNear(before, after, tolerance), which);
                // Not many more corners than need be: it is there to have few.
                QVERIFY2(double(after.size()) <= 1.25 * double(plain.size()) + 3.0, which);
            }
    }

    void simplifyLongToAndFro_data() { simplifyToAndFro_data(); }
    void simplifyLongToAndFro() {
        QFETCH(int, shape);
        std::mt19937 random(unsigned(471 + shape));
        const Contour contour = through(toAndFro(shape, 100000 / kSlower, random), false);
        for (const double tolerance : {0.001, 0.02, 0.5}) {
            const hobel::test::WorkTimer timer;
            const Contour simple = geom::simplify(contour, tolerance);
            const qint64 took = timer.elapsed();
            const QByteArray which =
                QByteArray::number(tolerance) + ": " + QByteArray::number(took) + " ms";
            if (qEnvironmentVariableIsSet("REVIEW_SAY"))
                qInfo("%s", which.constData());
            QVERIFY2(took < 3000, which);
            // The corners of a star or a line come again too often to be followed quickly.
            if (shape != 4 && shape != 5)
                QVERIFY2(leavesOutOnlyNear(cornersOf(contour), cornersOf(simple), tolerance),
                         which);
        }
    }

    // What does not go to and fro comes out as by the farthest corner each time.
    void simplifyOrdinary_data() {
        QTest::addColumn<int>("shape");
        const char* const names[] = {"circle",       "scan", "random walk",
                                     "short spiral", "gear", "loops of letters"};
        for (int i = 0; i < 6; ++i)
            QTest::newRow(names[i]) << i;
    }
    void simplifyOrdinary() {
        QFETCH(int, shape);
        std::mt19937 random(unsigned(462 + shape));
        std::normal_distribution<double> step(0.0, 1.0);
        const int n = 100000 / kSlower;
        Points p;
        Vec2 at{0.0, 0.0};
        for (int i = 0; i < n; ++i) {
            const double turn = 2.0 * std::numbers::pi * i / n;
            switch (shape) {
            case 0:
                p.push_back({200.0 * std::cos(turn), 200.0 * std::sin(turn)});
                break;
            case 1:
                at = {i * 0.01, 0.999 * at.y + 0.02 * step(random)};
                p.push_back(at);
                break;
            case 2:
                at = at + Vec2{0.05 * step(random), 0.05 * step(random)};
                p.push_back(at);
                break;
            case 3:
                p.push_back({(5.0 + 40.0 * i / n) * std::cos(20.0 * turn),
                             (5.0 + 40.0 * i / n) * std::sin(20.0 * turn)});
                break;
            case 4:
                p.push_back({(80.0 + 4.0 * std::sin(60.0 * turn)) * std::cos(turn),
                             (80.0 + 4.0 * std::sin(60.0 * turn)) * std::sin(turn)});
                break;
            default:
                p.push_back(
                    {600.0 * i / n + 8.0 * std::sin(40.0 * turn), 8.0 * std::cos(40.0 * turn)});
            }
        }
        for (const double tolerance : {0.001, 0.01, 0.1}) {
            const hobel::test::WorkTimer timer;
            const Points after = cornersOf(geom::simplify(through(p, false), tolerance));
            const qint64 took = timer.elapsed();
            const Points plain = byTheFarthest(p, tolerance);
            const QByteArray which = QByteArray::number(tolerance) + " to " +
                                     QByteArray::number(int(after.size())) + ", plain " +
                                     QByteArray::number(int(plain.size())) + ' ' +
                                     QByteArray::number(took) + " ms";
            if (qEnvironmentVariableIsSet("REVIEW_SAY"))
                qInfo("%s %s", which.constData(), after == plain ? "same" : "other");
            QVERIFY2(after == plain, which);
        }
    }

    // On a coarse grid, so that sides fall together and corners touch: each object has what is left
    // when all cutters are taken from it at once.
    void subtractAsWithAllCutters() {
        std::mt19937 random(463);
        const auto pick = [&](int from, int to) {
            return double(std::uniform_int_distribution<int>(from, to)(random));
        };
        // A box, a round, or up to four rings in each other as one path.
        const auto some = [&](double unit) {
            const Vec2 at{unit * pick(0, 20), unit * pick(0, 20)};
            const double size = unit * pick(1, 6);
            std::vector<Contour> all;
            const int kind = int(pick(0, 3));
            for (int ring = 0; ring <= (kind == 0 ? int(pick(1, 3)) : 0); ++ring) {
                const double in = size * ring / 8.0;
                const double side = size - 2.0 * in;
                all.push_back(kind == 1 ? *geom::ellipseOutline(at, side, side)
                                        : *geom::rectangleOutline(at + Vec2{in, in}, side, side,
                                                                  kind == 2 ? side / 4.0 : 0.0));
            }
            return all;
        };
        const auto merged = [](Region region) { return *geom::mergeOverlaps(std::move(region)); };
        int cut = 0;
        int gone = 0;
        int left = 0;
        for (int run = 0; run < kRuns; ++run) {
            std::vector<ObjectPtr> parts;
            std::vector<ObjectPtr> cutters;
            Region taken{{}, FillRule::NonZero};
            for (int i = 1; i <= 24; ++i) {
                auto contours = some(5.0);
                if (i > 12) {
                    std::ranges::copy(merged({contours, FillRule::EvenOdd}),
                                      std::back_inserter(taken.contours));
                    cutters.push_back(object(i, std::move(contours)));
                } else {
                    parts.push_back(object(i, std::move(contours)));
                }
            }
            taken.contours = merged(taken);
            Drawing d = drawing(parts, cutters);
            ACCEPTED(d.run("boolean.subtract", {{str("objects"), str("layer=Cut")},
                                                {str("cutters"), str("layer=Mark")}}));
            for (const ObjectPtr& part : parts) {
                const QByteArray which = QByteArray::number(run) + ' ' + part->id.toLatin1();
                const auto& before = std::get<Path>(part->content).contours;
                const Region area{merged({before, FillRule::EvenOdd}), FillRule::NonZero};
                const auto rest = *geom::combine(BooleanOperation::Difference, area, taken);
                const auto place = findObject(d.session.project(), part->id);
                QVERIFY2(bool(place) == !rest.empty(), which);
                if (!place) {
                    ++gone;
                    continue;
                }
                const auto& now = std::get<Path>(place->object->content).contours;
                if (std::abs(areaOf(rest) - areaOf(area.contours)) < 1e-6) {
                    QVERIFY2(place->object == part, which);
                    ++left;
                    continue;
                }
                ++cut;
                // The same under both rules, and the same as with all of them.
                for (const FillRule rule : {FillRule::EvenOdd, FillRule::NonZero}) {
                    const Region is{now, rule};
                    const Region should{rest, FillRule::NonZero};
                    QVERIFY2(std::abs(areaOf(merged(is)) - areaOf(rest)) < 1e-6, which);
                    QVERIFY2(areaOf(*geom::combine(BooleanOperation::Difference, is, should)) <
                                 1e-6,
                             which);
                    QVERIFY2(areaOf(*geom::combine(BooleanOperation::Difference, should, is)) <
                                 1e-6,
                             which);
                }
            }
        }
        QVERIFY2(cut > kRuns && gone > kRuns / 2 && left > kRuns / 2,
                 QByteArray::number(cut) + ' ' + QByteArray::number(gone) + ' ' +
                     QByteArray::number(left));
    }

    // By hand. A box of 10 at 100,100, cut with squares about its centre and beside it.
    void subtractByHand_data() {
        QTest::addColumn<QList<double>>("squares"); // half the side of each about the centre
        QTest::addColumn<bool>("together");         // as one path
        QTest::addColumn<QPointF>("off");
        QTest::addColumn<double>("area"); // that is left, -1 for the box as it was
        const auto row = [](const char* name, QList<double> squares, bool together, QPointF off,
                            double area) {
            QTest::newRow(name) << squares << together << off << area;
        };
        row("inside", {3}, true, {0, 0}, 64.0);
        row("the same box", {5}, true, {0, 0}, 0.0);
        row("around it", {20}, true, {0, 0}, 0.0);
        row("in the hole of a ring", {20, 8}, true, {0, 0}, -1.0);
        row("exactly in the hole", {20, 5}, true, {0, 0}, -1.0);
        row("ring and a filled hole", {20, 8}, false, {0, 0}, 0.0);
        row("a hole within", {20, 4}, true, {0, 0}, 64.0);
        row("rings in rings", {20, 15, 4, 2}, true, {0, 0}, 100.0 - 64.0 + 16.0);
        row("three deep around it", {20, 15, 12}, true, {0, 0}, 0.0);
        row("side to side", {5}, true, {10, 0}, -1.0);
        row("corner to corner", {5}, true, {10, 10}, -1.0);
        row("a hair away", {5}, true, {10.005, 0}, -1.0);
        row("beside a ring's side", {20, 15}, true, {12, 0}, 100.0 - 10.0 * 2.0);
    }
    void subtractByHand() {
        QFETCH(QList<double>, squares);
        QFETCH(bool, together);
        QFETCH(QPointF, off);
        QFETCH(double, area);
        std::vector<std::vector<Contour>> cutters(together ? 1 : std::size_t(squares.size()));
        for (qsizetype i = 0; i < squares.size(); ++i)
            cutters[together ? 0 : std::size_t(i)].push_back(*geom::rectangleOutline(
                Vec2{105.0 - squares[i] + off.x(), 105.0 - squares[i] + off.y()}, 2.0 * squares[i],
                2.0 * squares[i], 0.0));
        std::vector<ObjectPtr> mark;
        for (std::size_t i = 0; i < cutters.size(); ++i)
            mark.push_back(object(int(i) + 1, cutters[i]));
        Drawing d = drawing({}, mark);
        ACCEPTED(d.run("draw.rectangle", {{str("on"), str("l1")},
                                          {str("corner"), QJsonArray{100, 100}},
                                          {str("size"), QJsonArray{10, 10}}}));
        const QString id = d.value.value(str("id")).toString();
        const ObjectPtr before = findObject(d.session.project(), id)->object;
        ACCEPTED(
            d.run("boolean.subtract", {{str("objects"), id}, {str("cutters"), str("layer=Mark")}}));
        const auto after = findObject(d.session.project(), id);
        QCOMPARE(bool(after), area != 0.0);
        if (area < 0.0)
            QCOMPARE(after->object, before); // and still a rectangle
        else if (area > 0.0)
            QVERIFY(std::abs(areaOf(std::get<Path>(after->object->content).contours) - area) <
                    1e-9);
    }

    // Parts with a hole each, and one frame around all of them, which is as wide as the sheet, so
    // that the boxes sorted from left to right tell nothing apart.
    void subtractVeryMany_data() {
        QTest::addColumn<int>("columns");
        QTest::addColumn<bool>("framed");
        QTest::newRow("sheet") << 100 << false;
        QTest::newRow("sheet with a frame") << 100 << true;
        QTest::newRow("one row") << 10000 << false;
        QTest::newRow("ten columns") << 10 << false;
    }
    void subtractVeryMany() {
        QFETCH(int, columns);
        QFETCH(bool, framed);
        const int n = 10000 / kSlower;
        std::vector<ObjectPtr> parts;
        std::vector<ObjectPtr> holes;
        for (int i = 0; i < n; ++i) {
            const Vec2 at{double(i % columns) * 10.0, double(i / columns) * 10.0};
            parts.push_back(object(i + 1, {*geom::rectangleOutline(at, 8.0, 8.0, 0.0)}));
            holes.push_back(
                object(i + n + 1, {*geom::rectangleOutline(at + Vec2{2.0, 2.0}, 3.0, 3.0, 0.0)}));
        }
        if (framed)
            holes.push_back(
                object(2 * n + 1, {*geom::rectangleOutline({-20.0, -20.0}, 1040.0, 1040.0, 0.0),
                                   *geom::rectangleOutline({-10.0, -10.0}, 1020.0, 1020.0, 0.0)}));
        Drawing d = drawing(parts, holes);
        const hobel::test::WorkTimer timer;
        ACCEPTED(d.run("boolean.subtract",
                       {{str("objects"), str("layer=Cut")}, {str("cutters"), str("layer=Mark")}}));
        const qint64 took = timer.elapsed();
        if (qEnvironmentVariableIsSet("REVIEW_SAY"))
            qInfo("%s ms", QByteArray::number(took).constData());
        QCOMPARE(d.value.value(str("cut")).toInt(), n);
        QVERIFY2(took < 20000, QByteArray::number(took));
    }

    // On a hidden layer only the path itself counts besides what is visible: not the others of its
    // group, and nothing else that is hidden.
    void hiddenInAGroup() {
        const auto open = [](Vec2 a, Vec2 b) {
            return *Contour::fromSegments({Segment::line(a, b)}, false);
        };
        const auto shown = [](const Drawing& d) {
            QStringList ends;
            const auto place = findObject(d.session.project(), str("v1"));
            for (const Contour& c : std::get<Path>(place->object->content).contours)
                ends << QStringLiteral("%1-%2").arg(c.start().x).arg(c.end().x);
            return ends.join(u' ');
        };
        for (const bool nested : {false, true}) {
            Drawing d = drawing({object(1, {open({0, 0}, {30, 0}), open({10, -5}, {10, 5}),
                                            open({60, -5}, {60, 5})}),
                                 object(2, {open({20, -5}, {20, 5}), open({40, -5}, {40, 5})}),
                                 object(3, {open({15, -5}, {15, 5}), open({45, -5}, {45, 5})})},
                                {object(4, {open({5, -5}, {5, 5}), open({80, -5}, {80, 5})})});
            ACCEPTED(d.run("arrange.group", {{str("objects"), str("v1 v2")}}));
            if (nested)
                ACCEPTED(
                    d.run("arrange.group",
                          {{str("objects"), d.value.value(str("id")).toString() + str(" v3")}}));
            const auto at = [](double x) {
                return QJsonObject{{str("object"), str("v1")}, {str("at"), QJsonArray{x, 0}}};
            };
            ACCEPTED(d.run("path.trim", at(28)));
            QCOMPARE(shown(d), str("0-20 10-10 60-60"));
            ACCEPTED(d.run("project.undo", {}));
            ACCEPTED(d.run("path.extend", at(30)));
            QCOMPARE(shown(d), str("0-40 10-10 60-60"));
            ACCEPTED(d.run("project.undo", {}));
            ACCEPTED(d.run("layer.show", {{str("id"), str("l1")}, {str("visible"), false}}));
            ACCEPTED(d.run("path.trim", at(28)));
            QCOMPARE(shown(d), str("0-10 10-10 60-60"));
            ACCEPTED(d.run("project.undo", {}));
            ACCEPTED(d.run("path.extend", at(30)));
            QCOMPARE(shown(d), str("0-60 10-10 60-60"));
            ACCEPTED(d.run("project.undo", {}));
            // Named, the hidden ones count, and only these.
            QJsonObject named = at(28);
            named.insert(str("cutters"), str("v3"));
            if (nested) { // v3 is in a group now, which cannot be named by its members
                QCOMPARE(d.run("path.trim", named), str("not_top_level@cutters"));
                continue;
            }
            ACCEPTED(d.run("path.trim", named));
            QCOMPARE(shown(d), str("0-15 10-10 60-60"));
        }
    }
};

HOBEL_TEST_MAIN(ReviewOlderRepairs)
#include "review_older_repairs.moc"
