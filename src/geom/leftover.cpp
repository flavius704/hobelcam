// SPDX-License-Identifier: EUPL-1.2
#include "geom/leftover.h"

#include "geom/compare.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <limits>
#include <map>
#include <utility>

namespace hobel::geom {
namespace {

// Points of which none is nearer to the corner along both axes than another: further out along
// the one, nearer along the other.
class Front {
public:
    bool covers(Vec2 p) const {
        const auto after = m_points.upper_bound(p.x);
        return after != m_points.begin() && std::prev(after)->second <= p.y;
    }
    void add(Vec2 p) {
        if (covers(p))
            return;
        auto at = m_points.lower_bound(p.x);
        while (at != m_points.end() && at->second >= p.y)
            at = m_points.erase(at);
        m_points.emplace_hint(at, p.x, p.y);
    }
    const std::map<double, double>& points() const { return m_points; }

private:
    std::map<double, double> m_points;
};

// One corner of the sheet, from which X and Y are counted inwards.
struct Corner {
    Vec2 at;
    double inX; // 1 or -1
    double inY;

    Vec2 from(Vec2 p) const { return {(p.x - at.x) * inX, (p.y - at.y) * inY}; }
    Vec2 back(Vec2 p) const { return {at.x + p.x * inX, at.y + p.y * inY}; }
};

bool overlap(const Bounds& a, const Bounds& b) {
    return a.min.x < b.max.x && a.max.x > b.min.x && a.min.y < b.max.y && a.max.y > b.min.y;
}

bool contains(const Bounds& outer, const Bounds& inner) {
    return inner.min.x >= outer.min.x && inner.max.x <= outer.max.x && inner.min.y >= outer.min.y &&
           inner.max.y <= outer.max.y;
}

Bounds common(const Bounds& a, const Bounds& b) {
    return {{std::max(a.min.x, b.min.x), std::max(a.min.y, b.min.y)},
            {std::min(a.max.x, b.max.x), std::min(a.max.y, b.max.y)}};
}

// What is smaller need not be halved, and far out cannot be: places are further apart there
// than kSamePoint.
double leastSize(const Bounds& box) {
    const double reach = std::max(
        {std::abs(box.min.x), std::abs(box.min.y), std::abs(box.max.x), std::abs(box.max.y)});
    return std::max(tol::kSamePoint, tol::kNextPlaces * reach);
}

// So thin that it makes no difference where in it a curve runs.
bool isThin(const Bounds& box) {
    return isNothing(std::min(box.width(), box.height()), leastSize(box));
}

// The box around what of a line lies in an area. Empty if nothing does.
Bounds within(const Bounds& area, Vec2 a, Vec2 b) {
    double from = 0.0;
    double to = 1.0;
    const Vec2 way = b - a;
    const auto keep = [&](double start, double along, double low, double high) {
        if (isExactly(along, 0.0)) {
            if (start <= low || start >= high)
                to = -1.0;
            return;
        }
        const double one = (low - start) / along;
        const double other = (high - start) / along;
        from = std::max(from, std::min(one, other));
        to = std::min(to, std::max(one, other));
    };
    keep(a.x, way.x, area.min.x, area.max.x);
    keep(a.y, way.y, area.min.y, area.max.y);
    Bounds box;
    if (from >= to)
        return box;
    box.include(isExactly(from, 0.0) ? a : a + way * from);
    box.include(isExactly(to, 1.0) ? b : a + way * to);
    // Rounding must not take it over the edge again.
    return common(box, area);
}

// Around what of the segment lies in the area, to be added to `seen`.
void include(Bounds& seen, const Bounds& area, const Segment& segment) {
    const Bounds box = segment.bounds();
    if (!overlap(box, area) || (!seen.empty() && contains(seen, common(box, area))))
        return;
    if (contains(area, box)) {
        seen.include(box);
    } else if (segment.kind() == Segment::Kind::Line) {
        seen.include(within(area, segment.start(), segment.end()));
    } else if (isThin(box)) {
        seen.include(common(box, area));
    } else {
        const auto [first, second] = segment.split(0.5);
        include(seen, area, first);
        include(seen, area, second);
    }
}

// Whether a ray from the point to the right crosses the segment an odd number of times. Once all
// of it is on the right, that depends on its ends only.
bool isCrossedFrom(Vec2 p, const Segment& segment) {
    const Bounds box = segment.bounds();
    if (box.max.y <= p.y || box.min.y > p.y || box.max.x <= p.x)
        return false;
    if (box.min.x > p.x || isNothing(std::max(box.width(), box.height()), leastSize(box)))
        return (segment.start().y > p.y) != (segment.end().y > p.y);
    const auto [first, second] = segment.split(0.5);
    return isCrossedFrom(p, first) != isCrossedFrom(p, second);
}

bool isInside(Vec2 p, const Contour& contour) {
    bool isIn = false;
    if (contour.closed())
        for (const Segment& segment : contour.segments())
            isIn ^= isCrossedFrom(p, segment);
    return isIn;
}

// What lies in the box of a segment is taken as if it filled the box, so that box has to be
// small, or at least thin.
void addTo(Front& front, const Corner& corner, const Bounds& area, const Segment& segment,
           double distance, double step) {
    const Bounds whole = segment.bounds();
    if (!overlap(whole, area))
        return;
    const auto halves = [&] {
        const auto [first, second] = segment.split(0.5);
        addTo(front, corner, area, first, distance, step);
        addTo(front, corner, area, second, distance, step);
    };
    const bool isLine = segment.kind() == Segment::Kind::Line;
    const bool isWithin = contains(area, whole);
    const Bounds box =
        isLine && !isWithin ? within(area, segment.start(), segment.end()) : common(whole, area);
    if (box.empty())
        return;
    // What is nearer to an edge than the distance leaves as little as what is just so far from it.
    const auto seenFrom = [&](Vec2 p) {
        const Vec2 q = corner.from(p);
        return Vec2{std::max(q.x, distance), std::max(q.y, distance)};
    };
    Bounds seen;
    seen.include(seenFrom(box.min));
    seen.include(seenFrom(box.max));
    if (front.covers(seen.min))
        return;
    // Where a curve goes over the edge, its box does not tell whether it is in the area at all.
    const bool isKnown = isLine || isWithin || isThin(whole);
    if (isKnown && isNothing(std::min(seen.width(), seen.height()), step))
        front.add(seen.min);
    else
        halves();
}

// How near the segment comes to the corner, about: for the order only.
double farFrom(const Corner& corner, const Segment& segment) {
    double least = std::numeric_limits<double>::infinity();
    const int parts = segment.kind() == Segment::Kind::Line ? 1 : 4;
    for (int i = 0; i <= parts; ++i) {
        const Vec2 p = corner.from(segment.pointAt(double(i) / parts));
        least = std::min(least, p.x + p.y);
    }
    return least;
}

bool isWorthKeeping(double width, double height) {
    return isMore(std::min(width, height), tol::kLeftoverStep);
}

// The largest so far. Of two equal ones it takes the one further right, and then further up.
class Largest {
public:
    void offer(Leftover one) {
        const double area = areaOf(one.kept);
        // Rounding of a side must not choose between equal ones.
        const double slack = tol::kSamePoint * (one.kept.width() + one.kept.height());
        if (m_best && isLess(area, m_area, slack))
            return;
        if (!m_best || isMore(area, m_area, slack) || isBefore(one.kept, m_best->kept))
            m_best = std::move(one);
        m_area = std::max(m_area, area); // so that many small steps down do not add up
    }
    bool isLargerThan(const Largest& other) const {
        return m_best && (!other.m_best ||
                          isMore(m_area, other.m_area,
                                 tol::kSamePoint * (m_best->kept.width() + m_best->kept.height())));
    }
    const std::optional<Leftover>& best() const { return m_best; }

private:
    static double areaOf(const Bounds& box) { return box.width() * box.height(); }
    static bool isBefore(const Bounds& a, const Bounds& b) {
        const Vec2 by = a.min + a.max - b.min - b.max;
        return isMore(by.x, 0.0) || (isSame(by.x, 0.0) && isMore(by.y, 0.0));
    }

