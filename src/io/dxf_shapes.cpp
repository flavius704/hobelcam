// SPDX-License-Identifier: EUPL-1.2
#include "io/dxf_shapes.h"

#include "geom/compare.h"
#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "io/import_builder.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <numbers>

namespace hobel::io {

namespace {

namespace tol = geom::tol;
using geom::Segment;
using geom::Vec2;

Vec3 operator+(Vec3 a, Vec3 b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}
Vec3 operator*(Vec3 a, double s) {
    return {a.x * s, a.y * s, a.z * s};
}
Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
double size(Vec3 a) {
    return std::hypot(a.x, a.y, a.z);
}
Vec2 fromAbove(Vec3 a) {
    return {a.x, a.y};
}

// The plane an object is drawn in, given only by the direction it faces. This is the
// "arbitrary axis algorithm" of the DXF Reference, with its limit of 1/64.
std::optional<Placement> planeFacing(Vec3 normal) {
    const double length = size(normal);
    if (!std::isfinite(length) || !(length > 0.0))
        return std::nullopt;
    Placement plane;
    plane.z = normal * (1.0 / length);
    constexpr double kNearPole = 1.0 / 64.0;
    const Vec3 side = std::abs(plane.z.x) < kNearPole && std::abs(plane.z.y) < kNearPole
                          ? Vec3{0.0, 1.0, 0.0}
                          : Vec3{0.0, 0.0, 1.0};
    const Vec3 x = cross(side, plane.z);
    plane.x = x * (1.0 / size(x));
    const Vec3 y = cross(plane.z, plane.x);
    plane.y = y * (1.0 / size(y));
    return plane;
}

// Reads the groups of a record that occur once. `sound` turns false at a value that should
// be a number and is not, or when one that must be there is missing.
class Fields {
public:
    explicit Fields(const DxfRecord& record) : m_groups(record.groups) {}

    std::optional<QByteArrayView> text(int code) const {
        const auto found = std::find_if(m_groups.begin(), m_groups.end(),
                                        [&](const DxfGroup& g) { return g.code == code; });
        return found != m_groups.end() ? std::optional(found->value) : std::nullopt;
    }
    double number(int code, std::optional<double> missing = std::nullopt) {
        const auto value = text(code);
        const auto result = value ? dxfNumber(*value) : missing;
        sound = sound && result;
        return result.value_or(0.0);
    }
    int integer(int code, int missing) {
        const auto value = text(code);
        const auto result = value ? dxfInteger(*value) : std::optional(missing);
        sound = sound && result;
        return result.value_or(missing);
    }
    // The groups `code`, `code` + 10 and `code` + 20.
    Vec3 point(int code) { return {number(code), number(code + 10), number(code + 20, 0.0)}; }
    // The plane of the object, the usual one if it names none.
    Placement plane() {
        if (!text(210))
            return {};
        const Vec3 normal{number(210), number(220, 0.0), number(230, 0.0)};
        // LibreDWG writes this for drawings from before 1994, which have no such direction.
        if (sound && geom::isExactly(normal.x, 0.0) && geom::isExactly(normal.y, 0.0) &&
            geom::isExactly(normal.z, 0.0))
            return {};
        const auto result = planeFacing(normal);
        sound = sound && result;
        return result.value_or(Placement{});
    }

