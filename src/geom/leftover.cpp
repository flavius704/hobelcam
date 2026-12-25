// SPDX-License-Identifier: EUPL-1.2
#include "geom/leftover.h"

#include "geom/tolerance.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <limits>
#include <map>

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

bool comesNear(const Bounds& box, const Bounds& sheet, double distance) {
    return !box.empty() && box.min.x - distance < sheet.max.x &&
           box.max.x + distance > sheet.min.x && box.min.y - distance < sheet.max.y &&
           box.max.y + distance > sheet.min.y;
}

// What lies in the box of a segment is taken as if it filled the box, so that box has to be
// small, or at least thin. Beyond the two edges that meet in the corner something is as much in
// the way as on them: the corner can be inside a part that hangs over it.
void addTo(Front& front, const Corner& corner, const Segment& segment, Vec2 end) {
    const Bounds box = segment.bounds();
    Bounds seen;
    seen.include(corner.from(box.min));
    seen.include(corner.from(box.max));
    if (seen.min.x >= end.x || seen.min.y >= end.y)
        return;
    const auto onSheet = [&](Vec2 p) {
        return Vec2{std::clamp(p.x, 0.0, end.x), std::clamp(p.y, 0.0, end.y)};
    };
    seen = {onSheet(seen.min), onSheet(seen.max)};
    if (front.covers(seen.min))
        return;
    if (std::min(seen.width(), seen.height()) <= tol::kLeftoverStep) {
        front.add(seen.min);
        return;
    }
    const auto [first, second] = segment.split(0.5);
    addTo(front, corner, first, end);
    addTo(front, corner, second, end);
}

double area(const Bounds& box) {
    return box.width() * box.height();
}

bool isWorthKeeping(double width, double height) {
    return std::min(width, height) > tol::kLeftoverStep;
}

bool isLarger(const Bounds& box, const std::optional<Leftover>& than) {
    // By more than what rounding does to a side, or it would choose between equal ones.
    return !than || area(box) - area(than->kept) > tol::kSamePoint * (box.width() + box.height());
}

} // namespace

Leftovers leftovers(const std::vector<Contour>& drawn, const Bounds& sheet, double distance) {
    Leftovers result;
    // What was put aside next to the sheet is not in the way.
    std::vector<const Contour*> parts;
    Bounds all;
    for (const Contour& contour : drawn)
        if (const Bounds box = contour.bounds(); comesNear(box, sheet, distance)) {
            parts.push_back(&contour);
            all.include(box);
        }
    if (parts.empty()) {
        result.isAllFree = true;
        return result;
    }
    const Bounds taken{{all.min.x - distance, all.min.y - distance},
                       {all.max.x + distance, all.max.y + distance}};

    const auto offerStraight = [&](Bounds kept, Vec2 from, Vec2 to) {
        if (isWorthKeeping(kept.width(), kept.height()) && isLarger(kept, result.straight))
            result.straight = Leftover{kept, {from, to}};
    };
    const Vec2 low = sheet.min;
    const Vec2 high = sheet.max;
    if (taken.max.x < high.x)
        offerStraight({{taken.max.x, low.y}, high}, {taken.max.x, low.y}, {taken.max.x, high.y});
    if (taken.max.y < high.y)
        offerStraight({{low.x, taken.max.y}, high}, {low.x, taken.max.y}, {high.x, taken.max.y});
    if (taken.min.x > low.x)
        offerStraight({low, {taken.min.x, high.y}}, {taken.min.x, low.y}, {taken.min.x, high.y});
    if (taken.min.y > low.y)
        offerStraight({low, {high.x, taken.min.y}}, {low.x, taken.min.y}, {high.x, taken.min.y});

    const double width = sheet.width();
    const double height = sheet.height();
    const std::array corners{Corner{high, -1.0, -1.0}, Corner{{low.x, high.y}, 1.0, -1.0},
                             Corner{{high.x, low.y}, -1.0, 1.0}, Corner{low, 1.0, 1.0}};
    for (const Corner& corner : corners) {
        Front front;
        const Vec2 end{width + distance, height + distance};
        // The ends first: what they cover needs no cutting up.
        for (const Contour* part : parts)
            for (const Segment& segment : part->segments()) {
                const Vec2 p = corner.from(segment.start());
                front.add({std::max(p.x, 0.0), std::max(p.y, 0.0)});
            }
        for (const Contour* part : parts)
            for (const Segment& segment : part->segments())
                addTo(front, corner, segment, end);

        // From the narrowest to the widest: up to each point, as high as the points before allow.
        double most = std::numeric_limits<double>::infinity();
        for (const auto& [x, y] : front.points()) {
            const double wide = x - distance;
            const double high1 = most - distance;
            most = y;
            // Along a whole side of the sheet a straight line does it.
            if (wide >= width || high1 >= height || !isWorthKeeping(wide, high1))
                continue;
            const Vec2 inner = corner.back({wide, high1});
            Bounds kept;
            kept.include(corner.at);
            kept.include(inner);
            if (isLarger(kept, result.straight) && isLarger(kept, result.cornered))
                result.cornered =
                    Leftover{kept, {{inner.x, corner.at.y}, inner, {corner.at.x, inner.y}}};
        }
    }
    return result;
}

} // namespace hobel::geom
