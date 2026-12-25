// SPDX-License-Identifier: EUPL-1.2
#include "geom/chop.h"

#include "geom/overlap.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <numeric>
#include <queue>
#include <utility>

// How it works. Two parts that are nearer to each other than twice the clearance let no line
// through between them. A line that has every other part wholly on one of its sides, and runs in
// the middle between the two sides, is therefore never nearer than the clearance to any of them.
// So a search on a grid only decides which parts are on which side, and which ones are crossed. The
// middle is then found to the last digit, and what is too near to a crossed part is taken out.

namespace hobel::geom {
namespace {

using detail::BoxTree;
using detail::grown;

constexpr double kInfinity = std::numeric_limits<double>::infinity();
constexpr int kNone = -1;

// What a way costs per millimetre: 1, and more
constexpr double kAside = 8.0;  // a whole share away from its place, growing with the square,
constexpr double kClosed = 3.0; // through a part, or between two that are too near to each other.

// What an interruption costs besides, in heights of the area: more than nearly every way around.
constexpr double kInterrupted = 3.0;

// How far a straight piece may be off the middle, as a share of the room on each side, and where
// only one side is near.
constexpr double kOffMiddle = 0.3;
constexpr double kOffPlace = 0.5;

// And how far when it only saves places that hardly matter.
constexpr double kHardlyOff = 0.02;

// How near a line comes to parts that are on one side of it only, in clearances.
constexpr double kBesideOne = 2.0;

Vec2 swapped(Vec2 p) {
    return {p.y, p.x};
}

Bounds swapped(const Bounds& box) {
    return {swapped(box.min), swapped(box.max)};
}

Vec2 nearestOn(Vec2 a, Vec2 b, Vec2 p) {
    const Vec2 along = b - a;
    const double square = dot(along, along);
    const double t = square > 0.0 ? std::clamp(dot(p - a, along) / square, 0.0, 1.0) : 0.0;
    return a + along * t;
}

double distanceToLine(Vec2 a, Vec2 b, Vec2 p) {
    return distance(nearestOn(a, b, p), p);
}

void addPoints(const Segment& segment, std::vector<Vec2>& to) {
    double pieces = 1.0;
    if (segment.kind() == Segment::Kind::Arc) {
        const double rise = std::min(tol::kCurve / segment.radius(), 1.0);
        pieces = std::abs(segment.sweep()) / (2.0 * std::acos(1.0 - rise));
    } else if (segment.kind() == Segment::Kind::Cubic) {
        const Vec2 first = segment.start() - segment.control1() * 2.0 + segment.control2();
        const Vec2 second = segment.control1() - segment.control2() * 2.0 + segment.end();
        pieces = std::sqrt(0.75 * std::max(length(first), length(second)) / tol::kCurve);
    }
    const auto count = std::size_t(std::clamp(std::ceil(pieces), 1.0, 1e5));
    for (std::size_t i = 0; i < count; ++i)
        to.push_back(segment.pointAt(double(i) / double(count)));
}

std::vector<Vec2> flattened(const Contour& contour) {
    std::vector<Vec2> points;
    for (const Segment& segment : contour.segments())
        addPoints(segment, points);
    if (!contour.closed() && !contour.segments().empty())
        points.push_back(contour.segments().back().end());
    return points;
}

std::vector<Bounds> edgeBoxes(const std::vector<Vec2>& points) {
    std::vector<Bounds> boxes(points.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        boxes[i].include(points[i]);
        boxes[i].include(points[(i + 1) % points.size()]);
    }
    return boxes;
}

struct Part {
    explicit Part(std::vector<Vec2> outline)
        : points(std::move(outline)), edges(edgeBoxes(points)) {
        for (const Vec2 p : points)
            box.include(p);
    }

    Vec2 from(std::size_t edge) const { return points[edge]; }
    Vec2 to(std::size_t edge) const { return points[edge + 1 < points.size() ? edge + 1 : 0]; }

    // An outline that crosses itself has everything inside that it goes around.
    bool contains(Vec2 p) const {
        int turns = 0;
        edges.at({p, {std::max(p.x, box.max.x), p.y}}, [&](std::size_t i) {
            const Vec2 a = from(i);
            const Vec2 b = to(i);
            if ((a.y > p.y) != (b.y > p.y) && a.x + (b.x - a.x) * ((p.y - a.y) / (b.y - a.y)) > p.x)
                turns += b.y > a.y ? 1 : -1;
            return true;
        });
        return turns != 0;
    }

    // The distance to the outline, or `least` if that is smaller.
    double distanceTo(Vec2 p, double least) const {
        edges.nearest(
            p, [&] { return least; },
            [&](std::size_t i) { least = std::min(least, distanceToLine(from(i), to(i), p)); });
        return least;
    }

