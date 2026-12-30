// SPDX-License-Identifier: EUPL-1.2
// Review of M5-17. What follows was expected from the task alone, before chop.cpp was read:
//
//  1. No point of any line is nearer than the clearance to an outermost closed outline, or in one.
//     0.001 mm less beside curves is the only thing allowed.
//  2. A line that is not interrupted is one piece from edge to edge. One that is told as
//     interrupted has a gap, and one with a gap is told as interrupted.
//  3. If a search on a fine grid finds a way of modest length in the line's share, with some room
//     to spare, the line is not interrupted.
//  4. Between two parts the line is as far from the one as from the other.
//  5. Lines of one direction do not cross or touch each other, and stay in order.
//  6. What lies in an outline changes nothing. Open contours change nothing, but are counted.
//  7. No line leaves the sheet. Parts that hang over the edge or cover everything do no harm.
//  8. The command is one undo step, replaces only its own lines, and a second run changes nothing.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/chop.h"
#include "geom/tolerance.h"
#include "geom/transform.h"
#include "support/peak_memory.h"
#include "support/test_parts.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <queue>
#include <random>

using namespace hobel;
using namespace hobel::geom;
using hobel::test::layer;
using hobel::test::sheet;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

using Ring = std::vector<Vec2>;

Contour polyline(const Ring& points, bool closed) {
    ContourBuilder build(points.front());
    for (std::size_t i = 1; i < points.size(); ++i)
        build.lineTo(points[i]);
    return closed ? *build.close() : *build.open();
}

Contour rect(double x, double y, double w, double h) {
    return polyline({{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}}, true);
}

Contour circle(Vec2 c, double r) {
    ContourBuilder build({c.x - r, c.y});
    build.arcTo({c.x + r, c.y}, 1.0);
    build.arcTo({c.x - r, c.y}, 1.0);
    return *build.close();
}

Contour turned(Vec2 c, double w, double h, double angle) {
    Ring ring;
    for (const Vec2 p : {Vec2{-w, -h}, Vec2{w, -h}, Vec2{w, h}, Vec2{-w, h}})
        ring.push_back({c.x + p.x / 2 * std::cos(angle) - p.y / 2 * std::sin(angle),
                        c.y + p.x / 2 * std::sin(angle) + p.y / 2 * std::cos(angle)});
    return polyline(ring, true);
}

// ---- The oracle: outlines as points, distances by trying everything.

struct Outline {
    Ring ring;
    Bounds box;
    bool isCurved = false;
};

std::vector<Outline> outlines(const std::vector<Contour>& drawn, int steps = 400) {
    std::vector<Outline> all;
    for (const Contour& contour : drawn) {
        if (!contour.closed())
            continue;
        Outline outline;
        for (const Segment& s : contour.segments()) {
            const Vec2 middle = s.pointAt(0.5);
            const bool isStraight =
                std::abs((middle - s.start()).x * (s.end() - s.start()).y -
                         (middle - s.start()).y * (s.end() - s.start()).x) < 1e-9 &&
                std::abs((s.pointAt(0.2) - s.start()).x * (s.end() - s.start()).y -
                         (s.pointAt(0.2) - s.start()).y * (s.end() - s.start()).x) < 1e-9;
            const int n = isStraight ? 1 : steps;
            outline.isCurved |= !isStraight;
            for (int i = 0; i < n; ++i)
                outline.ring.push_back(s.pointAt(double(i) / n));
        }
        for (const Vec2 p : outline.ring)
            outline.box.include(p);
        all.push_back(std::move(outline));
    }
    return all;
}

double pointToSegment(Vec2 p, Vec2 a, Vec2 b) {
    const Vec2 d = b - a;
    const double n = d.x * d.x + d.y * d.y;
    const double t =
        n > 0 ? std::clamp(((p.x - a.x) * d.x + (p.y - a.y) * d.y) / n, 0.0, 1.0) : 0.0;
    return std::hypot(p.x - a.x - t * d.x, p.y - a.y - t * d.y);
}

