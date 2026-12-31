// SPDX-License-Identifier: EUPL-1.2
#include "shell/sheet_index.h"

#include "geom/compare.h"
#include "geom/corner.h"
#include "geom/intersect.h"
#include "geom/path.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <utility>

namespace hobel::shell {
namespace {

constexpr std::size_t kLongestRun = 32;
// Two outlines count as lying on each other if their distances from the pointer differ by less
// than this part of the reach. That cannot be seen.
constexpr double kSameDistance = 0.1;
// An arc has a centre worth snapping to from this angle on. A curve made of many short arcs would
// have one for each.
constexpr double kWideArc = std::numbers::pi / 3.0;
// Crossings are looked for between so many of the nearest segments. Where more are within reach
// nobody can point at one of them.
constexpr std::size_t kMostCrossed = 24;

bool overlap(const geom::Bounds& a, const geom::Bounds& b) {
    return a.min.x <= b.max.x && a.max.x >= b.min.x && a.min.y <= b.max.y && a.max.y >= b.min.y;
}

bool contains(const geom::Bounds& outer, geom::Vec2 p) {
    return p.x >= outer.min.x && p.x <= outer.max.x && p.y >= outer.min.y && p.y <= outer.max.y;
}

bool contains(const geom::Bounds& outer, const geom::Bounds& inner) {
    return !inner.empty() && contains(outer, inner.min) && contains(outer, inner.max);
}

// Calls `f` with every segment whose run overlaps the box, until it returns true.
template <typename F>
bool anySegment(const proto::Drawable& drawable, const std::vector<geom::Bounds>& runs,
                const geom::Bounds& box, F&& f) {
    auto run = runs.begin();
    for (const geom::Contour& contour : drawable.contours) {
        const std::vector<geom::Segment>& segments = contour.segments();
        for (std::size_t first = 0; first < segments.size(); first += kLongestRun, ++run) {
            if (!overlap(*run, box))
                continue;
            const std::size_t last = std::min(first + kLongestRun, segments.size());
            for (std::size_t i = first; i < last; ++i)
                if (overlap(segments[i].bounds(), box) && f(segments[i]))
                    return true;
        }
    }
    return false;
}

void findCentres(const geom::Contour& contour, std::vector<geom::Vec2>& centres) {
    std::optional<geom::Vec2> centre;
    double sweep = 0.0;
    const auto take = [&] {
        if (centre && geom::isAtLeast(std::abs(sweep), kWideArc, geom::tol::kSameAngle))
            centres.push_back(*centre);
        centre.reset();
        sweep = 0.0;
    };
    for (const geom::Segment& segment : contour.segments()) {
        const bool isArc = segment.kind() == geom::Segment::Kind::Arc;
        if (!isArc || (centre && !geom::isSame(*centre, segment.centre(), geom::tol::kCurve)))
            take();
        if (!isArc)
            continue;
        centre = segment.centre();
        sweep += segment.sweep();
    }
    take();
}

} // namespace

// Collects what there is within reach of a point.
class SheetIndex::Nearest {
public:
    Nearest(geom::Vec2 point, double reach)
        : m_point(point), m_reach(reach),
          m_box{point - geom::Vec2{reach, reach}, point + geom::Vec2{reach, reach}} {}

    const geom::Bounds& box() const { return m_box; }

    void offer(Snap::Kind kind, geom::Vec2 at) {
        const double distance = geom::distance(at, m_point);
        if (geom::isExactlyLess(m_reach, distance))
            return;
        // The kind decides only what the distance does not.
        const double cost = distance + kSameDistance * m_reach * static_cast<double>(kind);
        if (kind == Snap::Kind::Outline ? geom::isExactlyLess(distance, m_outlineCost)
                                        : cost < m_cost) {
            (kind == Snap::Kind::Outline ? m_outline : m_place) = Snap{kind, at};
            (kind == Snap::Kind::Outline ? m_outlineCost : m_cost) =
                kind == Snap::Kind::Outline ? distance : cost;
        }
    }

    void offer(const geom::Segment& segment) {
        offer(Snap::Kind::End, segment.start());
        offer(Snap::Kind::End, segment.end());
        // That of a cubic is not where its parameter is, and nobody knows it by sight.
        if (segment.kind() != geom::Segment::Kind::Cubic)
            offer(Snap::Kind::Middle, segment.pointAt(0.5));
        const geom::Vec2 near = segment.pointAt(geom::nearestParameter(segment, m_point));
        const double distance = geom::distance(near, m_point);
        if (geom::isExactlyLess(m_reach, distance))
            return;
        offer(Snap::Kind::Outline, near);
        m_near.push_back({distance, segment});
    }