    std::vector<Vec2> points;
    Bounds box;
    BoxTree edges;
};

BoxTree boxesOf(const std::vector<Part>& parts) {
    std::vector<Bounds> boxes;
    boxes.reserve(parts.size());
    for (const Part& part : parts)
        boxes.push_back(part.box);
    return BoxTree(std::move(boxes));
}

std::vector<Part> outermost(const std::vector<Contour>& drawn, const Bounds& near) {
    std::vector<Part> all;
    for (const Contour& contour : drawn) {
        if (!contour.closed() || !detail::touch(contour.bounds(), near))
            continue;
        all.emplace_back(flattened(contour));
    }
    std::ranges::stable_sort(all, std::greater{},
                             [](const Part& part) { return part.box.width() * part.box.height(); });
    const BoxTree boxes = boxesOf(all);
    std::vector<bool> isInner(all.size(), false);
    for (std::size_t i = 0; i < all.size(); ++i)
        boxes.at({all[i].points.front(), all[i].points.front()}, [&](std::size_t outer) {
            if (outer < i && !isInner[outer])
                isInner[i] = std::ranges::all_of(all[i].points,
                                                 [&](Vec2 p) { return all[outer].contains(p); });
            return !isInner[i];
        });
    std::vector<Part> parts;
    for (std::size_t i = 0; i < all.size(); ++i)
        if (!isInner[i])
            parts.push_back(std::move(all[i]));
    return parts;
}

struct Closest {
    double distance = kInfinity;
    Vec2 a;
    Vec2 b;
};

// Where two parts are nearest to each other, if that is nearer than `limit`.
Closest closest(const Part& a, const Part& b, double limit) {
    // With a good guess to begin with most edges need no look.
    const Vec2 guess = *std::ranges::min_element(
        a.points, {}, [&](Vec2 p) { return detail::distanceTo(b.box, p); });
    Closest best{std::min(limit, b.distanceTo(guess, limit) + tol::kSamePoint), {}, {}};
    const auto measure = [&](Vec2 p, Vec2 from, Vec2 to, bool isOfA) {
        const Vec2 q = nearestOn(from, to, p);
        if (const double d = distance(p, q); d < best.distance)
            best = isOfA ? Closest{d, p, q} : Closest{d, q, p};
    };
    for (std::size_t i = 0; i < a.points.size() && best.distance > 0.0; ++i) {
        const Vec2 p = a.from(i);
        const Vec2 q = a.to(i);
        b.edges.at(grown(a.edges.box(i), best.distance), [&](std::size_t k) {
            const Vec2 r = b.from(k);
            const Vec2 s = b.to(k);
            const double side1 = cross(q - p, r - p);
            const double side2 = cross(q - p, s - p);
            const double side3 = cross(s - r, p - r);
            const double side4 = cross(s - r, q - r);
            if ((side1 > 0.0) != (side2 > 0.0) && (side3 > 0.0) != (side4 > 0.0)) {
                const Vec2 meet = p + (q - p) * (side3 / (side3 - side4));
                best = {0.0, meet, meet};
                return false;
            }
            measure(p, r, s, true);
            measure(q, r, s, true);
            measure(r, p, q, false);
            measure(s, p, q, false);
            return true;
        });
    }
    return best;
}

class Sets {
public:
    explicit Sets(std::size_t count) : m_parent(count) {
        std::iota(m_parent.begin(), m_parent.end(), 0);
    }
    int of(int i) {
        while (m_parent[std::size_t(i)] != i)
            i = m_parent[std::size_t(i)] = m_parent[std::size_t(m_parent[std::size_t(i)])];
        return i;
    }
    void join(int a, int b) {
        m_parent[std::size_t(std::max(of(a), of(b)))] = std::min(of(a), of(b));
    }

private:
    std::vector<int> m_parent;
};

struct Span {
    double from;
    double to;
};

// Where the way from `a` to `b` is nearer than `reach` to the line from `p` to `q`, as shares of
// the way. All those places lie together, because a line with a round border is convex.
std::optional<Span> tooNear(Vec2 a, Vec2 b, Vec2 p, Vec2 q, double reach) {
    Span all{kInfinity, -kInfinity};
    const auto add = [&](double from, double to) {
        from = std::max(from, 0.0);
        to = std::min(to, 1.0);
        if (from < to)
            all = {std::min(all.from, from), std::max(all.to, to)};
    };
    const Vec2 way = b - a;
    const double square = dot(way, way);
    for (const Vec2 centre : {p, q}) {
        const double middle = dot(centre - a, way) / square;
        const double aside = distance(a + way * middle, centre);
        if (aside < reach) {
            const double half = std::sqrt((reach - aside) * (reach + aside) / square);
            add(middle - half, middle + half);
        }
    }
    if (const double size = distance(p, q); size > 0.0) {
        const Vec2 along = (q - p) / size;
        double from = 0.0;
        double to = 1.0;
        // Keeps the shares t with low < start + t * rate < high.
        const auto keep = [&](double start, double rate, double low, double high) {
            if (rate == 0.0) {
                if (start <= low || start >= high)
                    to = from;
                return;
            }
            const double one = (low - start) / rate;
            const double two = (high - start) / rate;
            from = std::max(from, std::min(one, two));
            to = std::min(to, std::max(one, two));
        };
        keep(cross(along, a - p), cross(along, way), -reach, reach);
        keep(dot(along, a - p), dot(along, way), 0.0, size);
        add(from, to);
    }
    if (all.from < all.to)
        return all;
    return std::nullopt;
}

// Where the way from `a` to `b` is inside the box, not only at its edge.
std::optional<Span> inside(const Bounds& box, Vec2 a, Vec2 b) {
    Span span{0.0, 1.0};
    const auto cut = [&](double from, double to, double low, double high) {
        if (from == to) {
            if (from <= low || from >= high)
                span.to = span.from;
            return;
        }
        const double one = (low - from) / (to - from);
        const double two = (high - from) / (to - from);
        span = {std::max(span.from, std::min(one, two)), std::min(span.to, std::max(one, two))};
    };
    cut(a.x, b.x, box.min.x, box.max.x);
    cut(a.y, b.y, box.min.y, box.max.y);
    if (span.from < span.to)
        return span;
    return std::nullopt;
}

bool isFreeOf(const std::vector<Contour>& drawn, const Bounds& box) {
    // What only touches the edge is not in it, also where rounding moved it.
    const Bounds inner = grown(box, -tol::kCurve);
    if (inner.width() <= 0.0 || inner.height() <= 0.0)
        return false;
    return std::ranges::none_of(drawn, [&](const Contour& contour) {
        if (!detail::touch(contour.bounds(), inner))
            return false;
        std::vector<Vec2> points = flattened(contour);
        for (std::size_t i = 0; i + 1 < points.size(); ++i)
            if (inside(inner, points[i], points[i + 1]))
                return true;
        return contour.closed() && (inside(inner, points.back(), points.front()) ||
                                    Part(std::move(points)).contains((box.min + box.max) * 0.5));
    });
}

struct Node {
    int column = 0;
    int row = 0;
    friend bool operator==(Node, Node) = default;
    friend Node operator+(Node a, Node b) { return {a.column + b.column, a.row + b.row}; }
    friend Node operator-(Node a, Node b) { return {a.column - b.column, a.row - b.row}; }
};

enum class Side : std::uint8_t { Left, Right, Crossed };

// Upright lines only. For level ones everything is swapped.
class Chopper {
public:
    // `goesOn` gets how far everything is, and false from it stops the work.
    Chopper(const std::vector<Part>& parts, const Bounds& area, const std::optional<Bounds>& kept,
            int count, double clearance, const std::function<bool(double)>& goesOn)
        : m_goesOn(goesOn), m_parts(parts), m_boxes(boxesOf(parts)), m_area(area), m_kept(kept),
          m_count(count), m_clearance(clearance),
          m_reach(std::max(clearance - tol::kSamePoint, 0.5 * tol::kSamePoint)),
          m_cutReach(m_reach + 0.5 * tol::kSamePoint), m_share(area.width() / (count + 1)),
          m_bodies(parts.size()), m_clusters(parts.size()) {
        const double step = std::sqrt(area.width() * area.height() / tol::kChopNodes);
        const auto cells = [](double size, double by) {
            return int(std::clamp(std::ceil(size / by), 8.0, tol::kChopNodes / 8.0));
        };
        m_columns = cells(area.width(), std::min(step, m_share / 8.0));
        // Many lines make the columns narrow, and then there are fewer rows.
        m_rows = std::min(cells(area.height(), step), int(2.0 * tol::kChopNodes / m_columns));
        findInsides();
        findOwners();
    }