double turn(Vec2 a, Vec2 b, Vec2 c) {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

double segmentToSegment(Vec2 a, Vec2 b, Vec2 c, Vec2 d) {
    if (turn(a, b, c) * turn(a, b, d) < 0 && turn(c, d, a) * turn(c, d, b) < 0)
        return 0.0;
    return std::min({pointToSegment(a, c, d), pointToSegment(b, c, d), pointToSegment(c, a, b),
                     pointToSegment(d, a, b)});
}

bool isInside(const Ring& ring, Vec2 p) {
    bool in = false;
    for (std::size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++)
        if ((ring[i].y > p.y) != (ring[j].y > p.y) &&
            p.x < (ring[j].x - ring[i].x) * (p.y - ring[i].y) / (ring[j].y - ring[i].y) + ring[i].x)
            in = !in;
    return in;
}

// Negative inside.
double distanceTo(const std::vector<Outline>& parts, Vec2 p, double enough = 1e300) {
    double least = enough;
    for (const Outline& part : parts) {
        const double away = std::hypot(std::max({part.box.min.x - p.x, 0.0, p.x - part.box.max.x}),
                                       std::max({part.box.min.y - p.y, 0.0, p.y - part.box.max.y}));
        if (away >= least)
            continue;
        if (isInside(part.ring, p))
            return -1.0;
        for (std::size_t i = 0, j = part.ring.size() - 1; i < part.ring.size(); j = i++)
            least = std::min(least, pointToSegment(p, part.ring[j], part.ring[i]));
    }
    return least;
}

double distanceTo(const std::vector<Outline>& parts, Vec2 a, Vec2 b) {
    double least = 1e300;
    for (const Outline& part : parts) {
        for (std::size_t i = 0, j = part.ring.size() - 1; i < part.ring.size(); j = i++)
            least = std::min(least, segmentToSegment(a, b, part.ring[j], part.ring[i]));
        // How deep it is inside, so that ending on the outline with no clearance is no fault.
        for (const Vec2 p : {a, midpoint(a, b), b})
            if (isInside(part.ring, p)) {
                double depth = 1e300;
                for (std::size_t i = 0, j = part.ring.size() - 1; i < part.ring.size(); j = i++)
                    depth = std::min(depth, pointToSegment(p, part.ring[j], part.ring[i]));
                least = std::min(least, -depth);
            }
    }
    return least;
}

// The length of the shortest way through the share of a line with `room` to spare, on a grid of
// `cell`. Nothing if there is none.
std::optional<double> wayThrough(const std::vector<Outline>& parts, const Bounds& area,
                                 bool isUpright, int count, int index, double clearance,
                                 double cell, double room) {
    const double across = isUpright ? area.width() : area.height();
    const double along = isUpright ? area.height() : area.width();
    const double step = across / (count + 1);
    const double from = index == 0 ? 0.0 : step * (index + 0.5);
    const double to = index == count - 1 ? across : step * (index + 1.5);
    const int n = int((to - from) / cell) + 1;
    const int m = int(std::ceil(along / cell)) + 1;
    const auto at = [&](int i, int j) {
        const double a = from + (to - from) * i / std::max(1, n - 1);
        const double b = along * j / (m - 1);
        return isUpright ? Vec2{area.min.x + a, area.min.y + b}
                         : Vec2{area.min.x + b, area.min.y + a};
    };
    const auto node = [&](int i, int j) {
        return std::size_t(j) * std::size_t(n) + std::size_t(i);
    };
    std::vector<char> isFree(node(0, m));
    for (int j = 0; j < m; ++j)
        for (int i = 0; i < n; ++i)
            isFree[std::size_t(j) * std::size_t(n) + std::size_t(i)] =
                distanceTo(parts, at(i, j), clearance + room + 1.0) >= clearance + room;
    std::vector<double> best(isFree.size(), 1e300);
    using Entry = std::pair<double, std::size_t>;
    std::priority_queue<Entry, std::vector<Entry>, std::greater<>> open;
    for (int i = 0; i < n; ++i)
        if (isFree[node(i, 0)])
            open.push({best[node(i, 0)] = 0.0, node(i, 0)});
    while (!open.empty()) {
        const auto [d, k] = open.top();
        open.pop();
        if (d > best[k])
            continue;
        const int i = int(k % std::size_t(n));
        const int j = int(k / std::size_t(n));
        if (j == m - 1)
            return d;
        for (int dj = -1; dj <= 1; ++dj)
            for (int di = -1; di <= 1; ++di) {
                const int x = i + di;
                const int y = j + dj;
                if (x < 0 || y < 0 || x >= n || y >= m || !isFree[node(x, y)])
                    continue;
                const double next = d + length(at(x, y) - at(i, j));
                if (next < best[node(x, y)]) {
                    best[node(x, y)] = next;
                    open.push({next, node(x, y)});
                }
            }
    }
    return std::nullopt;
}

// Not more than the distance of anything in the box to the line from `a` to `b`.
double boxDistance(const Bounds& box, Vec2 a, Vec2 b) {
    const double x =
        std::max({box.min.x - std::max(a.x, b.x), std::min(a.x, b.x) - box.max.x, 0.0});
    const double y =
        std::max({box.min.y - std::max(a.y, b.y), std::min(a.y, b.y) - box.max.y, 0.0});
    return std::hypot(x, y);
}

// The least distance from the lines to the outlines themselves, not to places on them. The
// nearest of many places on a segment is looked for more and more closely.
double exactDistance(const std::vector<ChopLine>& lines, const std::vector<Contour>& parts) {
    constexpr int kSteps = 256;
    double least = 1e300;
    const auto measure = [&](const Segment& s, Vec2 a, Vec2 b) {
        const auto at = [&](double t) { return pointToSegment(s.pointAt(t), a, b); };
        std::vector<double> all;
        for (int i = 0; i <= kSteps; ++i)
            all.push_back(at(double(i) / kSteps));
        const auto nearest = std::ranges::min_element(all) - all.begin();
        double low = double(std::max<std::ptrdiff_t>(nearest - 1, 0)) / kSteps;
        double high = double(std::min<std::ptrdiff_t>(nearest + 1, kSteps)) / kSteps;
        for (int i = 0; i < 60; ++i) {
            const double third = (high - low) / 3.0;
            if (at(low + third) < at(high - third))
                high -= third;
            else
                low += third;
        }
        least = std::min({least, all[std::size_t(nearest)], at(0.5 * (low + high))});
    };
    for (const ChopLine& line : lines)
        for (const auto& piece : line.pieces)
            for (std::size_t i = 1; i < piece.size(); ++i)
                for (const Contour& part : parts)
                    for (const Segment& s : part.segments())
                        if (boxDistance(s.bounds(), piece[i - 1], piece[i]) < least)
                            measure(s, piece[i - 1], piece[i]);
    return least;
}

struct Verdict {
    QString wrong;    // the first thing that is
    QString crossing; // the first place where two of one direction do
    int interrupted = 0;
    int avoidable = 0; // interrupted although there is a way of modest length
};

QString place(const char* what, std::size_t line, Vec2 p, double value) {
    return QStringLiteral("%1: line %2 at %3,%4: %5")
        .arg(str(what))
        .arg(line)
        .arg(p.x, 0, 'f', 4)
        .arg(p.y, 0, 'f', 4)
        .arg(value, 0, 'g', 12);
}

Verdict judge(const std::vector<ChopLine>& lines, const std::vector<Contour>& drawn,
              const Bounds& area, const Chops& chops, double cell = 0.0) {
    Verdict verdict;
    const std::vector<Outline> parts = outlines(drawn);
    const bool isCurved = std::ranges::any_of(parts, &Outline::isCurved);
    // The outlines are drawn with short lines here, which is not enough to judge curves by.
    const double least = chops.clearance - (isCurved ? 1.1e-3 : 2 * tol::kSamePoint);
    const auto fail = [&](const QString& what) {
        if (verdict.wrong.isEmpty())
            verdict.wrong = what;
    };
    if (int(lines.size()) != chops.upright + chops.level)
        fail(QStringLiteral("%1 lines").arg(lines.size()));
    int upright = 0;
    int level = 0;
    for (std::size_t l = 0; l < lines.size(); ++l) {
        const ChopLine& line = lines[l];
        const int index = line.isUpright ? upright++ : level++;
        verdict.interrupted += line.isInterrupted;
        for (const auto& piece : line.pieces) {
            if (piece.size() < 2)
                fail(place("too few points", l, {}, double(piece.size())));
            for (const Vec2 p : piece)
                if (!(p.x >= area.min.x - 1e-9 && p.x <= area.max.x + 1e-9 &&
                      p.y >= area.min.y - 1e-9 && p.y <= area.max.y + 1e-9))
                    fail(place("outside", l, p, 0.0));
            for (std::size_t i = 1; i < piece.size(); ++i)
                if (const double d = distanceTo(parts, piece[i - 1], piece[i]); d < least)
                    fail(place("too near", l, midpoint(piece[i - 1], piece[i]), d));
        }
        const double low = line.isUpright ? area.min.y : area.min.x;
        const double high = line.isUpright ? area.max.y : area.max.x;
        const auto along = [&](Vec2 p) { return line.isUpright ? p.y : p.x; };
        const bool isWhole = line.pieces.size() == 1 &&
                             std::abs(along(line.pieces[0].front()) - low) < 1e-6 &&
                             std::abs(along(line.pieces[0].back()) - high) < 1e-6;
        if (isWhole == line.isInterrupted)
            fail(place("told wrongly", l, {}, double(line.pieces.size())));
        if (line.isInterrupted && cell > 0) {
            const auto way = wayThrough(parts, area, line.isUpright,
                                        line.isUpright ? chops.upright : chops.level, index,
                                        chops.clearance, cell, cell);
            if (way && *way < 1.5 * (high - low))
                ++verdict.avoidable;
        }
    }
    if (isCurved)
        if (const double d = exactDistance(lines, drawn); d < chops.clearance - 2 * tol::kSamePoint)
            fail(place("too near to a curve", 0, {}, d));
    for (std::size_t a = 0; a < lines.size(); ++a)
        for (std::size_t b = a + 1; b < lines.size(); ++b)
            if (lines[a].isUpright == lines[b].isUpright)
                for (const auto& p : lines[a].pieces)
                    for (const auto& q : lines[b].pieces)
                        for (std::size_t i = 1; i < p.size(); ++i)
                            for (std::size_t j = 1; j < q.size(); ++j)
                                if (segmentToSegment(p[i - 1], p[i], q[j - 1], q[j]) <= 0.0 &&
                                    verdict.crossing.isEmpty())
                                    verdict.crossing = place("crosses", a, p[i], double(b));
    return verdict;
}

using Random = std::mt19937;

double pick(Random& random, double from, double to) {
    // Not std::uniform_real_distribution, which differs between libraries.
    return from + (to - from) * double(random()) / double(Random::max());
}

// Parts of many kinds, in a loose grid like the result of nesting.
std::vector<Contour> layout(Random& random, const Bounds& area) {
    std::vector<Contour> drawn;
    const int kind = int(random() % 6);
    const double cell = pick(random, 60, 300);
    const double fill = pick(random, 0.5, 1.15);
    for (double y = area.min.y - 20; y < area.max.y; y += cell)
        for (double x = area.min.x - 20; x < area.max.x; x += cell) {
            if (random() % 8 == 0)
                continue;
            const Vec2 c{x + cell / 2 + pick(random, -10, 10),
                         y + cell / 2 + pick(random, -10, 10)};
            const double s = cell * fill * pick(random, 0.7, 1.0);
            switch (kind == 5 ? int(random() % 5) : kind) {
            case 0:
                drawn.push_back(rect(c.x - s / 2, c.y - s / 2, s, s * pick(random, 0.4, 1.0)));
                drawn.push_back(circle(c, s * 0.1)); // a hole
                break;
            case 1:
                drawn.push_back(turned(c, s, s * pick(random, 0.1, 0.8), pick(random, 0, 3.1)));
                break;
            case 2:
                drawn.push_back(circle(c, s / 2));
                break;
            case 3: { // a star with deep corners
                Ring ring;
                const int n = 3 + int(random() % 6);
                for (int i = 0; i < 2 * n; ++i) {
                    const double r = s / 2 * (i % 2 ? pick(random, 0.2, 0.6) : 1.0);
                    const double a = std::numbers::pi * i / n;
                    ring.push_back({c.x + r * std::cos(a), c.y + r * std::sin(a)});
                }
                drawn.push_back(polyline(ring, true));
                break;
            }
            default: { // a U, open to one of four sides
                const double w = s * 0.25;
                Ring ring{{0, 0}, {s, 0}, {s, s}, {s - w, s}, {s - w, w}, {w, w}, {w, s}, {0, s}};
                const unsigned side = unsigned(random() % 4);
                for (Vec2& p : ring) {
                    p = p - Vec2{s / 2, s / 2};
                    for (unsigned i = 0; i < side; ++i)
                        p = {-p.y, p.x};
                    p = p + c;
                }
                drawn.push_back(polyline(ring, true));
            }
            }
        }
    return drawn;
}

} // namespace

class ReviewChop : public QObject {
    Q_OBJECT

private slots:
    // In two halves, as are the insides below: with the sanitizers one alone took over 360 s.
    void keepsTheClearance_data();
    void keepsTheClearance();
    void keepsTheClearanceToo_data();
    void keepsTheClearanceToo();
    void armsOverTheEdge_data();
    void armsOverTheEdge();
    void lineBetweenTwoArms();
    void intoAPartThatIsOpen_data();
    void intoAPartThatIsOpen();
    void aSmallPartFarAway_data();
    void aSmallPartFarAway();
    void noSpikeBesideOnePart();
    void openPartsInAnyOrder_data();
    void openPartsInAnyOrder();
    void curveJustOverTheEdge_data();
    void curveJustOverTheEdge();
    void nearlyFlatArcs_data();
    void nearlyFlatArcs();
    void noClearance_data();
    void noClearance();
    void aShortWayRound_data();
    void aShortWayRound();
    void manyLines_data();
    void manyLines();
    void twoLinesAndThreeParts();
    void noSpikeToTheSide();
    void theSameGapForTwo();
    void selfCrossingOutline();
    void steppedGap();
    void cornersAtExactlyTwice_data();
    void cornersAtExactlyTwice();
    void coveredSheet();
    void insidesAndCopiesChangeNothing_data();
    void insidesAndCopiesChangeNothing();
    void insidesAndCopiesChangeNothingToo_data();
    void insidesAndCopiesChangeNothingToo();
    void linesDrawnByHandGo();
    void leftoverAfterTheLines();
    void coveredSheetByCommand();
    void gapsAtTheEdges_data();
    void gapsAtTheEdges();
    void gapsAtTheEdgesToo_data();
    void gapsAtTheEdgesToo();
    void roundPartsAtTheEdges_data();
    void roundPartsAtTheEdges();
    void smallPartsAtTheEdges_data();
    void smallPartsAtTheEdges();
    void smallPartsAtTheEdgesToo_data();
    void smallPartsAtTheEdgesToo();
    void oneGapInARow1_data();
    void oneGapInARow1();
    void oneGapInARow2_data();
    void oneGapInARow2();
    void oneGapInARow3_data();
    void oneGapInARow3();
    void oneGapInARow4_data();
    void oneGapInARow4();
    void oneGapInARow5_data();
    void oneGapInARow5();
    void oneGapInARow6_data();
    void oneGapInARow6();
    void oneGapInARow7_data();
    void oneGapInARow7();
    void oneGapInARow8_data();
    void oneGapInARow8();
    void alongALargeDiscToAWall();
    void specksAcrossTheEdge_data();
    void specksAcrossTheEdge();
    void time_data();
    void time();
    void crowdsOfSpecks_data();
    void crowdsOfSpecks();
    void longNarrowSheets_data();
    void longNarrowSheets();

private:
    static void clearanceKept();
    static void nothingChanged();
    static void gapsKept();
    static void smallPartsKept();
    static void gapIsFound();
};

