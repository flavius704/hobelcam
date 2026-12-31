// SPDX-License-Identifier: EUPL-1.2
#include "shell/handles.h"

#include "doc/document.h"
#include "geom/compare.h"
#include "geom/tolerance.h"

#include <QJsonArray>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace hobel::shell {
namespace {

// From the box, in pixels along both axes.
constexpr double kSizeOut = 9.0;
constexpr double kTurnOut = 23.0;
// A shorter side has no handle in its middle.
constexpr double kShortSide = 16.0;

constexpr double kStep = 15.0; // degrees
constexpr double kPerDegree = 10.0;
constexpr double kHalfTurn = 180.0;
// Without a scale of the screen to go by, nothing becomes smaller than this, in mm.
constexpr double kLeast = 0.001;

QString text(const char* latin1) {
    return QString::fromLatin1(latin1);
}

// -1, 0 or 1 from the centre of the box.
int columnOf(Anchor place) {
    return static_cast<int>(place) % 3 - 1;
}

int rowOf(Anchor place) {
    return static_cast<int>(place) / 3 - 1;
}

Anchor opposite(Anchor place) {
    return static_cast<Anchor>(kAnchors - 1 - static_cast<int>(place));
}

double degrees(geom::Vec2 way) {
    return std::atan2(way.y, way.x) * kHalfTurn / std::numbers::pi;
}

} // namespace

geom::Transform Pull::transform() const {
    return kind == Kind::Turn ? geom::Transform::rotationDegrees(angle, about)
                              : geom::Transform::scaling(factors.x, factors.y, about);
}

bool Pull::isNothing() const {
    return kind == Kind::Turn ? geom::isExactly(angle, 0.0)
                              : geom::isExactly(factors, geom::Vec2{1.0, 1.0});
}

QString Pull::command() const {
    return text(kind == Kind::Turn ? "transform.rotate" : "transform.scale");
}

QJsonObject Pull::args() const {
    QJsonObject args{{text("about"), QJsonArray{about.x, about.y}}};
    if (kind == Kind::Turn) {
        args.insert(text("angle"), angle);
    } else {
        args.insert(text("x"), factors.x);
        args.insert(text("y"), factors.y);
    }
    return args;
}

bool Handles::hasWidth() const {
    return geom::isSomething(m_box.width());
}

bool Handles::hasHeight() const {
    return geom::isSomething(m_box.height());
}

std::vector<Handles::Place> Handles::places(const Camera& camera) const {
    std::vector<Place> places{{{Handle::Kind::Point}, camera.toCanvas(m_point)}};
    const double wide = m_box.width() * camera.scale();
    const double high = m_box.height() * camera.scale();
    for (int i = 0; i < kAnchors; ++i) {
        const Anchor place = static_cast<Anchor>(i);
        const int column = columnOf(place);
        const int row = rowOf(place);
        if (column == 0 && row == 0)
            continue;
        const QPointF on = camera.toCanvas(placeOf(place, m_box));
        const QPointF out(column, -row); // the canvas counts downwards
        if (column != 0 && row != 0)
            places.push_back({{Handle::Kind::Turn, place}, on + kTurnOut * out});
        if ((column != 0 && !hasWidth()) || (row != 0 && !hasHeight()))
            continue;
        // A line has only those at its ends.
        if ((column == 0 && wide < kShortSide && hasWidth()) ||
            (row == 0 && high < kShortSide && hasHeight()))
            continue;
        places.push_back({{Handle::Kind::Size, place}, on + kSizeOut * out});
    }
    return places;
}

std::optional<Handle> Handles::at(QPointF pointer, const Camera& camera) const {
    std::optional<Handle> found;
    double nearest = std::numeric_limits<double>::infinity();
    for (const Place& place : places(camera)) {
        const QPointF way = pointer - place.at;
        const double distance = std::hypot(way.x(), way.y());
        if (geom::isExactlyLess(kReach, distance) || geom::isExactlyAtMost(nearest, distance))
            continue;
        nearest = distance;
        found = place.handle;
    }
    return found;
}