    // Nothing if it was stopped.
    std::vector<ChopLine> lines() {
        std::vector<ChopLine> result;
        for (int i = 0; i < m_count && mayGoOn(); ++i) {
            result.push_back(line(i));
            m_done = kPrepared + (1.0 - kPrepared) * (i + 1) / m_count;
        }
        if (m_isStopped)
            result.clear();
        return result;
    }

private:
    static constexpr double kPrepared = 0.2; // the share of the work before the first line

    bool mayGoOn() {
        m_isStopped = m_isStopped || !m_goesOn(m_done);
        return !m_isStopped;
    }

    int nodes() const { return (m_columns + 1) * (m_rows + 1); }
    std::size_t at(Node n) const {
        return std::size_t(n.row) * std::size_t(m_columns + 1) + std::size_t(n.column);
    }
    double columnAt(double column) const {
        return m_area.min.x + m_area.width() * (column / m_columns);
    }
    double rowAt(double row) const { return m_area.min.y + m_area.height() * (row / m_rows); }
    // Exact at the edges of the area.
    Vec2 place(Node n) const {
        return {n.column == m_columns ? m_area.max.x : columnAt(n.column),
                n.row == m_rows ? m_area.max.y : rowAt(n.row)};
    }
    Node nearestNode(Vec2 p) const {
        const auto index = [](double share, int most) {
            return int(std::lround(std::clamp(share, 0.0, 1.0) * most));
        };
        return {index((p.x - m_area.min.x) / m_area.width(), m_columns),
                index((p.y - m_area.min.y) / m_area.height(), m_rows)};
    }

    // Which part each node lies in, from where the outlines cross the rows.
    void findInsides() {
        m_inside.assign(std::size_t(nodes()), kNone);
        const double height = m_area.height() / m_rows;
        const double width = m_area.width() / m_columns;
        for (std::size_t k = 0; k < m_parts.size(); ++k) {
            const Part& part = m_parts[k];
            struct Crossing {
                int row;
                double x;
                int turn;
                auto operator<=>(const Crossing&) const = default;
            };
            std::vector<Crossing> crossings;
            for (std::size_t i = 0; i < part.points.size(); ++i) {
                Vec2 a = part.from(i);
                Vec2 b = part.to(i);
                const int turn = b.y > a.y ? 1 : -1;
                if (a.y > b.y)
                    std::swap(a, b);
                const double first =
                    std::clamp((a.y - m_area.min.y) / height - 1.0, 0.0, 1.0 + m_rows);
                for (int row = int(first); row <= m_rows; ++row) {
                    const double y = place({0, row}).y;
                    if (y >= b.y)
                        break;
                    if (y >= a.y)
                        crossings.push_back(
                            {row, a.x + (b.x - a.x) * ((y - a.y) / (b.y - a.y)), turn});
                }
            }
            std::ranges::sort(crossings);
            int turns = 0; // comes back to 0 at the end of each row
            for (std::size_t i = 0; i + 1 < crossings.size(); ++i) {
                turns += crossings[i].turn;
                if (turns == 0)
                    continue;
                const auto column = [&](double x) {
                    return int(
                        std::clamp(std::ceil((x - m_area.min.x) / width), 0.0, 1.0 + m_columns));
                };
                const int end = column(crossings[i + 1].x);
                for (int c = column(crossings[i].x); c < end; ++c)
                    m_inside[at({c, crossings[i].row})] = int(k);
            }
        }
    }

    // Gives a chain of nodes without a gap to a body, where nobody has them yet.
    void addChain(Vec2 a, Vec2 b, int body) {
        const double steps = std::ceil(std::max(std::abs(b.x - a.x) / (m_area.width() / m_columns),
                                                std::abs(b.y - a.y) / (m_area.height() / m_rows)));
        const auto claim = [&](Node n) {
            if (m_owner[at(n)] == kNone)
                m_owner[at(n)] = body;
        };
        Node last = nearestNode(a);
        claim(last);
        const auto count = int(std::min(steps, double(m_columns + m_rows)));
        for (int i = 1; i <= count; ++i) {
            const Node next = nearestNode(a + (b - a) * (double(i) / count));
            claim({next.column, last.row});
            claim(next);
            last = next;
        }
    }

    // Every node nearer to a part than the clearance belongs to it. Parts that touch or overlap
    // are one body, and bodies that no line can separate are one cluster.
    void findOwners() {
        struct Bar {
            Vec2 a, b;
            int first, second;
        };
        std::vector<Bar> bars;
        const double narrow = std::max(2.0 * m_reach, tol::kSamePoint);
        const double cell = std::hypot(m_area.width() / m_columns,
                                       m_area.height() / m_rows); // from corner to corner
        for (std::size_t i = 0; i < m_parts.size() && mayGoOn(); ++i)
            m_boxes.at(grown(m_parts[i].box, narrow), [&](std::size_t k) {
                if (k <= i)
                    return true;
                // Every node between two parts as near as this belongs to one of them anyway.
                const Bounds& one = m_parts[i].box;
                const Bounds& two = m_parts[k].box;
                const double most =
                    std::hypot(std::max(one.max.x, two.max.x) - std::min(one.min.x, two.min.x),
                               std::max(one.max.y, two.max.y) - std::min(one.min.y, two.min.y));
                if (most < narrow - 2.0 * cell &&
                    !detail::touch(grown(one, tol::kSamePoint), two)) {
                    m_clusters.join(int(i), int(k));
                    return true;
                }
                const Closest gap = closest(m_parts[i], m_parts[k], narrow);
                if (gap.distance < narrow) {
                    m_clusters.join(int(i), int(k));
                    if (gap.distance < tol::kSamePoint)
                        m_bodies.join(int(i), int(k));
                    bars.push_back({gap.a, gap.b, int(i), int(k)});
                }
                return true;
            });

        m_owner.assign(std::size_t(nodes()), kNone);
        for (int row = 0; row <= m_rows && mayGoOn(); ++row)
            for (int column = 0; column <= m_columns; ++column) {
                const std::size_t n = at({column, row});
                int owner = m_inside[n];
                if (owner == kNone) {
                    double least = m_reach;
                    const Vec2 p = place({column, row});
                    m_boxes.nearest(
                        p, [&] { return least; },
                        [&](std::size_t k) {
                            if (const double d = m_parts[k].distanceTo(p, least); d < least) {
                                least = d;
                                owner = int(k);
                            }
                        });
                }
                m_owner[n] = owner == kNone ? kNone : m_bodies.of(owner);
            }
        // Two arms of a part that hangs over the edge are on one side of every line, so an end
        // between them is not looked for.
        for (const int row : {0, m_rows}) {
            std::vector<int> last(m_parts.size(), kNone);
            for (int column = 0; column <= m_columns; ++column) {
                const int owner = m_owner[at({column, row})];
                if (owner == kNone)
                    continue;
                int& before = last[std::size_t(owner)];
                for (int c = before == kNone ? column : before + 1; c < column; ++c)
                    if (int& between = m_owner[at({c, row})]; between == kNone)
                        between = owner;
                before = column;
            }
        }
        // So that nothing slips through between the nodes.
        for (const Bar& bar : bars) {
            const Vec2 middle = midpoint(bar.a, bar.b);
            addChain(bar.a, middle, m_bodies.of(bar.first));
            addChain(middle, bar.b, m_bodies.of(bar.second));
        }
        for (std::size_t k = 0; k < m_parts.size(); ++k)
            for (std::size_t i = 0; i < m_parts[k].points.size(); ++i)
                if (detail::touch(m_parts[k].edges.box(i), m_area))
                    addChain(m_parts[k].from(i), m_parts[k].to(i), m_bodies.of(int(k)));
    }