namespace {

// Every other seed, from the first or from the second on.
void halfOfTheSeeds(int half) {
    QTest::addColumn<int>("seed");
    const int from = qEnvironmentVariableIntValue("REVIEW_FROM");
    for (int seed = from; seed < from + (qEnvironmentVariableIsSet("REVIEW_MANY") ? 300 : 20);
         ++seed)
        if ((seed - from) % 2 == half)
            QTest::addRow("%d", seed) << seed;
    // 53: lines cross if a bend may be outside the share of its line. 179: two arms of one part
    // reach onto the sheet, and the shortest way ends between them.
    if (!qEnvironmentVariableIsSet("REVIEW_MANY"))
        QTest::addRow("%d", half == 0 ? 53 : 179) << (half == 0 ? 53 : 179);
}

} // namespace

void ReviewChop::keepsTheClearance_data() {
    halfOfTheSeeds(0);
}

void ReviewChop::keepsTheClearance() {
    clearanceKept();
}

void ReviewChop::keepsTheClearanceToo_data() {
    halfOfTheSeeds(1);
}

void ReviewChop::keepsTheClearanceToo() {
    clearanceKept();
}

void ReviewChop::clearanceKept() {
    QFETCH(int, seed);
    Random random(unsigned(seed) * 7919u + 1u);
    const Bounds area{{0, 0}, {pick(random, 400, 1500), pick(random, 400, 1500)}};
    const std::vector<Contour> drawn = layout(random, area);
    const Chops chops{int(random() % 5), int(random() % 5), pick(random, 0.5, 25)};
    const Verdict verdict =
        judge(chopLines(drawn, area, std::nullopt, chops), drawn, area, chops, 3.0);
    QVERIFY2(verdict.wrong.isEmpty(), qPrintable(verdict.wrong));
    if (verdict.interrupted > 0)
        qInfo("interrupted %d of %d, avoidable %d", verdict.interrupted,
              chops.upright + chops.level, verdict.avoidable);
    QCOMPARE(verdict.avoidable, 0);
    QVERIFY2(verdict.crossing.isEmpty(), qPrintable(verdict.crossing));
}

// Second look. Parts with two or three arms that hang over the edges, so that what joins the arms
// is on the sheet or beside it, and small parts between them.
void ReviewChop::armsOverTheEdge_data() {
    QTest::addColumn<int>("seed");
    const int from = qEnvironmentVariableIntValue("REVIEW_FROM");
    for (int seed = from; seed < from + (qEnvironmentVariableIsSet("REVIEW_MANY") ? 200 : 12);
         ++seed)
        QTest::addRow("%d", seed) << seed;
}

void ReviewChop::armsOverTheEdge() {
    QFETCH(int, seed);
    Random random(unsigned(seed) * 6151u + 3u);
    const double size = 1000.0;
    const Bounds area{{0, 0}, {size, size}};
    std::vector<Contour> drawn;
    for (unsigned side = 0; side < 4; ++side) {
        if (random() % 3 == 0)
            continue;
        const int arms = 2 + int(random() % 2);
        const double joint = pick(random, -60, 250); // where the arms are joined, below 0 outside
        const double thick = pick(random, 10, 60);
        // From the joint the arms go to the edge if it is on the sheet, and inwards if it is not.
        const double end = joint > 0 ? -30.0 : pick(random, 60, 300);
        const double x = pick(random, 100, 400);
        const double step = pick(random, 90, 220);
        const double lean = pick(random, -40, 40);
        Ring ring{{x, joint + (joint > 0 ? thick : -thick)}};
        for (int i = 0; i < arms; ++i) {
            ring.push_back({x + i * step, joint});
            ring.push_back({x + i * step + lean, end});
            ring.push_back({x + i * step + lean + 30, end});
            ring.push_back({x + i * step + 30, joint});
        }
        ring.push_back({ring.back().x, ring.front().y});
        for (Vec2& p : ring)
            for (unsigned i = 0; i < side; ++i)
                p = {size - p.y, p.x};
        drawn.push_back(polyline(ring, true));
    }
    for (int i = 0; i < 6; ++i)
        drawn.push_back(turned({pick(random, 0, size), pick(random, 0, size)},
                               pick(random, 20, 200), pick(random, 20, 80), pick(random, 0, 3)));
    const Chops chops{1 + int(random() % 3), 1 + int(random() % 3), pick(random, 1, 15)};
    const Verdict verdict =
        judge(chopLines(drawn, area, std::nullopt, chops), drawn, area, chops, 3.0);
    QVERIFY2(verdict.wrong.isEmpty(), qPrintable(verdict.wrong));
    QVERIFY2(verdict.crossing.isEmpty(), qPrintable(verdict.crossing));
    // Not demanded: see lineBetweenTwoArms().
    if (verdict.avoidable > 0)
        qInfo("interrupted %d, avoidable %d", verdict.interrupted, verdict.avoidable);
}

// A comb whose back is above the sheet. The line comes up beside its middle arm, and the wide space
// next to that is open to the edge of the sheet. This is seed 1 of the layouts above.
void ReviewChop::lineBetweenTwoArms() {
    const Bounds area{{0, 0}, {1000, 1000}};
    const std::vector<Contour> comb{polyline({{696, 1040},
                                              {696, 1015},
                                              {666, 796},
                                              {636, 796},
                                              {666, 1015},
                                              {523, 1015},
                                              {493, 796},
                                              {463, 796},
                                              {493, 1015},
                                              {351, 1015},
                                              {321, 796},
                                              {291, 796},
                                              {321, 1015},
                                              {321, 1040}},
                                             true)};
    const Chops chops{3, 0, 4};
    const Verdict verdict =
        judge(chopLines(comb, area, std::nullopt, chops), comb, area, chops, 3.0);
    QVERIFY2(verdict.wrong.isEmpty(), qPrintable(verdict.wrong));
    QCOMPARE(verdict.avoidable, 0);
}

// A part like a U, which can be open towards the line. It must not go to the bottom of the U, out
// again and then around.
void ReviewChop::intoAPartThatIsOpen_data() {
    QTest::addColumn<double>("degrees");
    for (int degrees = 0; degrees < 360; degrees += 15)
        QTest::addRow("%d degrees", degrees) << double(degrees);
}

void ReviewChop::intoAPartThatIsOpen() {
    QFETCH(double, degrees);
    const Bounds area{{0, 0}, {2500, 1250}};
    const Transform turn = Transform::rotationDegrees(degrees, {1290, 630});
    const std::vector<Contour> part{polyline({{990, 300},
                                              {1040, 300},
                                              {1040, 900},
                                              {1540, 900},
                                              {1540, 300},
                                              {1590, 300},
                                              {1590, 960},
                                              {990, 960}},
                                             true)
                                        .transformed(turn)};
    const Chops chops{1, 0, 10};
    const auto lines = chopLines(part, area, std::nullopt, chops);
    const Verdict verdict = judge(lines, part, area, chops);
    QVERIFY2(verdict.wrong.isEmpty(), qPrintable(verdict.wrong));
    QCOMPARE(verdict.interrupted, 0);
    double way = 0.0;
    for (std::size_t i = 1; i < lines[0].pieces[0].size(); ++i)
        way += distance(lines[0].pieces[0][i - 1], lines[0].pieces[0][i]);

    // The shortest from the place of the line at one edge to its place at the other, around the
    // corners of the U with the clearance to each of its sides.
    const auto shortest = [&](double side) {
        std::vector<Vec2> places{{1250, 1250}};
        for (const Vec2 corner : {Vec2{980, 290}, {1600, 290}, {1600, 970}, {980, 970}})
            places.push_back(turn(corner));
        Vec2 at{1250, 0};
        double length = 0.0;
        while (at != places.front()) {
            Vec2 next = places.front();
            for (const Vec2 place : places)
                if (place.y > at.y && side * cross(next - at, place - at) > 0.0)
                    next = place;
            length += distance(at, next);
            at = next;
        }
        return length;
    };
    const double least = std::min(shortest(1.0), shortest(-1.0));
    QVERIFY2(way < 1.1 * least, qPrintable(QStringLiteral("%1 instead of %2").arg(way).arg(least)));
}

