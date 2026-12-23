// SPDX-License-Identifier: EUPL-1.2
#include "shell/sheet_index.h"

#include "geom/intersect.h"

#include <algorithm>
#include <array>
#include <limits>
#include <utility>

namespace hobel::shell {
namespace {

constexpr std::size_t kLongestRun = 32;
// Two outlines count as lying on each other if their distances from the pointer differ by less
// than this part of the reach. That cannot be seen.
constexpr double kSameDistance = 0.1;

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

} // namespace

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
    }
    return shape;
}

void SheetIndex::show(const proto::ViewPtr& view, const doc::Id& sheet) {
    m_shapes.clear();
    const auto before = std::exchange(m_known, {});
    if (!view)
        return;
    const auto found = std::ranges::find(view->sheets, sheet, &proto::ViewSheet::id);
    if (found == view->sheets.end())
        return;
    for (const proto::ViewLayer& layer : found->layers) {
        if (!layer.visible || layer.locked)
            continue;
        for (const proto::DrawablePtr& drawable : layer.drawables) {
            const auto known = before.find(drawable.get());
            m_shapes.push_back(known == before.end() ? shapeOf(drawable) : known->second);
            m_known.emplace(drawable.get(), m_shapes.back());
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

} // namespace hobel::shell