    // Whether a part is in the way between two neighbouring nodes, or a gap that is too narrow.
    bool isClosed(Node a, Node b) {
        const int first = m_owner[at(a)];
        const int second = m_owner[at(b)];
        return first != kNone && second != kNone && m_clusters.of(first) == m_clusters.of(second);
    }

    // The two nodes that a step from one cell to a neighbour goes between. A cell has the number
    // of its lower left node.
    static std::pair<Node, Node> gate(Node cell, Node step) {
        const Node corner = cell + Node{std::max(step.column, 0), std::max(step.row, 0)};
        return {corner, corner + (step.column != 0 ? Node{0, 1} : Node{1, 0})};
    }

    // The cheapest way from below to above through the cells of the share, as the gates it takes.
    std::vector<std::pair<Node, Node>> cheapestWay(double home) {
        const int width = m_last - m_first;
        const auto index = [&](Node cell) {
            return std::size_t(cell.row) * std::size_t(width) + std::size_t(cell.column - m_first);
        };
        const double stepX = m_area.width() / m_columns;
        const double stepY = m_area.height() / m_rows;
        struct Step {
            Node by;
            Node half; // of a slanting step: where it goes first
        };
        static constexpr std::array<Step, 12> kSteps{{{{0, 1}, {}},
                                                      {{1, 0}, {}},
                                                      {{-1, 0}, {}},
                                                      {{0, -1}, {}},
                                                      {{1, 1}, {1, 0}},
                                                      {{1, 1}, {0, 1}},
                                                      {{-1, 1}, {-1, 0}},
                                                      {{-1, 1}, {0, 1}},
                                                      {{1, -1}, {1, 0}},
                                                      {{1, -1}, {0, -1}},
                                                      {{-1, -1}, {-1, 0}},
                                                      {{-1, -1}, {0, -1}}}};
        constexpr std::uint8_t kStart = 255;
        constexpr std::uint8_t kWasClosed = 128; // the place before was reached by a closed gate
        const double interruption = kInterrupted * m_area.height();
        // Twice for each cell: reached by an open gate, and by one that something is in the way of.
        // Going from an open one to a closed one is an interruption.
        const std::size_t cells = std::size_t(width) * std::size_t(m_rows);
        std::vector<double> costs(2 * cells, kInfinity);
        std::vector<std::uint8_t> steps(costs.size(), kStart);
        // First goes what can be cheapest in the end: with the height that is still to climb.
        const auto ahead = [&](std::size_t i) {
            return stepY * double(m_rows - 1 - int(i % cells / std::size_t(width)));
        };
        using Entry = std::pair<double, std::size_t>;
        std::priority_queue<Entry, std::vector<Entry>, std::greater<>> open;
        const auto offer = [&](Node cell, bool closed, double cost, std::uint8_t step) {
            const std::size_t i = index(cell) + (closed ? cells : 0);
            if (cost < costs[i]) {
                costs[i] = cost;
                steps[i] = step;
                open.emplace(cost + ahead(i), i);
            }
        };
        // Goes through a gate: adds what that costs, and changes whether the last one was closed.
        const auto pass = [&](Node cell, Node step, bool& wasClosed, double& cost) {
            const auto [a, b] = gate(cell, step);
            const bool isNow = isClosed(a, b);
            if (isNow)
                cost += kClosed * (step.column != 0 ? stepX : stepY);
            if (isNow && !wasClosed)
                cost += interruption;
            wasClosed = isNow;
        };
        // A line that begins or ends away from its place costs as if it went there along the edge,
        // or a way around at the side of the area would look no longer than a straight one.
        const auto alongEdge = [&](int column) {
            const double way = std::abs(columnAt(column + 0.5) - home);
            const double aside = way / m_share;
            return way * (1.0 + kAside * aside * aside / 3.0);
        };
        for (int column = m_first; column < m_last; ++column) {
            bool closed = false;
            double cost = alongEdge(column);
            pass({column, -1}, {0, 1}, closed, cost);
            offer({column, 0}, closed, cost, kStart);
        }

        double best = kInfinity;
        Node cell{m_first, 0};
        bool isLastClosed = costs[index(cell)] == kInfinity;
        std::size_t looks = 0;
        while (!open.empty()) {
            const auto [least, i] = open.top();
            open.pop();
            if (least >= best || (++looks % 4096 == 0 && !mayGoOn()))
                break;
            const double cost = costs[i];
            if (least > cost + ahead(i))
                continue;
            const bool wasClosed = i >= cells;
            const Node here{int(i % cells % std::size_t(width)) + m_first,
                            int(i % cells / std::size_t(width))};
            if (here.row == m_rows - 1) {
                bool closed = wasClosed;
                double all = cost + alongEdge(here.column);
                pass(here, {0, 1}, closed, all);
                if (all < best) {
                    best = all;
                    cell = here;
                    isLastClosed = wasClosed;
                }
            }
            for (std::size_t s = 0; s < kSteps.size(); ++s) {
                const auto [by, half] = kSteps[s];
                const Node next = here + by;
                if (next.column < m_first || next.column >= m_last || next.row < 0 ||
                    next.row >= m_rows)
                    continue;
                const double aside = (columnAt(next.column + 0.5) - home) / m_share;
                const double way = std::hypot(by.column * stepX, by.row * stepY);
                bool closed = wasClosed;
                double all = cost + way * (1.0 + kAside * aside * aside);
                if (half != Node{})
                    pass(here, half, closed, all);
                pass(here + half, by - half, closed, all);
                offer(next, closed, all, std::uint8_t(s | (wasClosed ? kWasClosed : 0)));
            }
        }

        std::vector<std::pair<Node, Node>> gates{gate(cell, {0, 1})};
        for (std::uint8_t step = 0;
             (step = steps[index(cell) + (isLastClosed ? cells : 0)]) != kStart;) {
            isLastClosed = (step & kWasClosed) != 0;
            const auto [by, half] = kSteps[step & ~unsigned(kWasClosed)];
            const Node before = cell - by;
            if (half == Node{}) {
                gates.push_back(gate(before, by));
            } else {
                gates.push_back(gate(before + half, by - half));
                gates.push_back(gate(before, half));
            }
            cell = before;
        }
        gates.push_back(gate({cell.column, -1}, {0, 1}));
        return gates;
    }