double lengthOf(const ChopLine& line) {
    double all = 0.0;
    for (const auto& piece : line.pieces)
        for (std::size_t i = 1; i < piece.size(); ++i)
            all += distance(piece[i - 1], piece[i]);
    return all;
}

// The line goes around a part, and far away on its other side is a small one. At 833 mm, twice half
// a share, that one stops to matter. A little nearer it must hardly matter, as the line goes over
// from its place to the middle of a gap little by little.
void ReviewChop::aSmallPartFarAway_data() {
    QTest::addColumn<double>("gap");
    for (const int gap : {640, 680, 720, 740, 760, 780, 800, 820, 830, 840, 860})
        QTest::addRow("%d", gap) << double(gap);
}

void ReviewChop::aSmallPartFarAway() {
    QFETCH(double, gap);
    const Bounds area{{0, 0}, {2500, 1250}};
    const Chops chops{2, 0, 10};
    const std::vector<Contour> one{rect(1540, 500, 300, 250)};
    const std::vector<Contour> both{one[0], rect(1540 - gap - 100, 600, 100, 50)};
    const auto alone = chopLines(one, area, std::nullopt, chops);
    const auto lines = chopLines(both, area, std::nullopt, chops);
    const Verdict verdict = judge(lines, both, area, chops);
    QVERIFY2(verdict.wrong.isEmpty(), qPrintable(verdict.wrong));
    QCOMPARE(verdict.interrupted, 0);
    const double usual = lengthOf(alone[1]);
    const double way = lengthOf(lines[1]);
    QVERIFY2(way < 1.25 * usual,
             qPrintable(QStringLiteral("%1, and %2 without it").arg(way).arg(usual)));
}

// The same with two parts that are open to the side: at the corner of the L the second line went
// 150 mm aside and back again, with an angle of 25 degrees at the end of that.
void ReviewChop::noSpikeBesideOnePart() {
    const Bounds area{{0, 0}, {2500, 1250}};
    const Chops chops{2, 0, 14.582203};
    const std::vector<Contour> parts{polyline({{1539.6, 661.3},
                                               {1703.9, 325.4},
                                               {1801.8, 373.3},
                                               {1685.4, 611.3},
                                               {1920.3, 726.2},
                                               {1872.4, 824.1}},
                                              true),
                                     polyline({{565.0, 199.9},
                                               {687.1, 656.5},
                                               {329.0, 752.2},
                                               {315.9, 703.5},
                                               {625.3, 620.8},
                                               {579.7, 450.4},
                                               {310.7, 522.4},
                                               {257.4, 484.4},
                                               {566.7, 401.7},
                                               {529.3, 261.7},
                                               {219.9, 344.4},
                                               {206.9, 295.7}},
                                              true)};
    const auto lines = chopLines(parts, area, std::nullopt, chops);
    const Verdict verdict = judge(lines, parts, area, chops);
    QVERIFY2(verdict.wrong.isEmpty(), qPrintable(verdict.wrong));
    QCOMPARE(verdict.interrupted, 0);
    for (const ChopLine& line : lines)
        for (std::size_t i = 2; i < line.pieces[0].size(); ++i) {
            const Vec2 before = line.pieces[0][i - 1] - line.pieces[0][i - 2];
            const Vec2 behind = line.pieces[0][i] - line.pieces[0][i - 1];
            QVERIFY2(dot(before, behind) > 0.0,
                     qPrintable(place("turns back", i, line.pieces[0][i - 1], lengthOf(line))));
        }
}

// Parts like a U, an L and a comb at any angle, some over the edge. The lines keep their distance
// and stay apart, and are the same to the last digit whatever the order of the parts.
void ReviewChop::openPartsInAnyOrder_data() {
    QTest::addColumn<unsigned>("seed");
    for (unsigned seed = 1; seed <= 12; ++seed)
        QTest::addRow("%u", seed) << seed;
}

void ReviewChop::openPartsInAnyOrder() {
    QFETCH(unsigned, seed);
    const Bounds area{{0, 0}, {2500, 1250}};
    Random random(seed);
    const Chops chops{1 + int(seed % 3), int(seed % 2), pick(random, 2, 25)};
    std::vector<Contour> parts;
    std::vector<Bounds> taken;
    for (int i = 0; i < 12; ++i) {
        const double w = pick(random, 200, 700);
        const double h = pick(random, 200, 700);
        const double t = std::min(w, h) * pick(random, 0.08, 0.25);
        Ring ring;
        switch (random() % 3) {
        case 0:
            ring = {{0, 0}, {w, 0}, {w, h}, {w - t, h}, {w - t, t}, {t, t}, {t, h}, {0, h}};
            break;
        case 1:
            ring = {{0, 0}, {w, 0}, {w, t}, {t, t}, {t, h}, {0, h}};
            break;
        default:
            ring = {{0, 0},         {w, 0},     {w, h},     {w - t, h}, {w - t, t}, {w / 2 + t, t},
                    {w / 2 + t, h}, {w / 2, h}, {w / 2, t}, {t, t},     {t, h},     {0, h}};
        }
        const Transform turn = Transform::rotationDegrees(pick(random, 0, 360), {w / 2, h / 2});
        const Vec2 by = Vec2{pick(random, 0, 2500), pick(random, 0, 1250)} - Vec2{w / 2, h / 2};
        Bounds box;
        for (Vec2& p : ring) {
            p = turn(p) + by;
            box.include(p);
        }
        if (std::ranges::any_of(taken, [&](const Bounds& other) {
                return box.min.x < other.max.x && other.min.x < box.max.x &&
                       box.min.y < other.max.y && other.min.y < box.max.y;
            }))
            continue;
        taken.push_back(box);
        parts.push_back(polyline(ring, true));
    }
    const auto lines = chopLines(parts, area, std::nullopt, chops);
    const Verdict verdict = judge(lines, parts, area, chops);
    QVERIFY2(verdict.wrong.isEmpty(), qPrintable(verdict.wrong));
    QVERIFY2(verdict.crossing.isEmpty(), qPrintable(verdict.crossing));
    std::ranges::reverse(parts);
    const auto again = chopLines(parts, area, std::nullopt, chops);
    QCOMPARE(again.size(), lines.size());
    for (std::size_t i = 0; i < lines.size(); ++i)
        QVERIFY(again[i].pieces == lines[i].pieces);
}

// Its lowest point is a little nearer to the edge of the sheet than the clearance, so no line can
// end below it. The ends of the pieces that the curve is made of may all be far enough away.
void ReviewChop::curveJustOverTheEdge_data() {
    QTest::addColumn<double>("radius");
    QTest::addColumn<double>("more");
    for (const double radius : {20.0, 50.0, 120.0, 200.0, 3000.0})
        for (const double more : {0.001, 0.04})
            QTest::addRow("radius %g, %g too near", radius, more) << radius << more;
}

void ReviewChop::curveJustOverTheEdge() {
    QFETCH(double, radius);
    QFETCH(double, more);
    const Bounds area{{0, 0}, {1000, 800}};
    const Chops chops{1, 0, 10};
    const std::vector<Contour> parts{circle({500, 810 - more + radius}, radius)};
    const double room = exactDistance(chopLines(parts, area, std::nullopt, chops), parts);
    QVERIFY2(room >= 10 - 2 * tol::kSamePoint, qPrintable(QString::number(room, 'g', 12)));
}

// Arcs that rise less than a hundredth of a millimetre have centres so far away that a distance to
// them has not enough digits. The gap is exactly as wide as it has to be all the way.
void ReviewChop::nearlyFlatArcs_data() {
    QTest::addColumn<double>("size");
    QTest::addColumn<double>("rise");
    QTest::newRow("1 m, 2e-9") << 1000.0 << 2e-9;
    QTest::newRow("1 m, 1e-6") << 1000.0 << 1e-6;
    QTest::newRow("2 m, 1e-7") << 2000.0 << -1e-7;
    QTest::newRow("2 m, 1e-5") << 2000.0 << -1e-5;
}

void ReviewChop::nearlyFlatArcs() {
    QFETCH(double, size);
    QFETCH(double, rise);
    const Bounds area{{0, 0}, {2500, 2300}};
    const Chops chops{1, 0, 10};
    const auto part = [&](double x) {
        const double bulge = 2.0 * rise / size;
        return ContourBuilder({x, 100})
            .arcTo({x, 100 + size}, bulge)
            .lineTo({x + 40, 100 + size})
            .arcTo({x + 40, 100}, bulge)
            .close()
            ->transformed(Transform::rotationDegrees(3.0, {1250, 1100}));
    };
    // Arcs that rise into the gap would make it narrower.
    const std::vector<Contour> parts{part(1200), part(1260 + std::max(0.0, -2.0 * rise))};
    const auto lines = chopLines(parts, area, std::nullopt, chops);
    const double room = exactDistance(lines, parts);
    QVERIFY2(room >= 10 - 2 * tol::kSamePoint, qPrintable(QString::number(room, 'g', 12)));
    QCOMPARE(lines[0].pieces.size(), 1u);
}

// With no clearance at all there is still a way beside a part that stands alone.
void ReviewChop::noClearance_data() {
    QTest::addColumn<double>("clearance");
    for (const double clearance : {0.0, 1e-7, 1e-5, 0.01, 0.1, 0.2, 0.5, 1.0})
        QTest::addRow("%g", clearance) << clearance;
}