    bool sound = true;

private:
    const std::vector<DxfGroup>& m_groups;
};

// The degrees from `start` to `end` counter-clockwise, above 0 and at most 360.
double sweepBetween(double start, double end) {
    double sweep = std::fmod(end - start, 360.0);
    if (sweep <= 0.0)
        sweep += 360.0;
    // An end a little more than one turn on is a rounded whole turn, and not a tiny arc.
    const double nearly = tol::kFullTurn * 180.0 / std::numbers::pi;
    return end - start > 360.0 && geom::isExactlyLess(sweep, nearly) ? 360.0 : sweep;
}

// Whether an arc is the whole circle but for rounding. A short piece of a great circle is not.
bool isWhole(double sweep, double radius) {
    const double turned = sweep * std::numbers::pi / 180.0;
    const double missing = (360.0 - sweep) * std::numbers::pi / 180.0;
    return (geom::isNothing(missing, tol::kFullTurn) &&
            geom::isNothing(missing * radius, tol::kJoinGap)) ||
           (geom::isNothing(turned, tol::kFullTurn) && geom::isNothing(turned * radius));
}

DxfShape line(Fields& fields) {
    return DxfPoints{{fields.point(10), fields.point(11)}, false};
}

DxfShape circle(Fields& fields, bool whole) {
    const Placement plane = fields.plane();
    const double radius = fields.number(40);
    fields.sound = fields.sound && radius > 0.0;
    DxfRound round{plane(fields.point(10)), plane.x * radius, plane.y * radius};
    if (!whole) {
        round.start = fields.number(50);
        round.sweep = sweepBetween(round.start, fields.number(51));
    }
    return round;
}

DxfShape ellipse(Fields& fields) {
    constexpr double kDegrees = 180.0 / std::numbers::pi;
    const Vec3 major = fields.point(11);
    const double ratio = fields.number(40);
    fields.sound = fields.sound && size(major) > 0.0 && ratio > 0.0;
    DxfRound round{fields.point(10), major, cross(fields.plane().z, major) * ratio};
    round.start = fields.number(41, 0.0) * kDegrees;
    round.sweep = sweepBetween(round.start, fields.number(42, 2.0 * std::numbers::pi) * kDegrees);
    return round;
}

DxfShape lightPolyline(Fields& fields, const DxfRecord& record, bool& width) {
    DxfOutline outline;
    outline.closed = (fields.integer(70, 0) & 1) != 0;
    const double height = fields.number(38, 0.0);
    outline.plane = fields.plane();
    outline.plane.o = outline.plane.z * height;
    width = !geom::isExactly(fields.number(43, 0.0), 0.0);
    bool hasY = true;
    for (const DxfGroup& group : record.groups) {
        if (group.code != 10 && group.code != 20 && group.code != 40 && group.code != 41 &&
            group.code != 42)
            continue;
        const auto value = dxfNumber(group.value);
        if (!value || (group.code != 10 && outline.vertices.empty())) {
            fields.sound = false;
            break;
        }
        switch (group.code) {
        case 10:
            fields.sound = fields.sound && hasY;
            hasY = false;
            outline.vertices.push_back({*value});
            break;
        case 20:
            outline.vertices.back().y = *value;
            hasY = true;
            break;
        case 42:
            outline.vertices.back().bulge = *value;
            break;
        default:
            width = width || !geom::isExactly(*value, 0.0);
        }
    }
    fields.sound = fields.sound && hasY && !outline.vertices.empty();
    return outline;
}

// Nothing for surfaces, which are written as polylines too.
std::optional<DxfShape> polyline(Fields& fields, const std::vector<DxfRecord>& vertices,
                                 bool& width) {
    constexpr int kClosed = 1, kInSpace = 8, kSurfaces = 16 | 64;
    constexpr int kSplineFrame = 16; // of a vertex: it shapes the curve and is not on it
    const int flags = fields.integer(70, 0);
    if ((flags & kSurfaces) != 0)
        return std::nullopt;
    const bool closed = (flags & kClosed) != 0;
    DxfPoints inSpace{{}, closed};
    DxfOutline outline;
    outline.closed = closed;
    outline.plane = fields.plane();
    outline.plane.o = outline.plane.z * fields.number(30, 0.0);
    // Both widths hold for the vertices that give none.
    width = !geom::isExactly(fields.number(40, 0.0), 0.0) ||
            !geom::isExactly(fields.number(41, 0.0), 0.0);
    for (const DxfRecord& record : vertices) {
        Fields vertex(record);
        if ((vertex.integer(70, 0) & kSplineFrame) != 0)
            continue;
        const Vec3 at = vertex.point(10);
        const double bulge = vertex.number(42, 0.0);
        width = width || !geom::isExactly(vertex.number(40, 0.0), 0.0) ||
                !geom::isExactly(vertex.number(41, 0.0), 0.0);
        fields.sound = fields.sound && vertex.sound;
        if ((flags & kInSpace) != 0)
            inSpace.points.push_back(at);
        else
            outline.vertices.push_back({at.x, at.y, bulge});
    }
    if ((flags & kInSpace) != 0) {
        fields.sound = fields.sound && !inSpace.points.empty();
        return inSpace;
    }
    fields.sound = fields.sound && !outline.vertices.empty();
    return outline;
}

// Many files, above all those made from DWG, hold only the points that the curve goes through.
// AutoCAD draws a cubic with an even curvature through them, and its parameter runs with the
// distances between them. The files it writes itself show this, as they have both.
void goThrough(DxfSpline& spline, std::vector<Vec3> points, const Vec3& first, const Vec3& last) {
    const auto twice = [](const Vec3& a, const Vec3& b) {
        return geom::isExactly(a.x, b.x) && geom::isExactly(a.y, b.y) && geom::isExactly(a.z, b.z);
    };
    points.erase(std::unique(points.begin(), points.end(), twice), points.end());
    if (spline.closed && points.size() > 1 && twice(points.back(), points.front()))
        points.pop_back();
    if (points.size() < 2)
        return;
    const std::size_t n = points.size();
    std::vector<double> steps;
    for (std::size_t i = 0; i + (spline.closed ? 0 : 1) < n; ++i)
        steps.push_back(size(points[(i + 1) % n] + points[i] * -1.0));
    const auto slopes = [&](double Vec3::* axis) {
        std::vector<double> values;
        for (const Vec3& point : points)
            values.push_back(point.*axis);
        if (spline.closed)
            return geom::slopesAround(values, steps);
        // The files give directions, and 0, 0, 0 for none.
        const auto end = [&](const Vec3& along) -> std::optional<double> {
            const double length = size(along);
            return length > 0.0 ? std::optional(along.*axis / length) : std::nullopt;
        };
        return geom::slopesThrough(values, steps, end(first), end(last));
    };
    const std::vector<double> x = slopes(&Vec3::x);
    const std::vector<double> y = slopes(&Vec3::y);
    const std::vector<double> z = slopes(&Vec3::z);
    const auto along = [&](std::size_t i, double step) {
        return Vec3{x[i], y[i], z[i]} * (step / 3.0);
    };
    spline.curve.degree = 3;
    spline.curve.weights.clear();
    spline.curve.knots.assign(4, 0.0);
    spline.points = {points.front()};
    // Each piece has all the knots it needs of its own, so their distances do not count here.
    for (std::size_t i = 0; i < steps.size(); ++i) {
        const std::size_t next = (i + 1) % n;
        spline.points.push_back(points[i] + along(i, steps[i]));
        spline.points.push_back(points[next] + along(next, -steps[i]));
        spline.points.push_back(points[next]);
        spline.curve.knots.insert(spline.curve.knots.end(), 3, static_cast<double>(i + 1));
    }
    spline.curve.knots.push_back(spline.curve.knots.back());
}

DxfShape spline(Fields& fields, const DxfRecord& record) {
    DxfSpline result;
    result.closed = (fields.integer(70, 0) & 1) != 0;
    result.curve.degree = fields.integer(71, 3);
    std::vector<Vec3> through;
    for (const DxfGroup& group : record.groups) {
        const bool ofPoint = group.code == 20 || group.code == 30;
        const bool ofThrough = group.code == 21 || group.code == 31;
        if (!ofPoint && !ofThrough && group.code != 10 && group.code != 11 && group.code != 40 &&
            group.code != 41)
            continue;
        const auto value = dxfNumber(group.value);
        if (!value || (ofPoint && result.points.empty()) || (ofThrough && through.empty())) {
            fields.sound = false;
            break;
        }
        switch (group.code) {
        case 10:
            result.points.push_back({*value});
            break;
        case 20:
            result.points.back().y = *value;
            break;
        case 30:
            result.points.back().z = *value;
            break;
        case 11:
            through.push_back({*value});
            break;
        case 21:
            through.back().y = *value;
            break;
        case 31:
            through.back().z = *value;
            break;
        case 40:
            result.curve.knots.push_back(*value);
            break;
        default:
            result.curve.weights.push_back(*value);
        }
    }
    const auto direction = [&](int code) {
        return Vec3{fields.number(code, 0.0), fields.number(code + 10, 0.0),
                    fields.number(code + 20, 0.0)};
    };
    if (result.points.empty())
        goThrough(result, std::move(through), direction(12), direction(13));
    fields.sound = fields.sound && !result.points.empty();
    return result;
}

DxfShape insert(Fields& fields) {
    DxfInsert result;
    const auto block = fields.text(2);
    fields.sound = fields.sound && block && !block->trimmed().isEmpty();
    result.block = block ? block->trimmed().toByteArray() : QByteArray();
    const Vec2 along = geom::directionDegrees(fields.number(50, 0.0));
    Placement turned;
    turned.x = {along.x, along.y, 0.0};
    turned.y = {-along.y, along.x, 0.0};
    turned.o = fields.point(10);
    const Placement standing = compose(fields.plane(), turned);
    result.place = standing;
    result.place.x = standing.x * fields.number(41, 1.0);
    result.place.y = standing.y * fields.number(42, 1.0);
    result.place.z = standing.z * fields.number(43, 1.0);
    // No copies would be nothing to see, and some programs write 0 for 1.
    result.columns = std::max(1, fields.integer(70, 1));
    result.rows = std::max(1, fields.integer(71, 1));
    // The scale is of the block, not of the distances between copies.
    result.column = standing.x * fields.number(44, 0.0);
    result.row = standing.y * fields.number(45, 0.0);
    return result;
}

// ---- Outlines

void connect(const std::vector<Segment>& segments, bool closed, DxfDrawn& result) {
    CleanContour clean = cleanContour(segments, closed);
    result.tinyPieces += clean.tinyPieces;
    result.contour = std::move(clean.contour);
    if (!result.contour)
        result.fault = clean.vanished ? DxfDrawn::Fault::Vanished : DxfDrawn::Fault::Invalid;
}

// What the heights of the points of an object say.
class Heights {
public:
    void add(double z) {
        m_low = std::min(m_low, z);
        m_high = std::max(m_high, z);
    }
    void tell(DxfDrawn& result) const {
        result.tilted = geom::isSomething(m_high - m_low);
        result.raised = !result.tilted && geom::isSomething(std::abs(m_low));
    }

private:
    double m_low = std::numeric_limits<double>::infinity();
    double m_high = -std::numeric_limits<double>::infinity();
};

void draw(const DxfPoints& shape, const Placement& place, DxfDrawn& result) {
    std::vector<Vec2> points;
    points.reserve(shape.points.size());
    Heights heights;
    for (const Vec3 p : shape.points) {
        const Vec3 at = place(p);
        heights.add(at.z);
        points.push_back(fromAbove(at));
    }
    heights.tell(result);
    std::vector<Segment> segments;
    segments.reserve(points.size());
    for (std::size_t i = 1; i < points.size(); ++i)
        segments.push_back(Segment::line(points[i - 1], points[i]));
    if (shape.closed && points.back() != points.front())
        segments.push_back(Segment::line(points.back(), points.front()));
    connect(segments, shape.closed, result);
}

void draw(const DxfOutline& shape, const Placement& place, DxfDrawn& result) {
    const Placement plane = compose(place, shape.plane);
    const geom::Transform toSheet{plane.x.x, plane.x.y, plane.y.x, plane.y.y, plane.o.x, plane.o.y};
    if (!toSheet.inverse()) {
        result.fault = DxfDrawn::Fault::EdgeOn;
        return;
    }
    Heights heights;
    for (const auto& vertex : shape.vertices)
        heights.add(plane({vertex.x, vertex.y, 0.0}).z);
    heights.tell(result);
    std::vector<Segment> segments;
    segments.reserve(shape.vertices.size());
    const auto add = [&](const DxfOutline::Vertex& from, const DxfOutline::Vertex& to) {
        const Segment segment = Segment::arc({from.x, from.y}, {to.x, to.y}, from.bulge);
        const std::vector<Segment> parts = segment.transformed(toSheet);
        segments.insert(segments.end(), parts.begin(), parts.end());
    };
    for (std::size_t i = 1; i < shape.vertices.size(); ++i)
        add(shape.vertices[i - 1], shape.vertices[i]);
    const auto& first = shape.vertices.front();
    const auto& last = shape.vertices.back();
    // Many programs repeat the first vertex at the end of a closed one.
    if (shape.closed && (!geom::isExactly(first.x, last.x) || !geom::isExactly(first.y, last.y)))
        add(last, first);
    connect(segments, shape.closed, result);
}

void draw(const DxfRound& shape, const Placement& place, DxfDrawn& result) {
    const Vec3 u = place.applyToVector(shape.u);
    const Vec3 v = place.applyToVector(shape.v);
    const Vec3 centre = place(shape.centre);
    // A circle of the true size is mapped, not one of radius 1: tolerances are lengths.
    const double radius = std::max(size(u), size(v));
    const geom::Transform toSheet{u.x / radius, u.y / radius, v.x / radius,
                                  v.y / radius, centre.x,     centre.y};
    if (!std::isfinite(radius) || !(radius > 0.0)) {
        result.fault = DxfDrawn::Fault::Invalid;
        return;
    }
    if (!toSheet.inverse()) {
        result.fault = DxfDrawn::Fault::EdgeOn;
        return;
    }
    Heights heights;
    heights.add(centre.z);
    heights.add(centre.z + std::hypot(u.z, v.z));
    heights.tell(result);
    const bool whole = isWhole(shape.sweep, radius);
    const auto contour = whole ? geom::ellipseOutline({}, radius, radius, toSheet)
                               : geom::arcPath({}, radius, shape.start, shape.sweep);
    if (!contour) {
        result.fault = DxfDrawn::Fault::Invalid;
        return;
    }
    connect(whole ? contour->segments() : contour->transformed(toSheet).segments(), whole, result);
}

void draw(const DxfSpline& shape, const Placement& place, std::size_t mostSegments,
          DxfDrawn& result) {
    // The control points of a spline can be mapped in place of the curve.
    geom::BSpline curve = shape.curve;
    curve.points.reserve(shape.points.size());
    Heights heights;
    for (const Vec3 p : shape.points) {
        const Vec3 at = place(p);
        heights.add(at.z);
        curve.points.push_back(fromAbove(at));
    }
    heights.tell(result);
    const auto segments = geom::segmentsOf(curve, mostSegments);
    if (!segments) {
        result.fault = DxfDrawn::Fault::Invalid;
        return;
    }
    // The file says that it is closed, so its ends may differ by what rounding in a file with
    // few digits leaves. Ends further apart have a gap in the drawing too.
    const bool closed = shape.closed && geom::isSame(segments->front().start(),
                                                     segments->back().end(), tol::kJoinGap);
    connect(*segments, closed, result);
}

} // namespace

Vec3 Placement::operator()(Vec3 p) const {
    return applyToVector(p) + o;
}

Vec3 Placement::applyToVector(Vec3 v) const {
    return x * v.x + y * v.y + z * v.z;
}

Placement compose(const Placement& second, const Placement& first) {
    return {second.applyToVector(first.x), second.applyToVector(first.y),
            second.applyToVector(first.z), second(first.o)};
}

DxfColour dxfColour(const DxfRecord& record) {
    Fields fields(record);
    DxfColour colour;
    // A colour that cannot be read is no reason to leave an object out.
    if (const auto index = fields.text(62)) {
        // The number of a layer that is switched off is negative.
        const int number = dxfInteger(*index).value_or(0);
        if (number >= -255 && number != 0 && number <= 255)
            colour.index = std::abs(number);
    }
    if (const auto rgb = fields.text(420)) {
        const auto number = dxfInteger(*rgb);
        if (number && *number >= 0)
            colour.rgb = *number & 0xffffff;
    }
    return colour;
}

DxfObject dxfObject(const DxfRecord& record, const std::vector<DxfRecord>& vertices) {
    Fields fields(record);
    DxfObject object;
    object.kind = record.kind.toByteArray();
    if (const auto layer = fields.text(8); layer && !layer->trimmed().isEmpty())
        object.layer = layer->trimmed().toByteArray();
    object.colour = dxfColour(record);
    object.hidden = dxfInteger(fields.text(60).value_or("0")).value_or(0) == 1;
    object.paper = dxfInteger(fields.text(67).value_or("0")).value_or(0) == 1;
    object.thickness =
        !geom::isExactly(dxfNumber(fields.text(39).value_or("0")).value_or(0.0), 0.0);
    object.weight = static_cast<qint64>(record.groups.size() + vertices.size() + 1);

    if (record.kind == "LINE") {
        object.shape = line(fields);
    } else if (record.kind == "CIRCLE") {
        object.shape = circle(fields, true);
    } else if (record.kind == "ARC") {
        object.shape = circle(fields, false);
    } else if (record.kind == "ELLIPSE") {
        object.shape = ellipse(fields);
    } else if (record.kind == "LWPOLYLINE") {
        object.shape = lightPolyline(fields, record, object.width);
    } else if (record.kind == "POLYLINE") {
        auto shape = polyline(fields, vertices, object.width);
        if (!shape)
            return object;
        object.shape = *std::move(shape);
    } else if (record.kind == "SPLINE") {
        object.shape = spline(fields, record);
    } else if (record.kind == "INSERT") {
        object.shape = insert(fields);
    } else {
        return object;
    }
    object.fault = fields.sound ? DxfObject::Fault::None : DxfObject::Fault::Invalid;
    return object;
}

DxfDrawn drawn(const DxfShape& shape, const Placement& place, std::size_t mostSegments) {
    DxfDrawn result;
    if (const auto* points = std::get_if<DxfPoints>(&shape))
        draw(*points, place, result);
    else if (const auto* outline = std::get_if<DxfOutline>(&shape))
        draw(*outline, place, result);
    else if (const auto* round = std::get_if<DxfRound>(&shape))
        draw(*round, place, result);
    else if (const auto* curve = std::get_if<DxfSpline>(&shape))
        draw(*curve, place, mostSegments, result);
    return result;
}

} // namespace hobel::io