    // Everything in the share that hangs together with `from`, without passing a closed gate.
    template <typename MayPass> std::vector<bool> spread(int fromColumn, MayPass mayPass) const {
        std::vector<bool> isReached(std::size_t(nodes()), false);
        std::vector<Node> open;
        const auto add = [&](Node n) {
            if (!isReached[at(n)]) {
                isReached[at(n)] = true;
                open.push_back(n);
            }
        };
        for (int row = 0; row <= m_rows; ++row)
            add({fromColumn, row});
        while (!open.empty()) {
            const Node n = open.back();
            open.pop_back();
            for (const Node by : {Node{1, 0}, Node{-1, 0}, Node{0, 1}, Node{0, -1}}) {
                const Node next = n + by;
                if (next.column >= m_first && next.column <= m_last && next.row >= 0 &&
                    next.row <= m_rows && mayPass(n, next))
                    add(next);
            }
        }
        return isReached;
    }

    void chooseSides(double home) {
        const auto gates = cheapestWay(home);
        std::vector<bool> closedRight(std::size_t(nodes()), false);
        std::vector<bool> closedUp(std::size_t(nodes()), false);
        std::vector<bool> isCrossed(m_parts.size(), false);
        for (const auto& [a, b] : gates) {
            (a.row == b.row ? closedRight : closedUp)[at(a)] = true;
            if (const int owner = m_owner[at(a)]; owner != kNone && owner == m_owner[at(b)])
                isCrossed[std::size_t(owner)] = true;
        }
        const std::vector<bool> isLeft = spread(m_first, [&](Node a, Node b) {
            const Node low{std::min(a.column, b.column), std::min(a.row, b.row)};
            return !(a.row == b.row ? closedRight : closedUp)[at(low)];
        });
        std::vector<int> votes(m_parts.size(), 0);
        for (int row = 0; row <= m_rows; ++row)
            for (int column = m_first; column <= m_last; ++column)
                if (const int owner = m_owner[at({column, row})]; owner != kNone)
                    votes[std::size_t(owner)] += isLeft[at({column, row})] ? 1 : -1;
        m_sides.resize(m_parts.size());
        for (std::size_t k = 0; k < m_parts.size(); ++k) {
            const auto body = std::size_t(m_bodies.of(int(k)));
            const Bounds& box = m_parts[body].box;
            const bool isOnLeft =
                votes[body] != 0 ? votes[body] > 0 : midpoint(box.min, box.max).x < home;
            m_sides[k] = isCrossed[body] ? Side::Crossed : isOnLeft ? Side::Left : Side::Right;
        }
    }

    // What is further away than half a share does not matter.
    double most() const { return std::max(0.5 * m_share, 2.0 * m_clearance); }

    // The distance to what is on one side, up to a limit.
    double distanceTo(Side side, Vec2 p) const { return distanceTo(side, p, most()); }
    double distanceTo(Side side, Vec2 p, double least) const {
        m_boxes.nearest(
            p, [&] { return least; },
            [&](std::size_t k) {
                if (m_sides[k] == side)
                    least = m_parts[k].distanceTo(p, least);
            });
        return least;
    }

    struct Verdict {
        bool isLeft = false;
        double margin = 0.0; // so far around everything belongs to the same side
    };

    // In a gap the nearer side counts, and always beside a part. Where only one side is near, there
    // is no gap to be in the middle of, and the line stays at its place.
    Verdict judged(Vec2 p, double home) const {
        const double left = distanceTo(Side::Left, p, 2.0 * most());
        const double right = distanceTo(Side::Right, p, 2.0 * most());
        const double near = std::min(left, right);
        const double far = std::max(left, right);
        // The grid does not see what is less than a cell away.
        const double cell = std::max(m_area.width() / m_columns, m_area.height() / m_rows);
        const double beside = std::min(std::max(kBesideOne * m_clearance, cell), most());
        if (near < beside)
            return {left != right ? left < right : p.x < home,
                    std::min(beside - near, 0.5 * (far - near))};
        // From one to the other step by step, or the line would jump where a gap ends.
        const double middle = right - left;
        const double place = home - p.x;
        const double stretch = 1.5 * most();
        const double share = std::clamp((2.0 * most() - far) / stretch, 0.0, 1.0);
        const double both = share * middle + (1.0 - share) * place;
        // On a way d the middle changes by 2 d at most, the place by d and the share by d in a
        // stretch. For no more than half of most() that makes less than this for each millimetre.
        const double change = 3.0 + std::abs(middle - place) / stretch;
        return {both > 0.0, std::min({near - beside, 0.5 * most(), std::abs(both) / change})};
    }
    bool belongsLeft(Vec2 p, double home) const { return judged(p, home).isLeft; }

    // Between a place that belongs to the left and one that belongs to the right.
    Vec2 border(Vec2 left, Vec2 right, double home) const {
        for (int i = 0; i < 60 && distance(left, right) > 1e-3 * tol::kSamePoint; ++i) {
            const Vec2 middle = midpoint(left, right);
            if (middle == left || middle == right)
                break;
            (belongsLeft(middle, home) ? left : right) = middle;
        }
        return midpoint(left, right);
    }