void ReviewChop::noClearance() {
    QFETCH(double, clearance);
    const std::vector<Contour> drawn{rect(480, 300, 100, 200)};
    const auto lines = chopLines(drawn, {{0, 0}, {1000, 800}}, std::nullopt, {1, 0, clearance});
    QVERIFY(!lines[0].isInterrupted);
    QCOMPARE(lines[0].pieces.size(), 1u);
}

// The gap at the place of the line is too narrow by a little, and there is a wide one beside it.
// The way through that is only a few percent longer.
void ReviewChop::aShortWayRound_data() {
    QTest::addColumn<double>("beside");
    for (const double beside : {40.0, 80.0, 120.0, 200.0, 300.0})
        QTest::addRow("%g", beside) << beside;
}

void ReviewChop::aShortWayRound() {
    QFETCH(double, beside);
    const Bounds area{{0, 0}, {1000, 1000}};
    const std::vector<Contour> drawn{rect(0, 480, 491, 40), rect(509, 480, beside - 9, 40),
                                     rect(560 + beside, 480, 440 - beside, 40)};
    const auto lines = chopLines(drawn, area, std::nullopt, {1, 0, 10.0});
    // Straight from the middle of the edge to the wide gap, through it, and back.
    const double aside = beside + 30.0;
    const double way = 40.0 + 2.0 * std::hypot(480.0, aside);
    QVERIFY2(!lines[0].isInterrupted,
             qPrintable(QStringLiteral("interrupted, and the way round is %1 long").arg(way)));
}

// More lines than there are gaps: each hugs the edge of its share, and so may its neighbour.
void ReviewChop::manyLines_data() {
    QTest::addColumn<int>("seed");
    for (int seed = 0; seed < 4; ++seed)
        QTest::addRow("%d", seed) << seed;
}

void ReviewChop::manyLines() {
    QFETCH(int, seed);
    Random random(unsigned(seed) * 104729u + 5u);
    const Bounds area{{0, 0}, {pick(random, 400, 1200), pick(random, 400, 1200)}};
    const std::vector<Contour> drawn = layout(random, area);
    const Chops chops{5 + int(random() % 36), 5 + int(random() % 36), pick(random, 0, 15)};
    const Verdict verdict = judge(chopLines(drawn, area, std::nullopt, chops), drawn, area, chops);
    QVERIFY2(verdict.wrong.isEmpty(), qPrintable(verdict.wrong));
    QVERIFY2(verdict.crossing.isEmpty(), qPrintable(verdict.crossing));
}

// The smallest layout found in which the lines cross. Nothing touches or overlaps here.
void ReviewChop::twoLinesAndThreeParts() {
    const Bounds area{{0, 0}, {1000, 1000}};
    const std::vector<Contour> drawn{rect(80, 400, 140, 360), rect(190, 30, 200, 250),
                                     rect(540, 270, 270, 120)};
    const Chops chops{2, 0, 10.0};
    const Verdict verdict = judge(chopLines(drawn, area, std::nullopt, chops), drawn, area, chops);
    QVERIFY2(verdict.wrong.isEmpty(), qPrintable(verdict.wrong));
    QVERIFY2(verdict.crossing.isEmpty(), qPrintable(verdict.crossing));
}

// The same layout. The second line has its place at 667 and may be between 500 and 1000.
void ReviewChop::noSpikeToTheSide() {
    const std::vector<Contour> drawn{rect(80, 400, 140, 360), rect(190, 30, 200, 250),
                                     rect(540, 270, 270, 120)};
    const auto lines = chopLines(drawn, {{0, 0}, {1000, 1000}}, std::nullopt, {2, 0, 10.0});
    double least = 1000.0;
    for (const auto& piece : lines[1].pieces)
        for (const Vec2 p : piece)
            least = std::min(least, p.x);
    QVERIFY2(least >= 500.0 - 20.0, qPrintable(QStringLiteral("gets to x %1").arg(least)));
}

// Two wide parts and two lines, and the only gaps are where the shares of the lines meet.
void ReviewChop::theSameGapForTwo() {
    const Bounds area{{0, 0}, {1200, 600}};
    for (const double width : {20.0, 24.0, 40.0, 60.0}) {
        const std::vector<Contour> drawn{rect(-10, 50, 610 - width / 2, 500),
                                         rect(600 + width / 2, 50, 610, 500)};
        const Chops chops{2, 0, 10.0};
        const auto lines = chopLines(drawn, area, std::nullopt, chops);
        const Verdict verdict = judge(lines, drawn, area, chops, 1.0);
        QVERIFY2(verdict.wrong.isEmpty(), qPrintable(verdict.wrong));
        QVERIFY2(verdict.crossing.isEmpty(), qPrintable(verdict.crossing));
        QCOMPARE(verdict.interrupted, 0);
    }
}

// A star drawn in one go. Its middle is material of the part for anybody who looks at it.
void ReviewChop::selfCrossingOutline() {
    Ring ring;
    for (int i = 0; i < 5; ++i) {
        const double a = std::numbers::pi * (0.5 + 0.8 * i);
        ring.push_back({500 + 400 * std::cos(a), 500 + 400 * std::sin(a)});
    }
    const auto lines =
        chopLines({polyline(ring, true)}, {{0, 0}, {1000, 1000}}, std::nullopt, {1, 1, 5.0});
    for (const ChopLine& line : lines)
        for (const auto& piece : line.pieces)
            for (std::size_t i = 1; i < piece.size(); ++i)
                for (int k = 0; k <= 50; ++k) {
                    const Vec2 p = piece[i - 1] + (piece[i] - piece[i - 1]) * (k / 50.0);
                    QVERIFY2(std::hypot(p.x - 500, p.y - 500) > 150,
                             qPrintable(place("in the star", 0, p, 0)));
                }
}

// The gap keeps its width of 100 and goes 40 aside half way up: 50 mm on each side all the way.
void ReviewChop::steppedGap() {
    const Bounds area{{0, 0}, {1300, 1000}};
    const std::vector<Contour> drawn{rect(0, 0, 580, 480), rect(680, 0, 620, 480),
                                     rect(0, 500, 620, 500), rect(720, 500, 580, 500)};
    const auto lines = chopLines(drawn, area, std::nullopt, {1, 0, 10.0});
    QCOMPARE(lines[0].pieces.size(), 1u);
    const auto& piece = lines[0].pieces[0];
    double worst = 0.0;
    for (std::size_t i = 1; i < piece.size(); ++i)
        for (int k = 0; k <= 200; ++k) {
            const Vec2 p = piece[i - 1] + (piece[i] - piece[i - 1]) * (k / 200.0);
            if (p.y < 400)
                worst = std::max(worst, std::abs(p.x - 630.0));
            if (p.y > 580)
                worst = std::max(worst, std::abs(p.x - 670.0));
        }
    QVERIFY2(worst <= 5.0, qPrintable(QStringLiteral("%1 mm off the middle of a gap of 100, %2 "
                                                     "points")
                                          .arg(worst)
                                          .arg(piece.size())));
}

// Interlocking L shapes, a gap of exactly twice the clearance between them, turned.
void ReviewChop::cornersAtExactlyTwice_data() {
    QTest::addColumn<double>("angle");
    for (const double angle : {0.0, 0.3, 7.0, 21.0, 45.0, 60.0})
        QTest::addRow("%g", angle) << angle;
}

void ReviewChop::cornersAtExactlyTwice() {
    QFETCH(double, angle);
    const Bounds area{{0, 0}, {1000, 1000}};
    const double a = angle * std::numbers::pi / 180;
    const auto place = [&](Ring ring) {
        for (Vec2& p : ring) {
            const Vec2 q = p - Vec2{500, 500};
            p = {500 + q.x * std::cos(a) - q.y * std::sin(a),
                 500 + q.x * std::sin(a) + q.y * std::cos(a)};
        }
        return polyline(ring, true);
    };
    // A gap of 20 that goes up at x = 440, aside at y = 500 and up again at x = 560.
    const std::vector<Contour> drawn{
        place({{200, 250}, {430, 250}, {430, 510}, {550, 510}, {550, 750}, {200, 750}}),
        place({{450, 250}, {800, 250}, {800, 750}, {570, 750}, {570, 490}, {450, 490}})};
    for (const double clearance : {10.0, 10.001, 9.0}) {
        const Chops chops{1, 1, clearance};
        const auto lines = chopLines(drawn, area, std::nullopt, chops);
        const Verdict verdict = judge(lines, drawn, area, chops);
        QVERIFY2(verdict.wrong.isEmpty(), qPrintable(verdict.wrong));
        qInfo("clearance %g: interrupted %d", clearance, verdict.interrupted);
    }
}

void ReviewChop::coveredSheet() {
    const Bounds area{{0, 0}, {1000, 500}};
    for (const auto& drawn :
         {std::vector{rect(-50, -50, 1100, 600)}, std::vector{rect(0, 0, 1000, 500)},
          std::vector{circle({500, 250}, 5000)}}) {
        const auto lines = chopLines(drawn, area, std::nullopt, {2, 2, 10.0});
        for (const ChopLine& line : lines) {
            QVERIFY(line.isInterrupted);
            QVERIFY(line.pieces.empty());
        }
    }
    for (const double clearance : {1e3, 1e5, 1e9, 1e15, 1e200, 1.5e308}) {
        const std::vector<Contour> drawn{rect(400, 200, 100, 100)};
        const Chops chops{2, 2, clearance};
        const auto lines = chopLines(drawn, area, std::nullopt, chops);
        const Verdict verdict = judge(lines, drawn, area, chops);
        QVERIFY2(verdict.wrong.isEmpty(), qPrintable(verdict.wrong));
        QCOMPARE(verdict.interrupted, 4);
    }
}

