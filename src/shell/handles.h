// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/bounds.h"
#include "geom/transform.h"
#include "shell/camera.h"
#include "shell/transformer.h"

#include <QJsonObject>
#include <QPointF>
#include <QString>

#include <optional>
#include <vector>

namespace hobel::shell {

// What a person does to the selected objects by pulling at a handle. The picture and the command
// both come from it, so that they cannot differ.
struct Pull {
    enum class Kind { Turn, Size };
    Kind kind = Kind::Size;
    geom::Vec2 about;
    geom::Vec2 factors{1.0, 1.0}; // of a size
    double angle = 0.0;           // of a turn, in degrees to the left

    geom::Transform transform() const;
    bool isNothing() const;
    QString command() const;
    QJsonObject args() const; // all but the objects

    friend bool operator==(const Pull&, const Pull&) = default;
};

struct Handle {
    enum class Kind {
        Size, // a corner or a side
        Turn, // beyond a corner
        Point // the reference point
    };
    Kind kind = Kind::Size;
    Anchor place = Anchor::Centre; // on the box. Not for the point

    friend bool operator==(const Handle&, const Handle&) = default;
};

// The handles around the box of the selected objects. Those that size and turn are outside of it,
// so that the outline on a corner, and a reference point there, can be taken hold of too.
class Handles {
public:
    // Pixels.
    static constexpr double kReach = 7.0;

    Handles(const geom::Bounds& box, geom::Vec2 point) : m_box(box), m_point(point) {}

    struct Place {
        Handle handle;
        QPointF at; // on the canvas
    };
    // Only those that can do something and have room.
    std::vector<Place> places(const Camera& camera) const;
    std::optional<Handle> at(QPointF pointer, const Camera& camera) const;

    // The place of the drawing that the pointer holds with it, which can snap. Nothing for one
    // that turns.
    std::optional<geom::Vec2> held(const Handle& handle) const;

    struct Keys {
        bool isProportional = false;
        bool isStepped = false;    // a turn
        bool isAboutPoint = false; // a size, instead of about the opposite place
    };
    // `from` is where the place held was, or the pointer for a turn, and `to` where it is to be.
    // Sizes are whole parts of a mm, `perMm` of them, unless that is nothing. Nothing if it would
    // bring something to where no coordinates are.
    std::optional<Pull> pull(const Handle& handle, geom::Vec2 from, geom::Vec2 to, Keys keys,
                             std::optional<double> perMm) const;

    const geom::Bounds& box() const { return m_box; }
    geom::Vec2 point() const { return m_point; }

private:
    bool hasWidth() const;
    bool hasHeight() const;
    Pull turn(geom::Vec2 from, geom::Vec2 to, bool isStepped) const;
    Pull size(Anchor place, geom::Vec2 to, Keys keys, std::optional<double> perMm) const;

    geom::Bounds m_box;
    geom::Vec2 m_point;
};

} // namespace hobel::shell