    std::vector<Vec2> middleLine(double home) {
        std::vector<bool> isLeft(std::size_t(nodes()), false);
        const double step = m_area.width() / m_columns;
        for (int row = 0; row <= m_rows && mayGoOn(); ++row) {
            Verdict last;
            int known = m_first; // the last verdict holds up to here
            for (int column = m_first; column <= m_last; ++column) {
                const Node n{column, row};
                const int inside = m_inside[at(n)];
                if (column == m_first || column == m_last) {
                    isLeft[at(n)] = column == m_first;
                } else if (inside != kNone && m_sides[std::size_t(inside)] != Side::Crossed) {
                    isLeft[at(n)] = m_sides[std::size_t(inside)] == Side::Left;
                } else {
                    if (column >= known) {
                        last = judged(place(n), home);
                        known = column + 1 + int(0.99 * last.margin / step);
                    }
                    isLeft[at(n)] = last.isLeft;
                }
            }
        }
        if (m_isStopped)
            return {};
        // Without the islands of one side in the other there is one border, from below to above.
        const std::vector<bool> fromLeft =
            spread(m_first, [&](Node, Node to) { return isLeft[at(to)]; });
        const std::vector<bool> fromRight =
            spread(m_last, [&](Node, Node to) { return !fromLeft[at(to)]; });

        Node left{m_last - 1, 0};
        while (fromRight[at(left)])
            --left.column;
        Node right = left + Node{1, 0};
        std::vector<Vec2> line;
        for (int i = 0; i < 4 * nodes(); ++i) {
            line.push_back(border(place(left), place(right), home));
            const Node across = right - left;
            const Node ahead{-across.row, across.column};
            const Node nextLeft = left + ahead;
            const Node nextRight = right + ahead;
            if (nextLeft.row > m_rows || nextRight.row > m_rows)
                break;
            if (fromRight[at(nextLeft)]) {
                right = nextLeft;
            } else if (!fromRight[at(nextRight)]) {
                left = nextRight;
            } else {
                left = nextLeft;
                right = nextRight;
            }
        }
        return line;
    }

    // Where the way is too near to a part, in order and without overlaps. With `isAny` only one.
    std::vector<Span> blocked(Vec2 a, Vec2 b, double reach, bool isAny = false) const {
        std::vector<Span> spans;
        Bounds way;
        way.include(a);
        way.include(b);
        if (a == b)
            return spans;
        way = grown(way, reach);
        m_boxes.at(way, [&](std::size_t k) {
            m_parts[k].edges.at(way, [&](std::size_t i) {
                if (const auto span = tooNear(a, b, m_parts[k].from(i), m_parts[k].to(i), reach))
                    spans.push_back(*span);
                return !isAny || spans.empty();
            });
            return !isAny || spans.empty();
        });
        std::ranges::sort(spans, {}, &Span::from);
        std::vector<Span> merged;
        for (const Span& span : spans)
            if (!merged.empty() && span.from <= merged.back().to)
                merged.back().to = std::max(merged.back().to, span.to);
            else
                merged.push_back(span);
        return merged;
    }

    bool isInPart(Vec2 p) const {
        bool isInside = false;
        m_boxes.at({p, p}, [&](std::size_t k) {
            isInside = m_parts[k].contains(p);
            return !isInside;
        });
        return isInside;
    }

    // The share of the way that lies in the rectangle to keep.
    std::optional<Span> inKept(Vec2 a, Vec2 b) const {
        return m_kept ? inside(*m_kept, a, b) : std::nullopt;
    }

    // Between two places of the middle line it can bend, and be nearer to a part on the straight
    // way than on its own. Adds places until that no longer matters.
    void addBetween(Vec2 a, Vec2 b, double home, std::vector<Vec2>& to) const {
        const double size = distance(a, b);
        if (size > tol::kCurve) {
            const std::vector<Span> spans = blocked(a, b, m_cutReach);
            if (!spans.empty() && spans.front().from > 0.0 && spans.back().to < 1.0) {
                const Vec2 middle = midpoint(a, b);
                const Vec2 aside = perpendicular(b - a) * 0.5;
                if (belongsLeft(middle + aside, home) && !belongsLeft(middle - aside, home)) {
                    const Vec2 between = border(middle + aside, middle - aside, home);
                    addBetween(a, between, home, to);
                    addBetween(between, b, home, to);
                    return;
                }
            }
        }
        to.push_back(b);
    }

    // A place where a straight piece may begin or end.
    struct Stop {
        Vec2 at;
        bool isOnLine = true; // and not only near it
        double room = 0.0;    // on the line: to the nearer side
        double leeway = 0.0;  // and how far a straight piece may be off
        double off = 0.0;     // near it: how far off the middle, as a share of what is allowed
    };

    Stop onLine(Vec2 p) const {
        const double left = distanceTo(Side::Left, p);
        const double right = distanceTo(Side::Right, p);
        const double room = std::max(std::min(left, right), tol::kSamePoint);
        const bool isGap = std::max(left, right) < most();
        return {p, true, room, room * (isGap ? kOffMiddle : kOffPlace), 0.0};
    }

    // The places that the line needs, without those that lie straight between others, and some
    // more: where a straight stretch would get to if it went on. Beside a corner that is only just
    // far enough away nothing but the stretch itself leads past it.
    std::vector<Stop> stopsOf(const std::vector<Vec2>& line) const {
        std::vector<Stop> all;
        for (const Vec2 p : line)
            all.push_back(onLine(p));
        std::vector<std::size_t> kept{0};
        for (std::size_t i = 0; i + 1 < line.size(); i = kept.back()) {
            const auto isStraight = [&](std::size_t to) {
                for (std::size_t k = i + 1; k < to; ++k)
                    if (distanceToLine(line[i], line[to], line[k]) > kHardlyOff * all[k].room)
                        return false;
                return isClear(line[i], line[to]);
            };
            std::size_t next = i + 1;
            while (next + 1 < line.size() && isStraight(next + 1))
                ++next;
            kept.push_back(next);
        }

        std::vector<double> along{0.0}; // from the beginning
        for (std::size_t i = 1; i < kept.size(); ++i)
            along.push_back(along.back() + distance(line[kept[i - 1]], line[kept[i]]));
        std::vector<std::pair<double, Stop>> stops;
        for (std::size_t i = 0; i < kept.size(); ++i) {
            stops.emplace_back(along[i], all[kept[i]]);
        }
        // How far a place beside piece `i` is off the middle. No place is allowed that is further
        // from the line than this many pieces of it.
        const auto offMiddle = [&](Vec2 p, std::size_t i) {
            constexpr std::size_t kNear = 40;
            double least = kOffPlace * most();
            std::optional<Vec2> nearest;
            for (std::size_t k = i > kNear ? i - kNear : 1; k < std::min(kept.size(), i + kNear);
                 ++k) {
                const Vec2 q = nearestOn(line[kept[k - 1]], line[kept[k]], p);
                if (const double d = distance(p, q); d < least) {
                    least = d;
                    nearest = q;
                }
            }
            return nearest ? least / onLine(*nearest).leeway : kInfinity;
        };
        const Bounds space = shareOfLine();
        for (std::size_t i = 1; i < kept.size(); ++i) {
            const Vec2 a = line[kept[i - 1]];
            const Vec2 b = line[kept[i]];
            const double size = distance(a, b);
            if (size < m_clearance || size < tol::kShortestChop)
                continue;
            for (const double share : {0.25, 0.5, 1.0, 2.0, 4.0}) {
                const auto add = [&](Vec2 from, Vec2 by, double where, double room) {
                    const Vec2 p = from + by * (share * room / size);
                    if (where <= 0.0 || where >= along.back() || p.x < space.min.x ||
                        p.x > space.max.x || p.y < space.min.y || p.y > space.max.y)
                        return;
                    if (const double off = offMiddle(p, i); off <= 1.0)
                        stops.emplace_back(where, Stop{p, false, 0.0, 0.0, off});
                };
                const double before = stops[i - 1].second.room;
                const double behind = stops[i].second.room;
                add(a, a - b, along[i - 1] - share * before, before);
                add(b, b - a, along[i] + share * behind, behind);
            }
        }
        std::ranges::stable_sort(stops, {}, &std::pair<double, Stop>::first);
        std::vector<Stop> result;
        for (const auto& [where, stop] : stops)
            result.push_back(stop);
        return result;
    }