void ReviewChop::insidesAndCopiesChangeNothing_data() {
    halfOfTheSeeds(0);
}

void ReviewChop::insidesAndCopiesChangeNothing() {
    nothingChanged();
}

void ReviewChop::insidesAndCopiesChangeNothingToo_data() {
    halfOfTheSeeds(1);
}

void ReviewChop::insidesAndCopiesChangeNothingToo() {
    nothingChanged();
}

void ReviewChop::nothingChanged() {
    QFETCH(int, seed);
    Random random(unsigned(seed) * 31u + 9u);
    const Bounds area{{0, 0}, {1000, 700}};
    std::vector<Contour> drawn;
    std::vector<Contour> more;
    for (int i = 0; i < 12; ++i) {
        const Vec2 c{pick(random, 0, 1000), pick(random, 0, 700)};
        const double w = pick(random, 40, 250);
        const double h = pick(random, 40, 250);
        const double a = pick(random, 0, 3);
        drawn.push_back(turned(c, w, h, a));
        more.push_back(turned(c, w * 0.8, h * 0.8, a)); // inside
        more.push_back(circle(c, std::min(w, h) * 0.2));
        more.push_back(polyline({{c.x, c.y}, {c.x + 500, c.y + 3}}, false)); // an open one
    }
    std::vector<Contour> all = more; // the inner ones first
    all.insert(all.end(), drawn.begin(), drawn.end());
    const Chops chops{3, 2, 8.0};
    const auto one = chopLines(drawn, area, std::nullopt, chops);
    const auto two = chopLines(all, area, std::nullopt, chops);
    QCOMPARE(two.size(), one.size());
    for (std::size_t i = 0; i < one.size(); ++i) {
        QCOMPARE(two[i].isInterrupted, one[i].isInterrupted);
        QVERIFY(two[i].pieces == one[i].pieces);
    }
}

const doc::Registry& registry() {
    static const doc::Registry r = [] {
        doc::Registry made;
        for (const auto add :
             {doc::addStructureCommands, doc::addDrawCommands, doc::addTransformCommands,
              doc::addArrangeCommands, doc::addShapeCommands})
            if (const auto added = add(made); !added)
                qFatal("The commands do not follow the registry rules");
        return made;
    }();
    return r;
}

// s1, 1000 x 500, with one layer
doc::Project blank() {
    doc::Project p;
    p.name = str("Chop");
    p.defaultSize = {1000.0, 500.0};
    p.next = {2, 2, 1};
    p.sheets = {sheet(str("s1"), str("Front"), {layer(str("l1"), str("Parts"))})};
    auto sized = std::make_shared<doc::Sheet>(*p.sheets[0]);
    sized->size = p.defaultSize;
    p.sheets[0] = std::move(sized);
    return p;
}

struct Bench {
    doc::Session session{registry(), blank()};
    QJsonObject value;

    bool run(const char* name, const QJsonObject& args) {
        const auto reply = session.run(str(name), args, doc::Author::Mcp);
        value = reply ? reply.value().value : QJsonObject{};
        if (!reply)
            qWarning("%s: %s", name, qPrintable(reply.error().message));
        return bool(reply);
    }
    bool chop(int perX, int perY, double clearance) {
        return run("path.chop-contour", {{str("sheet"), str("s1")},
                                         {str("per_x"), perX},
                                         {str("per_y"), perY},
                                         {str("clearance"), clearance}});
    }
    bool rectangle(double x, double y, double w, double h) {
        return run("draw.rectangle", {{str("on"), str("l1")},
                                      {str("corner"), QJsonArray{x, y}},
                                      {str("size"), QJsonArray{w, h}}});
    }
    std::vector<Bounds> on(const char* name) const {
        std::vector<Bounds> all;
        for (const doc::LayerPtr& one : session.project().sheets[0]->layers)
            if (one->name == str(name))
                for (const doc::ObjectPtr& object : one->objects)
                    all.push_back(std::get<doc::Path>(object->content).contours.at(0).bounds());
        return all;
    }
};

// Somebody who adds a line where one was interrupted puts it on the same layer. Nothing tells it
// from a line of an earlier call, so it goes, and docs/commands.md says so. Elsewhere it stays.
void ReviewChop::linesDrawnByHandGo() {
    Bench b;
    QVERIFY(b.chop(1, 0, 10));
    const QString layerId = b.value.value(str("layer")).toString();
    QVERIFY(b.run("draw.polyline",
                  {{str("on"), layerId},
                   {str("points"), QJsonArray{QJsonArray{100, 100}, QJsonArray{160, 130},
                                              QJsonArray{200, 100}}}}));
    QVERIFY(b.chop(1, 0, 10));
    QCOMPARE(b.value.value(str("removed")).toInteger(), 1);
    QCOMPARE(b.on("Chop Contour").size(), 1u);
}

// The task: "Together with Cut Leftover only the waste is chopped, not the rectangle that is kept."
// In this order the lines lie across the rectangle until they are drawn again, and the answer says
// so.
void ReviewChop::leftoverAfterTheLines() {
    Bench b;
    QVERIFY(b.rectangle(20, 20, 300, 440));
    QVERIFY(b.chop(1, 1, 10));
    QVERIFY(b.run("path.cut-leftover", {{str("sheet"), str("s1")}, {str("distance"), 20}}));
    qInfo("%s", QJsonDocument(b.value).toJson(QJsonDocument::Compact).constData());
    const auto cut = b.on("Cut Leftover");
    QCOMPARE(cut.size(), 1u);
    QCOMPARE(b.value.value(str("chopped")).toInteger(), 2);
    QVERIFY(b.chop(1, 1, 10));
    int across = 0;
    for (const Bounds& line : b.on("Chop Contour"))
        across += line.max.x > cut[0].max.x + 1;
    QCOMPARE(across, 0);
}

void ReviewChop::coveredSheetByCommand() {
    Bench b;
    QVERIFY(b.rectangle(0, 0, 1000, 500));
    const auto revision = b.session.revision();
    QVERIFY(b.chop(2, 1, 10));
    QCOMPARE(b.session.revision(), revision);
    QCOMPARE(b.value.value(str("ids")).toArray().size(), 0);
    QCOMPARE(b.value.value(str("lines")).toInteger(), 3);
    QCOMPARE(b.value.value(str("interrupted")).toInteger(), 3);
}

namespace {

// `half` is 1 for the next as many seeds.
void seeds(int usual, int half = 0) {
    QTest::addColumn<int>("seed");
    const int count = qEnvironmentVariableIsSet("REVIEW_MANY") ? 300 : usual;
    const int from = qEnvironmentVariableIntValue("REVIEW_FROM") + half * count;
    for (int seed = from; seed < from + count; ++seed)
        QTest::addRow("%d", seed) << seed;
}

// From the lower edge to another one: `side` quarter turns.
Vec2 atSide(Vec2 p, unsigned side, const Bounds& area) {
    switch (side) {
    case 0:
        return p;
    case 1:
        return {area.max.x - p.y, p.x};
    case 2:
        return {area.max.x - p.x, area.max.y - p.y};
    default:
        return {p.y, area.max.y - p.x};
    }
}

// Against the flood fill. A line may end although there is a way, if that is far from its place,
// but not if there is one of modest length in the middle of its share.
void judged(const std::vector<Contour>& drawn, const Bounds& area, const Chops& chops) {
    const auto lines = chopLines(drawn, area, std::nullopt, chops);
    const Verdict verdict = judge(lines, drawn, area, chops);
    QVERIFY2(verdict.wrong.isEmpty(), qPrintable(verdict.wrong));
    QVERIFY2(verdict.crossing.isEmpty(), qPrintable(verdict.crossing));
    const std::vector<Outline> parts = outlines(drawn);
    int upright = 0;
    int level = 0;
    for (const ChopLine& line : lines) {
        const int number = line.isUpright ? ++upright : ++level;
        if (!line.isInterrupted)
            continue;
        const double share =
            line.isUpright ? area.width() / (chops.upright + 1) : area.height() / (chops.level + 1);
        Bounds middle = area;
        double& low = line.isUpright ? middle.min.x : middle.min.y;
        double& high = line.isUpright ? middle.max.x : middle.max.y;
        high = low + share * (number + 0.3);
        low += share * (number - 0.3);
        const double cell = 1.0;
        const auto way =
            wayThrough(parts, middle, line.isUpright, 1, 0, chops.clearance, cell, cell);
        QVERIFY2(!way || *way > 1.5 * (line.isUpright ? area.height() : area.width()),
                 qPrintable(QStringLiteral("%1 line %2 ends, and there is a way of %3 mm")
                                .arg(str(line.isUpright ? "upright" : "level"))
                                .arg(number)
                                .arg(way.value_or(0))));
    }
}

} // namespace

// Rows of parts along the edges and around the corners of a small sheet: over the edge, just
// inside and just outside, of very different sizes, with gaps of about twice the clearance.
void ReviewChop::gapsAtTheEdges_data() {
    seeds(20);
}

void ReviewChop::gapsAtTheEdges() {
    gapsKept();
}

// In two halves, for the time with the sanitizers.
void ReviewChop::gapsAtTheEdgesToo_data() {
    seeds(20, 1);
}

void ReviewChop::gapsAtTheEdgesToo() {
    gapsKept();
}