    void cross() {
        const std::size_t many = std::min(m_near.size(), kMostCrossed);
        std::ranges::partial_sort(m_near, m_near.begin() + static_cast<std::ptrdiff_t>(many), {},
                                  &Near::distance);
        for (std::size_t i = 0; i < many; ++i)
            for (std::size_t j = i + 1; j < many; ++j)
                for (const geom::Meeting& meeting :
                     geom::meetings(m_near[i].segment, m_near[j].segment))
                    offer(Snap::Kind::Crossing, meeting.point);
    }

    std::optional<Snap> place() const { return m_place; }
    std::optional<Snap> any() const { return m_place ? m_place : m_outline; }

private:
    struct Near {
        double distance;
        geom::Segment segment;
    };

    geom::Vec2 m_point;
    double m_reach;
    geom::Bounds m_box;
    std::optional<Snap> m_place;
    std::optional<Snap> m_outline;
    double m_cost = std::numeric_limits<double>::infinity();
    double m_outlineCost = std::numeric_limits<double>::infinity();
    std::vector<Near> m_near;
};

std::shared_ptr<const SheetIndex::Shape> SheetIndex::shapeOf(const proto::DrawablePtr& drawable) {
    auto shape = std::make_shared<Shape>();
    shape->drawable = drawable;
    for (const geom::Contour& contour : drawable->contours) {
        const std::vector<geom::Segment>& segments = contour.segments();
        for (std::size_t first = 0; first < segments.size(); first += kLongestRun) {
            geom::Bounds run;
            for (std::size_t i = first; i < std::min(first + kLongestRun, segments.size()); ++i)
                run.include(segments[i].bounds());
            shape->bounds.include(run);
            shape->runs.push_back(run);
        }
        findCentres(contour, shape->centres);
    }
    if (std::ranges::any_of(drawable->contours, &geom::Contour::closed))
        shape->centres.push_back(geom::midpoint(shape->bounds.min, shape->bounds.max));
    return shape;
}

void SheetIndex::show(const proto::ViewPtr& view, const doc::Id& sheet) {
    m_shapes.clear();
    m_locked.clear();
    m_sheet.reset();
    const auto before = std::exchange(m_known, {});
    if (!view)
        return;
    const auto found = std::ranges::find(view->sheets, sheet, &proto::ViewSheet::id);
    if (found == view->sheets.end())
        return;
    m_sheet = found->size;
    for (const proto::ViewLayer& layer : found->layers) {
        if (!layer.visible)
            continue;
        auto& shapes = layer.locked ? m_locked : m_shapes;
        for (const proto::DrawablePtr& drawable : layer.drawables) {
            const auto known = before.find(drawable.get());
            shapes.push_back(known == before.end() ? shapeOf(drawable) : known->second);
            m_known.emplace(drawable.get(), shapes.back());
        }
    }
}

std::optional<doc::Id> SheetIndex::at(geom::Vec2 point, double reach, const IdSet* among) const {
    const geom::Vec2 around{reach, reach};
    const geom::Bounds box{point - around, point + around};
    const Shape* best = nullptr;
    double least = reach;
    for (auto it = m_shapes.rbegin(); it != m_shapes.rend(); ++it) {
        const Shape& shape = **it;
        if (!overlap(shape.bounds, box) || (among && !among->contains(shape.drawable->id)))
            continue;
        double nearest = std::numeric_limits<double>::infinity();
        anySegment(*shape.drawable, shape.runs, box, [&](const geom::Segment& segment) {
            const double t = geom::nearestParameter(segment, point);
            nearest = std::min(nearest, geom::distance(segment.pointAt(t), point));
            return false;
        });
        if (best ? nearest < least - kSameDistance * reach : nearest <= least) {
            best = &shape;
            least = nearest;
        }
    }
    return best ? std::optional(best->drawable->id) : std::nullopt;
}

template <typename Visit>
void SheetIndex::eachNear(const std::vector<std::shared_ptr<const Shape>>& shapes, geom::Vec2 point,
                          double reach, Visit&& visit) {
    const geom::Vec2 around{reach, reach};
    const geom::Bounds box{point - around, point + around};
    for (const auto& shape : shapes) {
        if (!overlap(shape->bounds, box))
            continue;
        const std::vector<geom::Contour>& contours = shape->drawable->contours;
        auto run = shape->runs.begin();
        for (std::size_t i = 0; i < contours.size(); ++i) {
            const auto runs = std::ptrdiff_t((contours[i].segments().size() - 1) / kLongestRun + 1);
            const auto first = std::exchange(run, run + runs);
            if (std::none_of(first, run, [&](const geom::Bounds& b) { return overlap(b, box); }))
                continue;
            const geom::ContourPlace place = geom::nearestPlace(contours[i], point);
            const double distance =
                geom::distance(contours[i].segments()[place.segment].pointAt(place.t), point);
            if (geom::isExactlyAtMost(distance, reach))
                visit(Outline{shape->drawable, i}, distance);
        }
    }
}

std::optional<SheetIndex::Outline>
SheetIndex::nearestOf(const std::vector<std::shared_ptr<const Shape>>& shapes, geom::Vec2 point,
                      double reach) {
    std::optional<Outline> best;
    double least = reach;
    eachNear(shapes, point, reach, [&](Outline outline, double distance) {
        // Of equally near ones the last, which is the one in front.
        if (geom::isMore(distance, least))
            return;
        least = std::min(least, distance);
        best = std::move(outline);
    });
    return best;
}

std::optional<SheetIndex::Outline> SheetIndex::outlineAt(geom::Vec2 point, double reach) const {
    return nearestOf(m_shapes, point, reach);
}

std::vector<SheetIndex::Outline> SheetIndex::outlinesAt(geom::Vec2 point, double reach) const {
    std::vector<Outline> all;
    eachNear(m_shapes, point, reach,
             [&](Outline outline, double) { all.push_back(std::move(outline)); });
    std::ranges::reverse(all);
    return all;
}

std::optional<SheetIndex::Outline> SheetIndex::lineAt(geom::Vec2 point, double reach) const {
    const auto free = outlineAt(point, reach);
    return free ? free : nearestOf(m_locked, point, reach);
}

std::optional<SheetIndex::Outline> SheetIndex::now(const Outline& before) const {
    for (const auto* shapes : {&m_shapes, &m_locked})
        for (const auto& shape : *shapes)
            if (const proto::DrawablePtr& drawable = shape->drawable;
                drawable->id == before.drawable->id && before.contour < drawable->contours.size())
                return Outline{drawable, before.contour};
    return std::nullopt;
}

std::optional<SheetIndex::Corner> SheetIndex::cornerAt(geom::Vec2 point, double reach,
                                                       double leastTurn) const {
    const geom::Vec2 around{reach, reach};
    const geom::Bounds box{point - around, point + around};
    std::optional<Corner> best;
    double least = reach;
    for (const auto& shape : m_shapes) {
        if (!overlap(shape->bounds, box))
            continue;
        const std::vector<geom::Contour>& contours = shape->drawable->contours;
        auto run = shape->runs.begin();
        for (std::size_t i = 0; i < contours.size(); ++i) {
            const std::vector<geom::Segment>& segments = contours[i].segments();
            for (std::size_t first = 0; first < segments.size(); first += kLongestRun, ++run) {
                if (!overlap(*run, box))
                    continue;
                const std::size_t last = std::min(first + kLongestRun, segments.size());
                for (std::size_t vertex = first; vertex < last; ++vertex) {
                    const double distance = geom::distance(segments[vertex].start(), point);
                    // Of equally near ones the last, which is the one in front.
                    if (geom::isMore(distance, least) ||
                        geom::isLess(std::abs(geom::turnAt(contours[i], vertex)), leastTurn,
                                     geom::tol::kSameAngle))
                        continue;
                    least = std::min(least, distance);
                    best = Corner{{shape->drawable, i}, vertex};
                }
            }
        }
    }
    return best;
}

bool SheetIndex::has(const proto::DrawablePtr& drawable) const {
    return std::ranges::any_of(m_shapes,
                               [&](const auto& shape) { return shape->drawable == drawable; });
}

bool SheetIndex::isLockedAt(geom::Vec2 point, double reach) const {
    return nearestOf(m_locked, point, reach).has_value();
}

std::vector<SheetIndex::Outline> SheetIndex::around(const Outline& outline) const {
    const geom::Vec2 margin{geom::tol::kCurve, geom::tol::kCurve};
    const geom::Bounds own = (*outline).bounds();
    const geom::Bounds box{own.min - margin, own.max + margin};
    std::vector<Outline> found;
    for (const auto* shapes : {&m_shapes, &m_locked})
        for (const auto& shape : *shapes) {
            if (!overlap(shape->bounds, box))
                continue;
            for (std::size_t i = 0; i < shape->drawable->contours.size(); ++i)
                if (const Outline other{shape->drawable, i};
                    other != outline && overlap((*other).bounds(), box))
                    found.push_back(other);
        }
    return found;
}

bool SheetIndex::touches(const Shape& shape, const geom::Bounds& frame) {
    // A segment that has no end in the frame can only get into it across an edge.
    const std::array<geom::Vec2, 4> corners{
        {frame.min, {frame.max.x, frame.min.y}, frame.max, {frame.min.x, frame.max.y}}};
    return anySegment(*shape.drawable, shape.runs, frame, [&](const geom::Segment& segment) {
        if (contains(frame, segment.start()) || contains(frame, segment.end()))
            return true;
        for (std::size_t i = 0; i < corners.size(); ++i) {
            const geom::Vec2 from = corners[i];
            const geom::Vec2 to = corners[(i + 1) % corners.size()];
            if (from != to && !geom::meetings(segment, geom::Segment::line(from, to)).empty())
                return true;
        }
        return false;
    });
}

std::vector<doc::Id> SheetIndex::in(const geom::Bounds& frame, Take take) const {
    std::vector<doc::Id> ids;
    for (const auto& shape : m_shapes)
        if (contains(frame, shape->bounds) || (take == Take::Touched && touches(*shape, frame)))
            ids.push_back(shape->drawable->id);
    return ids;
}

std::vector<doc::Id> SheetIndex::all() const {
    std::vector<doc::Id> ids;
    ids.reserve(m_shapes.size());
    for (const auto& shape : m_shapes)
        ids.push_back(shape->drawable->id);
    return ids;
}

std::vector<doc::Id> SheetIndex::among(const IdSet& ids) const {
    std::vector<doc::Id> found;
    for (const auto& shape : m_shapes)
        if (ids.contains(shape->drawable->id))
            found.push_back(shape->drawable->id);
    return found;
}

std::vector<SheetIndex::Object> SheetIndex::objects(const IdSet& ids) const {
    std::vector<Object> found;
    for (const auto& shape : m_shapes)
        if (ids.contains(shape->drawable->id))
            found.push_back({shape->drawable, shape->bounds});
    return found;
}

template <typename Wanted> void SheetIndex::look(Nearest& nearest, Wanted&& isWanted) const {
    for (const auto* shapes : {&m_shapes, &m_locked})
        for (const auto& shape : *shapes) {
            if (!isWanted(shape->drawable->id))
                continue;
            for (const geom::Vec2 centre : shape->centres)
                nearest.offer(Snap::Kind::Centre, centre);
            if (!overlap(shape->bounds, nearest.box()))
                continue;
            anySegment(*shape->drawable, shape->runs, nearest.box(),
                       [&](const geom::Segment& segment) {
                           nearest.offer(segment);
                           return false;
                       });
        }
}

std::optional<Snap> SheetIndex::snap(geom::Vec2 point, double reach, const IdSet* without) const {
    Nearest nearest(point, reach);
    look(nearest, [&](const doc::Id& id) { return !without || !without->contains(id); });
    if (m_sheet) {
        const geom::Vec2 far{m_sheet->width, m_sheet->height};
        const std::array<geom::Vec2, 4> corners{{{}, {far.x, 0.0}, far, {0.0, far.y}}};
        for (std::size_t i = 0; i < corners.size(); ++i)
            nearest.offer(geom::Segment::line(corners[i], corners[(i + 1) % corners.size()]));
        nearest.offer(Snap::Kind::Centre, 0.5 * far);
    }
    nearest.cross();
    return nearest.any();
}

std::optional<Snap> SheetIndex::grip(geom::Vec2 point, double reach, const IdSet& of) const {
    Nearest nearest(point, reach);
    look(nearest, [&](const doc::Id& id) { return of.contains(id); });
    nearest.cross();
    return nearest.place();
}

} // namespace hobel::shell