    // The part of the area that the line at work stays in.
    Bounds shareOfLine() const { return {place({m_first, 0}), place({m_last, m_rows})}; }

    bool isClear(Vec2 a, Vec2 b) const {
        return blocked(a, b, m_reach, true).empty() && !inKept(a, b);
    }

    // The fewest straight pieces that keep their distance, weighed against how far they leave the
    // middle. An end at the edge of the area may move along it, so that the line goes straight on.
    std::vector<Vec2> straightened(const std::vector<Vec2>& line) {
        const std::vector<Stop> stops = stopsOf(line);
        const std::size_t count = stops.size();
        const std::size_t last = count - 1;
        const auto isAtEdge = [&](Vec2 p) { return p.y == m_area.min.y || p.y == m_area.max.y; };
        const bool canStartMove = isAtEdge(line.front());
        const bool canEndMove = isAtEdge(line.back());
        // How far off the middle it is, as a share of what is allowed; more than 1 if too far.
        const auto offMiddle = [&](Vec2 a, Vec2 b, std::size_t from, std::size_t to) {
            double off = std::max(stops[from].off, stops[to].off);
            for (std::size_t k = from; k <= to && off <= 1.0; ++k)
                if (stops[k].isOnLine)
                    off = std::max(off, distanceToLine(a, b, stops[k].at) / stops[k].leeway);
            return off;
        };

        struct Best {
            double cost = kInfinity;
            std::size_t before = 0;
            Vec2 from; // where the piece to here begins and ends, as an end may have moved
            Vec2 to;
        };
        std::vector<Best> best(count);
        best[0].cost = 0.0;
        for (std::size_t i = 0; i < last; ++i) {
            if (!mayGoOn())
                return {};
            if (best[i].cost == kInfinity)
                continue;
            int misses = 0;
            bool isNext = stops[i].isOnLine;
            for (std::size_t to = i + 1; to < count && misses < 40; ++to) {
                bool isPossible = false;
                // The next place of the line itself is always possible.
                const bool isSure = isNext && stops[to].isOnLine;
                const auto offer = [&](Vec2 a, Vec2 b) {
                    // Measuring takes the longest, and here it could change nothing.
                    if (best[i].cost + 1.0 >= best[to].cost) {
                        isPossible = true;
                        return;
                    }
                    const double off = offMiddle(a, b, i, to);
                    isPossible = isPossible || off <= 1.0;
                    const double all = best[i].cost + 1.0 + off;
                    if (off <= 1.0 && a != b && all < best[to].cost && isClear(a, b))
                        best[to] = {all, i, a, b};
                };
                const Vec2 a = stops[i].at;
                const Vec2 b = stops[to].at;
                if (isSure && best[i].cost + 1.0 < best[to].cost)
                    best[to] = {best[i].cost + 1.0, i, a, b};
                offer(a, b);
                if (i == 0 && canStartMove)
                    offer({b.x, a.y}, b);
                if (to == last && canEndMove)
                    offer(a, {a.x, b.y});
                if (isSure)
                    isNext = false;
                misses = isPossible ? 0 : misses + 1;
            }
        }
        std::vector<Vec2> result{best[last].to};
        for (std::size_t i = last; i != 0; i = best[i].before)
            result.push_back(best[i].from);
        std::ranges::reverse(result);
        return result;
    }

    ChopLine line(int number) {
        const double home = m_area.min.x + m_share * (number + 1);
        // One number for the end of a share and the beginning of the next one.
        const auto edge = [&](int lines) {
            return int(std::lround((lines + 0.5) / (m_count + 1) * m_columns));
        };
        m_first = number == 0 ? 0 : edge(number);
        m_last = number == m_count - 1 ? m_columns : edge(number + 1);
        chooseSides(home);

        const std::vector<Vec2> rough = m_isStopped ? std::vector<Vec2>{} : middleLine(home);
        if (m_isStopped)
            return {};
        std::vector<Vec2> middle{rough.front()};
        for (std::size_t i = 1; i < rough.size(); ++i)
            addBetween(rough[i - 1], rough[i], home, middle);

        ChopLine result;
        result.isUpright = true;
        std::vector<Vec2> piece;
        const auto finish = [&] {
            double size = 0.0;
            for (std::size_t i = 1; i < piece.size(); ++i)
                size += distance(piece[i - 1], piece[i]);
            if (size >= tol::kShortestChop)
                result.pieces.push_back(straightened(piece));
            piece.clear();
        };
        // An outline is only crossed where the way is too near to it, so what is in a part and
        // what is not needs a look only at the start and behind such places.
        bool isInside = isInPart(middle.front());
        for (std::size_t i = 1; i < middle.size(); ++i) {
            const Vec2 a = middle[i - 1];
            const Vec2 b = middle[i];
            if (a == b)
                continue;
            const auto kept = inKept(a, b);
            const auto add = [&](double from, double to) {
                if (from >= to || isInside)
                    return;
                const Vec2 start = from == 0.0 ? a : a + (b - a) * from;
                const Vec2 end = to == 1.0 ? b : a + (b - a) * to;
                if (piece.empty() || from != 0.0) {
                    finish();
                    piece.push_back(start);
                }
                piece.push_back(end);
                if (to != 1.0)
                    finish();
            };
            const auto addOutsideKept = [&](double from, double to) {
                if (!kept || kept->from >= to || kept->to <= from) {
                    add(from, to);
                    return;
                }
                add(from, std::max(from, kept->from));
                finish();
                add(std::min(to, kept->to), to);
            };
            double from = 0.0;
            for (const Span& span : blocked(a, b, m_cutReach)) {
                addOutsideKept(from, span.from);
                finish();
                result.isInterrupted = true;
                from = span.to;
                if (from < 1.0)
                    isInside = isInPart(a + (b - a) * from);
                else if (i + 1 < middle.size())
                    isInside = isInPart(b);
            }
            addOutsideKept(from, 1.0);
            result.isInterrupted = result.isInterrupted || isInside;
        }
        finish();
        return result;
    }