void ReviewChop::gapsKept() {
    QFETCH(int, seed);
    Random random(unsigned(seed) * 4801u + 11u);
    const Bounds area{{0, 0}, {pick(random, 200, 500), pick(random, 150, 400)}};
    const Chops chops{1 + int(random() % 2), int(random() % 3), pick(random, 4, 20)};
    std::vector<Contour> drawn;
    const unsigned first = unsigned(random() % 4);
    for (unsigned i = 0; i < 2; ++i) {
        const unsigned side = (first + i) % 4;
        const double way = side % 2 == 1 ? area.height() : area.width();
        for (double x = pick(random, -60, 0); x < way + 40;) {
            const double w = std::exp(pick(random, std::log(2), std::log(way * 0.5)));
            const double h = std::exp(pick(random, std::log(3), std::log(120)));
            const int kind = int(random() % 3);
            const double beside = pick(random, 0, 1.02) * chops.clearance;
            const double y = kind == 0 ? -beside - h : kind == 1 ? beside : -pick(random, 0, h);
            const double slant = random() % 2 == 0 ? pick(random, -0.4, 0.4) * w : 0.0;
            Ring ring{{x, y}, {x + w, y}, {x + w + slant, y + h}, {x + slant, y + h}};
            for (Vec2& p : ring)
                p = atSide(p, side, area);
            drawn.push_back(polyline(ring, true));
            x += w + chops.clearance * pick(random, 0.9, 2.3);
        }
    }
    judged(drawn, area, chops);
}

// Discs that may overlap, also where one crossing of their outlines is on the sheet and the other
// outside of it.
void ReviewChop::roundPartsAtTheEdges_data() {
    seeds(30);
}

void ReviewChop::roundPartsAtTheEdges() {
    QFETCH(int, seed);
    Random random(unsigned(seed) * 3571u + 5u);
    const Bounds area{{0, 0}, {pick(random, 200, 500), pick(random, 150, 400)}};
    const Chops chops{1 + int(random() % 2), int(random() % 3), pick(random, 4, 40)};
    std::vector<Contour> drawn;
    for (int i = 2 + int(random() % 4); i > 0; --i) {
        // The outline goes by near a place on an edge, or near a corner.
        const unsigned side = unsigned(random() % 4);
        const double way = side % 2 == 1 ? area.height() : area.width();
        const Vec2 near = atSide({random() % 2 == 0 ? 0.0 : pick(random, 0, way), 0.0}, side, area);
        const double radius = std::exp(pick(random, std::log(5), std::log(400)));
        const double angle = pick(random, 0, 2 * std::numbers::pi);
        const double away = radius + pick(random, -2.5, 2.5) * chops.clearance;
        const Vec2 middle{near.x + away * std::cos(angle), near.y + away * std::sin(angle)};
        drawn.push_back(circle(middle, radius)
                            .transformed(Transform::rotationDegrees(pick(random, 0, 360), middle)));
    }
    judged(drawn, area, chops);
}

// Clusters of parts smaller than the clearance, on, across and beyond the edges: no line gets
// between most of them, and there must be no wall where one does.
void ReviewChop::smallPartsAtTheEdges_data() {
    seeds(20);
}

void ReviewChop::smallPartsAtTheEdges() {
    smallPartsKept();
}

// In two halves, as with the sanitizers one alone took over 360 s.
void ReviewChop::smallPartsAtTheEdgesToo_data() {
    seeds(20, 1);
}

void ReviewChop::smallPartsAtTheEdgesToo() {
    smallPartsKept();
}

void ReviewChop::smallPartsKept() {
    QFETCH(int, seed);
    Random random(unsigned(seed) * 6007u + 3u);
    const Bounds area{{0, 0}, {pick(random, 200, 500), pick(random, 150, 400)}};
    const Chops chops{1 + int(random() % 2), int(random() % 3), pick(random, 8, 60)};
    std::vector<Contour> drawn;
    for (int cluster = 3 + int(random() % 6); cluster > 0; --cluster) {
        const unsigned side = unsigned(random() % 4);
        const double way = side % 2 == 1 ? area.height() : area.width();
        const Vec2 middle{pick(random, 0, way), pick(random, -1.3, 1.3) * chops.clearance};
        const double spread = pick(random, 0.1, 1.6) * chops.clearance;
        for (int i = 1 + int(random() % 7); i > 0; --i) {
            const double w = std::exp(pick(random, std::log(0.02), std::log(1.2)));
            const double h = std::exp(pick(random, std::log(0.02), std::log(1.2)));
            const Vec2 low{middle.x + pick(random, -spread, spread),
                           middle.y + pick(random, -spread, spread)};
            const Vec2 high = low + Vec2{w, h} * chops.clearance;
            Ring ring{low, {high.x, low.y}, high, {low.x, high.y}};
            for (Vec2& p : ring)
                p = atSide(p, side, area);
            drawn.push_back(polyline(ring, true));
        }
    }
    judged(drawn, area, chops);
}

namespace {

// Every eighth, as all of them together take too long with the sanitizers. The sides, in quarter
// turns from the lower edge on, need very different times, so each part gets something of all.
void gapsInRows(int part) {
    QTest::addColumn<unsigned>("side");
    QTest::addColumn<double>("depth"); // of the row, in clearances
    QTest::addColumn<double>("size");
    QTest::addColumn<double>("room"); // from the middle of the gap, more or less than the clearance
    int row = 0;
    for (const double depth : {0.02, 0.3, 0.6, 0.9, 0.98})
        for (const double size : {0.004, 0.1, 0.4})
            for (const double room : {-0.1, -0.01, -0.001, 0.001, 0.01, 0.1, 0.25})
                for (const unsigned side : {0U, 1U, 2U, 3U}) {
                    // One further after each eight, or a part would only get one of the sides.
                    if ((row + row / 8) % 8 == part - 1)
                        QTest::addRow("side %u, depth %g, size %g, room %g", side, depth, size,
                                      room)
                            << side << depth << size << room;
                    ++row;
                }
}

} // namespace

void ReviewChop::oneGapInARow1_data() {
    gapsInRows(1);
}

void ReviewChop::oneGapInARow1() {
    gapIsFound();
}

void ReviewChop::oneGapInARow2_data() {
    gapsInRows(2);
}

void ReviewChop::oneGapInARow2() {
    gapIsFound();
}

void ReviewChop::oneGapInARow3_data() {
    gapsInRows(3);
}

void ReviewChop::oneGapInARow3() {
    gapIsFound();
}

void ReviewChop::oneGapInARow4_data() {
    gapsInRows(4);
}

void ReviewChop::oneGapInARow4() {
    gapIsFound();
}

void ReviewChop::oneGapInARow5_data() {
    gapsInRows(5);
}

void ReviewChop::oneGapInARow5() {
    gapIsFound();
}

void ReviewChop::oneGapInARow6_data() {
    gapsInRows(6);
}

void ReviewChop::oneGapInARow6() {
    gapIsFound();
}

void ReviewChop::oneGapInARow7_data() {
    gapsInRows(7);
}

void ReviewChop::oneGapInARow7() {
    gapIsFound();
}

void ReviewChop::oneGapInARow8_data() {
    gapsInRows(8);
}

void ReviewChop::oneGapInARow8() {
    gapIsFound();
}

// A row of small parts beyond the whole edge, with one gap. The line gets through it if the place
// of the edge between the two is as far from them as the clearance, however near they are to each
// other.
void ReviewChop::gapIsFound() {
    QFETCH(unsigned, side);
    QFETCH(double, depth);
    QFETCH(double, size);
    QFETCH(double, room);
    const Bounds area{{0, 0}, {600, 500}};
    const double clearance = 50;
    const double way = side % 2 == 1 ? area.height() : area.width();
    const double middle = 0.52 * way;
    const double d = depth * clearance;
    const double s = size * clearance;
    // Half the gap, so that the middle of it on the edge has this distance from the corners.
    const double half = std::sqrt(std::pow(clearance * (1 + room), 2) - d * d);
    if (!(half > 0.01 * clearance))
        QSKIP("There is no gap like this.");
    std::vector<Contour> drawn;
    const auto part = [&](double x) {
        Ring ring{{x, -d - s}, {x + s, -d - s}, {x + s, -d}, {x, -d}};
        for (Vec2& p : ring)
            p = atSide(p, side, area);
        drawn.push_back(polyline(ring, true));
    };
    // The others leave no room between them.
    const double step = s + 0.15 * std::sqrt(clearance * clearance - d * d);
    for (double x = middle + half; x < way + clearance; x += step)
        part(x);
    for (double x = middle - half - s; x > -clearance - s; x -= step)
        part(x);
    const bool isUpright = side % 2 == 0;
    const Chops chops{isUpright ? 1 : 0, isUpright ? 0 : 1, clearance};
    const auto lines = chopLines(drawn, area, std::nullopt, chops);
    const Verdict verdict = judge(lines, drawn, area, chops);
    QVERIFY2(verdict.wrong.isEmpty(), qPrintable(verdict.wrong));
    QCOMPARE(lines.size(), std::size_t(1));
    QCOMPARE(lines[0].isInterrupted, room < 0);
}