std::optional<geom::Vec2> Handles::held(const Handle& handle) const {
    switch (handle.kind) {
    case Handle::Kind::Size:
        return placeOf(handle.place, m_box);
    case Handle::Kind::Point:
        return m_point;
    case Handle::Kind::Turn:
        break;
    }
    return std::nullopt;
}

std::optional<Pull> Handles::pull(const Handle& handle, geom::Vec2 from, geom::Vec2 to, Keys keys,
                                  std::optional<double> perMm) const {
    if (handle.kind == Handle::Kind::Point)
        return std::nullopt;
    const Pull pull = handle.kind == Handle::Kind::Turn ? turn(from, to, keys.isStepped)
                                                        : size(handle.place, to, keys, perMm);
    const geom::Transform transform = pull.transform();
    const auto isBeyond = [&](geom::Vec2 corner) {
        const geom::Vec2 at = transform(corner);
        return !geom::isExactlyAtMost(std::max(std::abs(at.x), std::abs(at.y)),
                                      doc::kLargestCoordinate);
    };
    if (isBeyond(m_box.min) || isBeyond(m_box.max))
        return std::nullopt;
    return pull;
}

Pull Handles::turn(geom::Vec2 from, geom::Vec2 to, bool isStepped) const {
    // Rounded first, so that half a turn is the same one from both sides.
    const double raw = degrees(to - m_point) - degrees(from - m_point);
    double angle = isStepped ? kStep * std::round(raw / kStep) : roundedTo(raw, kPerDegree);
    // The shorter way round.
    if (geom::isExactlyLess(kHalfTurn, angle))
        angle -= 2.0 * kHalfTurn;
    else if (geom::isExactlyAtMost(angle, -kHalfTurn))
        angle += 2.0 * kHalfTurn;
    return {
        .kind = Pull::Kind::Turn, .about = m_point, .angle = roundedTo(angle, kPerDegree) + 0.0};
}

Pull Handles::size(Anchor place, geom::Vec2 to, Keys keys, std::optional<double> perMm) const {
    const geom::Vec2 held = placeOf(place, m_box);
    Pull pull{.kind = Pull::Kind::Size,
              .about = keys.isAboutPoint ? m_point : placeOf(opposite(place), m_box)};
    // Nothing along an axis on which this place says nothing.
    const auto wanted = [](int side, double was, double about, double is) -> std::optional<double> {
        if (side == 0 || geom::isSame(was, about))
            return std::nullopt;
        return (is - about) / (was - about);
    };
    // Never through the opposite place, as that would mirror.
    const auto fitted = [&](double factor, double size) {
        if (geom::isExactly(factor, 1.0))
            return 1.0; // back where it was, and that need not be a round number
        const double step = perMm ? 1.0 / *perMm : kLeast;
        const double made = perMm ? roundedTo(factor * size, *perMm) : factor * size;
        if (made < step)
            return std::min(step, size) / size;
        return perMm ? made / size : factor;
    };
    const auto x = hasWidth() ? wanted(columnOf(place), held.x, pull.about.x, to.x) : std::nullopt;
    const auto y = hasHeight() ? wanted(rowOf(place), held.y, pull.about.y, to.y) : std::nullopt;
    if (!keys.isProportional) {
        if (x)
            pull.factors.x = fitted(*x, m_box.width());
        if (y)
            pull.factors.y = fitted(*y, m_box.height());
    } else if (x || y) {
        // The larger one, so that a place that it snaps to lies on a side of the box. Of a corner
        // the longer side is rounded, as a step of the shorter one can be many of that.
        const double size = !y   ? m_box.width()
                            : !x ? m_box.height()
                                 : std::max(m_box.width(), m_box.height());
        const double both = fitted(x && (!y || *x >= *y) ? *x : *y, size);
        pull.factors = {both, both};
    }
    return pull;
}

} // namespace hobel::shell