    const std::function<bool(double)>& m_goesOn;
    double m_done = 0.0;
    bool m_isStopped = false;
    const std::vector<Part>& m_parts;
    BoxTree m_boxes;
    Bounds m_area;
    std::optional<Bounds> m_kept;
    int m_count;
    double m_clearance;
    double m_reach;    // the clearance, less what rounding may take
    double m_cutReach; // where a line is cut off: a little more, so that its end is far enough
    double m_share;
    int m_columns = 0; // of cells; there is one node more
    int m_rows = 0;
    std::vector<int> m_inside; // the part around each node
    std::vector<int> m_owner;  // the body that each node belongs to
    Sets m_bodies;
    Sets m_clusters;

    // For the line at work: the columns of nodes at both ends of its share, and where the parts
    // are.
    int m_first = 0;
    int m_last = 0;
    std::vector<Side> m_sides;
};

} // namespace

std::vector<ChopLine> chopLines(const std::vector<Contour>& drawn, const Bounds& area,
                                const std::optional<Bounds>& kept, const Chops& chops,
                                const std::function<bool(double)>& goesOn) {
    std::vector<ChopLine> result;
    if (area.width() <= tol::kShortestChop || area.height() <= tol::kShortestChop)
        return result;
    const std::vector<Part> parts = outermost(drawn, grown(area, chops.clearance));
    // A line of one direction is as much work as one of the other.
    const double upright = double(chops.upright) / std::max(1, chops.upright + chops.level);
    bool isStopped = !goesOn(0.0);
    const std::function<bool(double)> first = [&](double part) {
        isStopped = isStopped || !goesOn(upright * part);
        return !isStopped;
    };
    const std::function<bool(double)> second = [&](double part) {
        isStopped = isStopped || !goesOn(upright + (1.0 - upright) * part);
        return !isStopped;
    };
    if (chops.upright > 0 && !isStopped)
        result = Chopper(parts, area, kept, chops.upright, chops.clearance, first).lines();
    if (chops.level > 0 && !isStopped) {
        std::vector<Part> turned;
        for (const Part& part : parts) {
            std::vector<Vec2> points;
            for (const Vec2 p : part.points)
                points.push_back(swapped(p));
            turned.emplace_back(std::move(points));
        }
        std::optional<Bounds> turnedKept;
        if (kept)
            turnedKept = swapped(*kept);
        for (ChopLine& line :
             Chopper(turned, swapped(area), turnedKept, chops.level, chops.clearance, second)
                 .lines()) {
            line.isUpright = false;
            for (std::vector<Vec2>& piece : line.pieces)
                for (Vec2& p : piece)
                    p = swapped(p);
            result.push_back(std::move(line));
        }
    }
    if (isStopped)
        result.clear();
    return result;
}

std::size_t openOnesNear(const std::vector<ChopLine>& lines, const std::vector<Contour>& drawn,
                         double clearance) {
    std::vector<std::pair<Vec2, Vec2>> pieces;
    std::vector<Bounds> boxes;
    for (const ChopLine& line : lines)
        for (const std::vector<Vec2>& piece : line.pieces)
            for (std::size_t i = 0; i + 1 < piece.size(); ++i) {
                pieces.emplace_back(piece[i], piece[i + 1]);
                boxes.emplace_back();
                boxes.back().include(piece[i]);
                boxes.back().include(piece[i + 1]);
            }
    const BoxTree tree(std::move(boxes));
    const double reach = std::max(clearance - tol::kSamePoint, tol::kSamePoint);
    return std::size_t(std::ranges::count_if(drawn, [&](const Contour& contour) {
        if (contour.closed())
            return false;
        const std::vector<Vec2> points = flattened(contour);
        bool isNear = false;
        for (std::size_t i = 0; i + 1 < points.size() && !isNear; ++i) {
            Bounds box;
            box.include(points[i]);
            box.include(points[i + 1]);
            tree.at(grown(box, reach), [&](std::size_t k) {
                isNear = tooNear(pieces[k].first, pieces[k].second, points[i], points[i + 1], reach)
                             .has_value();
                return !isNear;
            });
        }
        return isNear;
    }));
}

std::optional<Waste> wasteBeside(const std::vector<Vec2>& line, const Bounds& sheet,
                                 const std::vector<Contour>& drawn) {
    const auto same = [](double a, double b) { return std::abs(a - b) <= tol::kSamePoint; };
    const auto isEdgeX = [&](double x) { return same(x, sheet.min.x) || same(x, sheet.max.x); };
    const auto isEdgeY = [&](double y) { return same(y, sheet.min.y) || same(y, sheet.max.y); };
    Bounds box;
    for (const Vec2 p : line)
        box.include(p);
    if (line.size() == 3) {
        const bool isLevelFirst = line[0].y == line[1].y;
        const Vec2 level = isLevelFirst ? line[0] : line[2];
        const Vec2 upright = isLevelFirst ? line[2] : line[0];
        if (!isEdgeX(level.x) || !isEdgeY(upright.y) || !isFreeOf(drawn, box))
            return std::nullopt;
        return Waste{sheet, box};
    }
    if (line.size() != 2)
        return std::nullopt;
    Bounds one = sheet;
    Bounds two = sheet;
    if (same(box.min.y, sheet.min.y) && same(box.max.y, sheet.max.y) && box.width() == 0.0)
        one.max.x = two.min.x = box.min.x;
    else if (same(box.min.x, sheet.min.x) && same(box.max.x, sheet.max.x) && box.height() == 0.0)
        one.max.y = two.min.y = box.min.y;
    else
        return std::nullopt;
    const bool isOneFree = isFreeOf(drawn, one);
    if (isOneFree == isFreeOf(drawn, two))
        return std::nullopt;
    return Waste{isOneFree ? two : one, std::nullopt};
}

} // namespace hobel::geom