    std::optional<Leftover> m_best;
    double m_area = 0.0;
};

} // namespace

Leftovers leftovers(const std::vector<Contour>& drawn, const Bounds& sheet, double distance) {
    // Only what lies in here is in the way, also of something that hangs over the edge. What is
    // just at the distance is not: rounding must not make it draw a line on the edge.
    const double around = downTo(distance);
    const Bounds area{{sheet.min.x - around, sheet.min.y - around},
                      {sheet.max.x + around, sheet.max.y + around}};
    const Vec2 low = sheet.min;
    const Vec2 high = sheet.max;
    const std::array corners{Corner{high, -1.0, -1.0}, Corner{{low.x, high.y}, 1.0, -1.0},
                             Corner{{high.x, low.y}, -1.0, 1.0}, Corner{low, 1.0, 1.0}};
    // In a corner of the area that a part covers, no outline tells that something is there.
    std::array<bool, 4> isCovered{};
    std::vector<const Segment*> outlines;
    Bounds all;
    for (const Contour& contour : drawn) {
        if (!overlap(contour.bounds(), area))
            continue;
        for (const Segment& segment : contour.segments())
            if (overlap(segment.bounds(), area)) {
                outlines.push_back(&segment);
                include(all, area, segment);
            }
        for (std::size_t i = 0; i < corners.size(); ++i) {
            // An outline that only touches the area from outside covers nothing of it.
            const double inwards = tol::kSamePoint - around;
            if (!isCovered[i] && isInside(corners[i].back({inwards, inwards}), contour)) {
                isCovered[i] = true;
                all.include(corners[i].back({-distance, -distance}));
            }
        }
    }
    Leftovers result;
    if (all.empty()) {
        result.isAllFree = true;
        return result;
    }

    const Bounds taken{{all.min.x - distance, all.min.y - distance},
                       {all.max.x + distance, all.max.y + distance}};
    Largest straight;
    const auto offerStraight = [&](Bounds kept, Vec2 from, Vec2 to) {
        if (isWorthKeeping(kept.width(), kept.height()))
            straight.offer({kept, {from, to}});
    };
    if (taken.max.x < high.x)
        offerStraight({{taken.max.x, low.y}, high}, {taken.max.x, low.y}, {taken.max.x, high.y});
    if (taken.max.y < high.y)
        offerStraight({{low.x, taken.max.y}, high}, {low.x, taken.max.y}, {high.x, taken.max.y});
    if (taken.min.x > low.x)
        offerStraight({low, {taken.min.x, high.y}}, {taken.min.x, low.y}, {taken.min.x, high.y});
    if (taken.min.y > low.y)
        offerStraight({low, {high.x, taken.min.y}}, {low.x, taken.min.y}, {high.x, taken.min.y});
    result.straight = straight.best();

    const double width = sheet.width();
    const double height = sheet.height();
    const double step = std::max(tol::kLeftoverStep, tol::kLeftoverShare * std::max(width, height));
    Largest cornered;
    for (std::size_t i = 0; i < corners.size(); ++i) {
        if (isCovered[i])
            continue;
        const Corner& corner = corners[i];
        // The nearest first: what they cover needs no cutting up.
        std::vector<std::pair<double, const Segment*>> inOrder;
        inOrder.reserve(outlines.size());
        for (const Segment* segment : outlines)
            inOrder.emplace_back(farFrom(corner, *segment), segment);
        std::ranges::stable_sort(inOrder, {}, [](const auto& one) { return one.first; });
        Front front;
        for (const auto& [far, segment] : inOrder)
            addTo(front, corner, area, *segment, distance, step);

        // From the narrowest to the widest: up to each point, as high as the points before allow.
        double most = std::numeric_limits<double>::infinity();
        for (const auto& [x, y] : front.points()) {
            const double wide = x - distance;
            const double high1 = most - distance;
            most = y;
            // Along a whole side of the sheet a straight line does it.
            if (isAtLeast(wide, width) || isAtLeast(high1, height) || !isWorthKeeping(wide, high1))
                continue;
            const Vec2 inner = corner.back({wide, high1});
            Bounds kept;
            kept.include(corner.at);
            kept.include(inner);
            cornered.offer({kept, {{inner.x, corner.at.y}, inner, {corner.at.x, inner.y}}});
        }
    }
    if (cornered.isLargerThan(straight))
        result.cornered = cornered.best();
    return result;
}

} // namespace hobel::geom
