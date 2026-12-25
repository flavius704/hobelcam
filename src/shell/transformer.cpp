// SPDX-License-Identifier: EUPL-1.2
#include "shell/transformer.h"

#include "doc/document.h"
#include "geom/tolerance.h"

#include <QJsonArray>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <utility>

namespace hobel::shell {
namespace {

constexpr double kPercent = 100.0;

QString text(const char* latin1) {
    return QString::fromLatin1(latin1);
}

bool isSame(geom::Vec2 a, geom::Vec2 b) {
    return geom::distance(a, b) <= geom::tol::kSamePoint;
}

bool areSame(const std::vector<SheetIndex::Object>& a, const std::vector<SheetIndex::Object>& b) {
    return std::ranges::equal(
        a, b, {}, [](const auto& object) { return object.drawable->id; },
        [](const auto& object) { return object.drawable->id; });
}

bool isMovedBy(geom::Vec2 by, const SheetIndex::Object& before, const SheetIndex::Object& after) {
    if (before.drawable == after.drawable)
        return isSame(by, {});
    const auto& old = before.drawable->contours;
    const auto& now = after.drawable->contours;
    // The boxes too, as an arc that was mirrored about its chord has the same ends.
    return isSame(before.bounds.min + by, after.bounds.min) &&
           isSame(before.bounds.max + by, after.bounds.max) &&
           std::ranges::equal(old, now, [&](const geom::Contour& a, const geom::Contour& b) {
               return std::ranges::equal(a.segments(), b.segments(),
                                         [&](const geom::Segment& one, const geom::Segment& other) {
                                             return isSame(one.start() + by, other.start()) &&
                                                    isSame(one.end() + by, other.end());
                                         });
           });
}

// How far all of them went, if that is the same for each.
std::optional<geom::Vec2> wayOf(const std::vector<SheetIndex::Object>& before,
                                const std::vector<SheetIndex::Object>& after) {
    if (before.empty())
        return std::nullopt;
    const geom::Vec2 by = after.front().bounds.min - before.front().bounds.min;
    for (std::size_t i = 0; i < before.size(); ++i)
        if (!isMovedBy(by, before[i], after[i]))
            return std::nullopt;
    return by;
}

// An outline that is made anew for its size can be so far from the one before that was enlarged.
bool isNear(geom::Vec2 a, geom::Vec2 b) {
    return geom::distance(a, b) <= 2.0 * geom::tol::kCurve;
}

bool isSizedBy(const geom::Transform& size, const SheetIndex::Object& before,
               const SheetIndex::Object& after) {
    const auto goes = [&](geom::Vec2 from, geom::Vec2 to) { return isNear(size(from), to); };
    // Curves can have become others, and more of them. A turn is told by where they begin.
    return goes(before.bounds.min, after.bounds.min) && goes(before.bounds.max, after.bounds.max) &&
           std::ranges::equal(
               before.drawable->contours, after.drawable->contours,
               [&](const geom::Contour& a, const geom::Contour& b) {
                   const auto& old = a.segments();
                   const auto& now = b.segments();
                   return goes(old.front().start(), now.front().start()) &&
                          goes(old.back().end(), now.back().end()) &&
                          (old.size() != now.size() ||
                           std::ranges::equal(
                               old, now, [&](const geom::Segment& one, const geom::Segment& other) {
                                   return goes(one.end(), other.end());
                               }));
               });
}

// How all of them were sized, if that is the same for each. A place that stayed where it was
// stays there exactly.
std::optional<geom::Transform> sizeOf(const std::vector<SheetIndex::Object>& before,
                                      const geom::Bounds& from,
                                      const std::vector<SheetIndex::Object>& after,
                                      const geom::Bounds& to) {
    if (before.empty())
        return std::nullopt;
    const auto factor = [](double was, double is) {
        return was > geom::tol::kSamePoint && is > geom::tol::kSamePoint ? is / was : 1.0;
    };
    const double x = factor(from.width(), to.width());
    const double y = factor(from.height(), to.height());
    const geom::Transform size{x, 0, 0, y, to.min.x - x * from.min.x, to.min.y - y * from.min.y};
    for (std::size_t i = 0; i < before.size(); ++i)
        if (!isSizedBy(size, before[i], after[i]))
            return std::nullopt;
    return size;
}

} // namespace

geom::Vec2 placeOf(Anchor anchor, const geom::Bounds& box) {
    const auto along = [](int step, double low, double high) {
        return step == 0 ? low : step == 1 ? std::midpoint(low, high) : high;
    };
    const int place = static_cast<int>(anchor);
    return {along(place % 3, box.min.x, box.max.x), along(place / 3, box.min.y, box.max.y)};
}

bool Transformer::take(std::vector<SheetIndex::Object> objects) {
    const std::vector<SheetIndex::Object> before = m_objects;
    const geom::Bounds box = m_box;
    const std::optional<Anchor> on = anchor();
    set(std::move(objects));
    if (!areSame(before, m_objects)) {
        choose(m_anchor);
        return true;
    }
    if (!m_point)
        return false;
    if (const auto by = wayOf(before, m_objects))
        goAlong(on, geom::Transform::translation(*by));
    else if (const auto size = sizeOf(before, box, m_objects, m_box);
             size && (on || !isNear((*size)(*m_point), *m_point)))
        goAlong(on, *size);
    return false;
}

void Transformer::follow(std::vector<SheetIndex::Object> objects, geom::Vec2 by) {
    const std::optional<Anchor> on = anchor();
    set(std::move(objects));
    // Without a point there is none that could go along.
    if (isEmpty() || !m_point)
        return choose(m_anchor);
    goAlong(on, geom::Transform::translation(by));
}

void Transformer::set(std::vector<SheetIndex::Object> objects) {
    std::ranges::sort(objects, {}, [](const auto& object) { return object.drawable->id; });
    m_objects = std::move(objects);
    m_box = {};
    for (const SheetIndex::Object& object : m_objects)
        m_box.include(object.bounds);
}

void Transformer::goAlong(const std::optional<Anchor>& on, const geom::Transform& way) {
    // From the box if it can be, so that many small moves do not add up to an error.
    m_point = on ? placeOf(*on, m_box) : way(*m_point);
}

void Transformer::choose(Anchor anchor) {
    m_anchor = anchor;
    m_point.reset();
    if (!m_box.empty())
        m_point = placeOf(anchor, m_box);
}

void Transformer::put(geom::Vec2 point) {
    if (isEmpty())
        return;
    m_point = point;
}

bool Transformer::hasWidth() const {
    return m_box.width() > geom::tol::kSamePoint;
}

bool Transformer::hasHeight() const {
    return m_box.height() > geom::tol::kSamePoint;
}

std::optional<Anchor> Transformer::anchor() const {
    if (!m_point || !isSame(*m_point, placeOf(m_anchor, m_box)))
        return std::nullopt;
    return m_anchor;
}

std::optional<geom::Vec2> Transformer::factors(const TransformOrder& order) const {
    const auto factor = [&](std::optional<double> wanted, double now,
                            bool canBe) -> std::optional<double> {
        if (!wanted)
            return 1.0;
        if (order.isPercent)
            return *wanted / kPercent;
        return canBe ? std::optional(*wanted / now) : std::nullopt;
    };
    auto x = factor(order.x, m_box.width(), hasWidth());
    auto y = factor(order.y, m_box.height(), hasHeight());
    if (order.isProportional)
        (order.x ? y : x) = order.x ? x : y;
    if (!x || !y)
        return std::nullopt;
    return geom::Vec2{*x, *y};
}

geom::Vec2 Transformer::way(const TransformOrder& order) const {
    const geom::Vec2 from =
        order.kind == TransformOrder::Kind::MoveTo ? m_point.value_or(geom::Vec2{}) : geom::Vec2{};
    return {order.x ? *order.x - from.x : 0.0, order.y ? *order.y - from.y : 0.0};
}

bool Transformer::isTooFar(const TransformOrder& order) const {
    using Kind = TransformOrder::Kind;
    if (!m_point)
        return false;
    const auto isBeyond = [](geom::Vec2 at) {
        return std::max(std::abs(at.x), std::abs(at.y)) > doc::kLargestCoordinate;
    };
    if (order.kind == Kind::MoveTo || order.kind == Kind::MoveBy || order.kind == Kind::CopyBy) {
        const geom::Vec2 by = way(order);
        return isBeyond(m_box.min + by) || isBeyond(m_box.max + by);
    }
    if (order.kind != Kind::Size)
        return false;
    const auto by = factors(order);
    if (!by)
        return false;
    const auto sized = [&](geom::Vec2 at) {
        const geom::Vec2 way = at - *m_point;
        return *m_point + geom::Vec2{way.x * by->x, way.y * by->y};
    };
    return isBeyond(sized(m_box.min)) || isBeyond(sized(m_box.max));
}

std::optional<Transformer::Call> Transformer::call(const TransformOrder& order) const {
    using Kind = TransformOrder::Kind;
    if (!m_point)
        return std::nullopt;
    std::optional<Call> call;
    switch (order.kind) {
    case Kind::MoveTo:
    case Kind::MoveBy: {
        const geom::Vec2 by = way(order);
        if (by == geom::Vec2{} || isTooFar(order))
            return std::nullopt;
        return Call{text("transform.move"), {{text("by"), QJsonArray{by.x, by.y}}}, by};
    }
    case Kind::CopyBy: {
        // A copy on top of what it is of would hardly be noticed.
        const geom::Vec2 by = way(order);
        if (by == geom::Vec2{} || isTooFar(order))
            return std::nullopt;
        return Call{text("arrange.copy"), {{text("by"), QJsonArray{by.x, by.y}}}, {}};
    }
    case Kind::Turn:
        // A whole turn is none.
        if (std::fmod(order.x.value_or(0.0), 360.0) != 0.0)
            call = Call{text("transform.rotate"), {{text("angle"), *order.x}}, {}};
        break;
    case Kind::Size:
        if (const auto by = factors(order); by && *by != geom::Vec2{1.0, 1.0} && !isTooFar(order))
            call = Call{text("transform.scale"), {{text("x"), by->x}, {text("y"), by->y}}, {}};
        break;
    case Kind::Slant:
        if (order.x.value_or(0.0) != 0.0 || order.y.value_or(0.0) != 0.0)
            call = Call{text("transform.skew"),
                        {{text("x"), order.x.value_or(0.0)}, {text("y"), order.y.value_or(0.0)}},
                        {}};
        break;
    case Kind::MirrorSides:
        call = Call{text("transform.mirror"), {{text("angle"), 90}}, {}};
        break;
    case Kind::MirrorHeights:
        call = Call{text("transform.mirror"), {{text("angle"), 0}}, {}};
        break;
    }
    if (call)
        call->args.insert(text("about"), QJsonArray{m_point->x, m_point->y});
    return call;
}

} // namespace hobel::shell