// The second line has to end at the box. At its place it lies in the disc from edge to edge, so
// that nothing of it would be left; along the disc there is much to cut.
void ReviewChop::alongALargeDiscToAWall() {
    const Bounds area{{0, 0}, {411.7, 300.7}};
    const std::vector<Contour> drawn{circle({38, 196}, 300), rect(300, 200, 150, 10)};
    const Chops chops{2, 0, 12.75};
    const auto lines = chopLines(drawn, area, std::nullopt, chops);
    const Verdict verdict = judge(lines, drawn, area, chops);
    QVERIFY2(verdict.wrong.isEmpty(), qPrintable(verdict.wrong));
    QCOMPARE(lines.size(), std::size_t(2));
    QVERIFY(lines[1].isInterrupted);
    double length = 0;
    for (const auto& piece : lines[1].pieces)
        for (std::size_t i = 1; i < piece.size(); ++i)
            length += distance(piece[i - 1], piece[i]);
    QVERIFY2(length > 200, qPrintable(QString::number(length)));
}

// Review of M5-31. Specks smaller than a cell, so many that most have no node of their own. To
// whichever side they go, the line keeps its distance and ends only where there is no way.
void ReviewChop::crowdsOfSpecks_data() {
    seeds(5);
}

void ReviewChop::crowdsOfSpecks() {
    QFETCH(int, seed);
    Random random(unsigned(seed) * 7717u + 1u);
    const Bounds area{{0, 0}, {pick(random, 200, 500), pick(random, 150, 400)}};
    const Chops chops{1 + int(random() % 2), int(random() % 3),
                      std::exp(pick(random, std::log(1.0), std::log(20.0)))};
    const double cell = std::sqrt(area.width() * area.height() / tol::kChopNodes);
    std::vector<Contour> drawn;
    for (int crowd = 1 + int(random() % 3); crowd > 0; --crowd) {
        const bool isLevel = random() % 2 == 0;
        const double along = pick(random, 20, 0.6 * (isLevel ? area.width() : area.height()));
        const double thick = random() % 2 == 0 ? 0.3 * cell : pick(random, 1, 20) * cell;
        Vec2 middle{pick(random, 0, area.width()), pick(random, 0, area.height())};
        if (random() % 2 == 0) // at an edge
            (isLevel ? middle.y : middle.x) = random() % 2 == 0 ? 0.0
                                              : isLevel         ? area.height()
                                                                : area.width();
        for (int i = 100 + int(random() % 400); i > 0; --i) {
            const double u = pick(random, -0.5, 0.5) * along;
            const double v = pick(random, -0.5, 0.5) * thick;
            const double size = std::exp(pick(random, std::log(0.02), std::log(0.6))) * cell;
            const Vec2 low = middle + (isLevel ? Vec2{u, v} : Vec2{v, u});
            drawn.push_back(rect(low.x, low.y, size, size * pick(random, 0.3, 1.0)));
        }
    }
    judged(drawn, area, chops);
}

// With thousands of places a line is straightened in two rounds.
void ReviewChop::longNarrowSheets_data() {
    seeds(2);
}

void ReviewChop::longNarrowSheets() {
    QFETCH(int, seed);
    Random random(unsigned(seed) * 991u + 5u);
    const double width = pick(random, 3, 60);
    const double height = width * std::exp(pick(random, std::log(300.0), std::log(2000.0)));
    const bool isUpright = seed % 2 == 0;
    const Bounds area{{0, 0}, isUpright ? Vec2{width, height} : Vec2{height, width}};
    const Chops chops{isUpright ? 1 : 0, isUpright ? 0 : 1, width * pick(random, 0.02, 0.12)};
    const double pitch = width * pick(random, 1, 6);
    std::vector<Contour> drawn;
    // Each reaches over the middle at most as far as leaves room for the line beside it.
    for (double at = 0; at < height; at += pitch * pick(random, 0.6, 1.4)) {
        const double deep = width * pick(random, 0.05, 0.6);
        const double from = random() % 2 == 0 ? 0.0 : width - deep;
        const double size = pitch * pick(random, 0.1, 0.5);
        drawn.push_back(isUpright ? rect(from, at, deep, size) : rect(at, from, size, deep));
    }
    const auto lines = chopLines(drawn, area, std::nullopt, chops);
    const Verdict verdict = judge(lines, drawn, area, chops);
    QVERIFY2(verdict.wrong.isEmpty(), qPrintable(verdict.wrong));
    QCOMPARE(verdict.interrupted, 0);
}

// Very many tiny parts, like the dots of a pattern, that lie across the edge or just outside: no
// more work than the same ones just inside, and it can be stopped all the time.
void ReviewChop::specksAcrossTheEdge_data() {
    QTest::addColumn<double>("from");
    QTest::newRow("across") << 1249.9;
    QTest::newRow("outside") << 1250.1;
}

void ReviewChop::specksAcrossTheEdge() {
    QFETCH(double, from);
    const Bounds area{{0, 0}, {2500, 1250}};
    // Returns the longest time between two questions whether to go on, and the whole time.
    const auto measured = [&](double y) {
        Random random(5);
        std::vector<Contour> drawn;
        for (int i = 0; i < 1500; ++i)
            drawn.push_back(rect(pick(random, 1000, 1500), y + pick(random, 0, 0.05), 0.2, 0.2));
        QElapsedTimer clock;
        clock.start();
        qint64 last = 0;
        qint64 longest = 0;
        chopLines(drawn, area, std::nullopt, {1, 0, 200.0}, [&](double) {
            longest = std::max(longest, clock.elapsed() - last);
            last = clock.elapsed();
            return true;
        });
        return std::pair(longest, clock.elapsed());
    };
    const auto inside = measured(1240.0);
    const auto there = measured(from);
    qInfo("%lld ms, longest silence %lld ms; inside %lld ms, %lld ms",
          static_cast<long long>(there.second), static_cast<long long>(there.first),
          static_cast<long long>(inside.second), static_cast<long long>(inside.first));
    QVERIFY(there.second < 4 * inside.second + 200);
    QVERIFY(there.first < 4 * inside.first + 200);
}

// How long one call takes, as the window makes one for each key.
void ReviewChop::time_data() {
    QTest::addColumn<double>("width");
    QTest::addColumn<double>("height");
    QTest::addColumn<int>("columns"); // of parts
    QTest::addColumn<int>("rows");
    QTest::addColumn<int>("corners"); // of each
    QTest::addColumn<int>("lines");
    QTest::addColumn<double>("clearance");
    QTest::newRow("ordinary") << 2500.0 << 1250.0 << 6 << 4 << 60 << 3 << 10.0;
    QTest::newRow("100 + 100") << 2500.0 << 1250.0 << 6 << 4 << 60 << 100 << 10.0;
    QTest::newRow("1000 parts") << 2500.0 << 1250.0 << 40 << 25 << 20 << 3 << 5.0;
    QTest::newRow("60000 corners") << 2500.0 << 1250.0 << 6 << 4 << 2500 << 3 << 10.0;
    // Up to 34 s each when this was written, so only on request.
    if (!qEnvironmentVariableIsSet("REVIEW_SLOW"))
        return;
    QTest::newRow("1000 parts, 100 typed") << 2500.0 << 1250.0 << 40 << 25 << 20 << 3 << 100.0;
    QTest::newRow("300 parts, 1000 typed") << 2500.0 << 1250.0 << 20 << 15 << 20 << 3 << 1000.0;
    QTest::newRow("1000 parts, 1000 typed") << 2500.0 << 1250.0 << 40 << 25 << 20 << 3 << 1000.0;
    QTest::newRow("100 m") << 100000.0 << 100000.0 << 20 << 20 << 60 << 100 << 10.0;
    QTest::newRow("largest") << 1e6 << 1e6 << 20 << 20 << 60 << 100 << 10.0;
    QTest::newRow("largest and narrow, 5") << 10.0 << 1e6 << 1 << 20 << 60 << 5 << 1.0;
    QTest::newRow("long and narrow, 100 + 100") << 100.0 << 6000.0 << 1 << 20 << 60 << 100 << 5.0;
    QTest::newRow("very narrow, 100 + 100") << 10.0 << 100000.0 << 1 << 20 << 60 << 100 << 1.0;
}

void ReviewChop::time() {
    QFETCH(double, width);
    QFETCH(double, height);
    QFETCH(int, columns);
    QFETCH(int, rows);
    QFETCH(int, corners);
    QFETCH(int, lines);
    QFETCH(double, clearance);
    std::vector<Contour> drawn;
    for (int c = 0; c < columns; ++c)
        for (int r = 0; r < rows; ++r) {
            Ring ring;
            const Vec2 middle{width * (c + 0.5) / columns, height * (r + 0.5) / rows};
            const double size = 0.4 * std::min(width / columns, height / rows);
            for (int i = 0; i < corners; ++i) {
                const double a = 2 * std::numbers::pi * i / corners;
                const double s = size * (i % 2 ? 0.97 : 1.0);
                ring.push_back({middle.x + s * std::cos(a), middle.y + s * std::sin(a)});
            }
            drawn.push_back(polyline(ring, true));
        }
    const hobel::test::PeakFromNow before;
    QElapsedTimer clock;
    clock.start();
    const auto result =
        chopLines(drawn, {{0, 0}, {width, height}}, std::nullopt, {lines, lines, clearance});
    qInfo("%lld ms, %lld MiB more, %d interrupted", static_cast<long long>(clock.elapsed()),
          static_cast<long long>(hobel::test::peakMemory() - before),
          int(std::ranges::count_if(result, &ChopLine::isInterrupted)));
}

HOBEL_PARTS_TEST_MAIN(ReviewChop)
#include "review_chop.moc"
