// SPDX-License-Identifier: EUPL-1.2
#include "corners.h"
#include "limits.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <random>
#include <utility>

namespace oracle {
namespace {
using namespace limits;
constexpr double pi = std::numbers::pi;
// Closes the seams between neighbouring pieces. Far below every band.
constexpr double seam = 1e-9;

Point operator+(Point a, Point b) {
    return {a.x + b.x, a.y + b.y};
}
Point operator-(Point a, Point b) {
    return {a.x - b.x, a.y - b.y};
}
Point operator*(Point a, double s) {
    return {a.x * s, a.y * s};
}
double dot(Point a, Point b) {
    return a.x * b.x + a.y * b.y;
}
double cross(Point a, Point b) {
    return a.x * b.y - a.y * b.x;
}
double length(Point a) {
    return std::sqrt(dot(a, a));
}
Point unit(Point a) {
    const double n = length(a);
    return n > 0 ? a * (1 / n) : a;
}
Point left(Point a) {
    return {-a.y, a.x};
}
Point turned(Point a, double angle) {
    return a * std::cos(angle) + left(a) * std::sin(angle);
}
double angleBetween(Point a, Point b) {
    return std::atan2(cross(a, b), dot(a, b));
}
// Counter-clockwise from a to b, 0 to 2 pi.
double around(Point a, Point b) {
    const double angle = angleBetween(a, b);
    return angle < 0 ? angle + 2 * pi : angle;
}
bool valid(Point p) {
    return std::abs(p.x) <= maxCoordinate && std::abs(p.y) <= maxCoordinate;
}

struct Box {
    Point low{maxCoordinate, maxCoordinate}, high{-maxCoordinate, -maxCoordinate};
    void add(Point p) {
        low = {std::min(low.x, p.x), std::min(low.y, p.y)};
        high = {std::max(high.x, p.x), std::max(high.y, p.y)};
    }
    void grow(double d) {
        low = low - Point{d, d};
        high = high + Point{d, d};
    }
    bool holds(Point p) const {
        return p.x >= low.x && p.x <= high.x && p.y >= low.y && p.y <= high.y;
    }
};

// A line, an arc or a cubic with everything that is asked about it. Travel is from a to b.
struct Edge {
    Segment::Kind kind{};
    Point a{}, b{}, u{}, v{};
    double bulge = 0;
    Point centre{};
    double radius = 0;
    // Cubics: points on the curve at even steps of the parameter, with unit tangents.
    std::vector<Point> at, along;
    // Boxes of every kStride steps, so that most of a cubic can be passed over.
    static constexpr std::size_t kStride = 16;
    std::vector<Box> runs;
    std::vector<double> bends, lengths, before;
    double whole = 0;
    // The longest that a line of the tolerance may be in each of the runs.
    std::vector<double> over;
    // How far the direction of a line that replaces an end may be off.
    double startSlack = 0, endSlack = 0;

    bool prepare() {
        if (!valid(a) || !valid(b))
            return false;
        if (kind == Segment::Kind::line)
            return length(b - a) > 0;
        if (kind == Segment::Kind::arc) {
            if (!std::isfinite(bulge) || bulge == 0 || !(length(b - a) > 0))
                return false;
            centre = (a + b) * 0.5 + left(b - a) * ((1 - bulge * bulge) / (4 * bulge));
            radius = length(b - a) * (1 + bulge * bulge) / (4 * std::abs(bulge));
            return true;
        }
        if (!valid(u) || !valid(v))
            return false;
        // Chords between even steps stay within |second derivative| / (8 n^2).
        const double second = 6 * std::max(length(a - u * 2 + v), length(u - v * 2 + b));
        const double wanted = std::ceil(std::sqrt(second / (8 * flat)));
        if (!(wanted <= maxCubicSteps))
            return false;
        const int n = std::max(8, static_cast<int>(wanted));
        for (int i = 0; i <= n; ++i) {
            const double t = double(i) / n, s = 1 - t;
            at.push_back(a * (s * s * s) + u * (3 * s * s * t) + v * (3 * s * t * t) +
                         b * (t * t * t));
            along.push_back(unit((u - a) * (s * s) + (v - u) * (2 * s * t) + (b - v) * (t * t)));
        }
        // A handle on its end point leaves the direction to the next control point.
        const auto first = [](std::initializer_list<Point> rays) {
            for (Point r : rays)
                if (length(r) > seam)
                    return unit(r);
            return Point{};
        };
        along.front() = first({u - a, v - a, b - a});
        along.back() = first({b - v, b - u, b - a});
        at.front() = a;
        at.back() = b;
        measureSteps();
        return length(along.front()) > 0;
    }
    void measureSteps() {
        runs.clear();
        bends.clear();
        lengths.clear();
        before.clear();
        whole = 0;
        for (std::size_t i = 0; i + 1 < at.size(); ++i) {
            if (i % kStride == 0)
                runs.emplace_back();
            runs.back().add(at[i]);
            runs.back().add(at[i + 1]);
            bends.push_back(angleBetween(along[i], along[i + 1]));
            before.push_back(whole);
            lengths.push_back(length(at[i + 1] - at[i]));
            whole += lengths.back();
        }
        over.assign(runs.size(), 0);
        for (std::size_t i = 0; i < bends.size(); ++i)
            over[i / kStride] = std::max(over[i / kStride], std::min(whole, longest(i)));
    }
    double longest(std::size_t i) const {
        return bends[i] == 0 ? whole : 1.5 * std::sqrt(8 * curve * lengths[i] / std::abs(bends[i]));
    }
    double sweep() const { return 4 * std::atan(bulge); }
    double size() const {
        if (kind == Segment::Kind::line)
            return length(b - a);
        if (kind == Segment::Kind::arc)
            return radius * std::abs(sweep());
        return whole;
    }
    // Position and direction of travel at a share of the edge.
    std::pair<Point, Point> look(double t) const {
        if (kind == Segment::Kind::line)
            return {a + (b - a) * t, unit(b - a)};
        if (kind == Segment::Kind::arc) {
            const Point ray = turned(a - centre, sweep() * t);
            return {centre + ray, unit(left(ray)) * (bulge > 0 ? 1. : -1.)};
        }
        const double x = t * double(at.size() - 1);
        const auto i = std::min(at.size() - 2, static_cast<std::size_t>(x));
        const double f = x - double(i);
        return {at[i] + (at[i + 1] - at[i]) * f, unit(along[i] + (along[i + 1] - along[i]) * f)};
    }
    // Parity along a ray to the right. An arc counts as its chord, and once
    // more for a point between the chord and the arc.
    bool flips(Point p) const {
        const auto passes = [p](Point s, Point e) {
            return (s.y > p.y) != (e.y > p.y) &&
                   p.x < s.x + (p.y - s.y) * (e.x - s.x) / (e.y - s.y);
        };
        if (kind == Segment::Kind::cubic) {
            bool odd = false;
            for (std::size_t k = 0; k < runs.size(); ++k) {
                if (p.y < runs[k].low.y || p.y > runs[k].high.y || p.x > runs[k].high.x)
                    continue;
                const std::size_t from = k * kStride, to = std::min(from + kStride, at.size() - 1);
                for (std::size_t i = from; i < to; ++i)
                    odd ^= passes(at[i], at[i + 1]);
            }
            return odd;
        }
        const bool odd = passes(a, b);
        if (kind == Segment::Kind::arc && length(p - centre) < radius) {
            // The side of the chord has to be told as above, also for points on it.
            const bool level = (a.y > p.y) == (b.y > p.y);
            const double h = cross(b - a, p - a);
            const bool onLeft = !level ? odd == (b.y > a.y) : h != 0 ? h > 0 : b.x > a.x;
            return odd != (onLeft == (bulge < 0));
        }
        return odd;
    }
    void reverse() {
        std::swap(a, b);
        std::swap(u, v);
        bulge = -bulge;
        std::reverse(at.begin(), at.end());
        std::reverse(along.begin(), along.end());
        for (Point& t : along)
            t = t * -1;
        measureSteps();
    }
    void addTo(Box& box) const {
        if (kind == Segment::Kind::arc) {
            for (int i = 0; i <= 32; ++i)
                box.add(look(i / 32.).first);
        } else if (kind == Segment::Kind::cubic) {
            for (Point p : at)
                box.add(p);
        } else {
            box.add(a);
            box.add(b);
        }
    }
};
using Loop = std::vector<Edge>;

bool build(const Region& region, std::vector<Loop>& loops) {
    std::size_t count = 0;
    for (const auto& contour : region) {
        Loop loop;
        Point p = contour.start;
        for (const auto& s : contour.segments) {
            Edge e;
            e.kind = s.kind;
            e.a = p;
            e.b = s.end;
            e.u = s.first;
            e.v = s.second;
            e.bulge = s.bulge;
            if (!e.prepare() || ++count > maxEdges)
                return false;
            loop.push_back(std::move(e));
            p = s.end;
        }
        if (loop.empty() || p.x != contour.start.x || p.y != contour.start.y)
            return false;
        loops.push_back(std::move(loop));
    }
    return true;
}

bool inside(const std::vector<Loop>& loops, Point p) {
    bool odd = false;
    for (const auto& loop : loops)
        for (const auto& e : loop)
            odd ^= e.flips(p);
    return odd;
}

// What one corner adds: a sector, or a convex polygon.
struct Piece {
    Point c, from;
    double turn; // Signed, from the first normal to the second.
    bool certain;
    std::vector<Point> polygon;
};

class Definition {
public:
    double band = exactBand;
    double d;
    Side side;
    Corners corners;
    std::vector<Loop> loops;
    std::vector<Piece> pieces;
    std::vector<std::vector<Box>> boxes;
    std::array<Point, 8> ring{};

    Definition(double distance, Side to, Corners kind) : d(distance), side(to), corners(kind) {}

    bool prepare(const Region& source) {
        if (!(d > 0) || !(d <= maxCoordinate) || !build(source, loops))
            return false;
        for (auto& loop : loops) {
            const Edge& longest =
                *std::max_element(loop.begin(), loop.end(),
                                  [](const Edge& x, const Edge& y) { return x.size() < y.size(); });
            const auto [m, along] = longest.look(0.5123);
            const Point n = left(along) * std::min(10 * band, longest.size() * 1e-3);
            const bool l = inside(loops, m + n), r = inside(loops, m - n);
            if (l == r)
                return false;
            if (r) {
                std::reverse(loop.begin(), loop.end());
                for (Edge& e : loop)
                    e.reverse();
            }
        }
        // From here on the material is on the left of every edge.
        for (auto& loop : loops) {
            boxes.emplace_back();
            for (auto& e : loop) {
                if (e.kind == Segment::Kind::cubic) {
                    band = limits::band;
                    e.startSlack = wedgeAngle(e, true);
                    e.endSlack = wedgeAngle(e, false);
                }
                Box box;
                e.addTo(box);
                box.grow(d * 1.01 + band + 0.01 * e.size());
                boxes.back().push_back(box);
            }
        }
        for (std::size_t i = 0; i < ring.size(); ++i)
            ring[i] = turned({band, 0}, 0.1 + double(i) * pi / 4);
        findCorners();
        return true;
    }

    // Unit vector to the side to which edges move.
    Point normal(Point along) const {
        return side == Side::outwards ? left(along) * -1 : left(along);
    }

    // Lower and upper answer, equal but for what the definition leaves open.
    std::pair<bool, bool> at(Point p) const {
        bool low = false, high = false;
        for (std::size_t i = 0; i < loops.size() && !low; ++i)
            for (std::size_t j = 0; j < loops[i].size() && !low; ++j)
                if (boxes[i][j].holds(p))
                    swept(loops[i][j], p, low, high);
        for (const auto& piece : pieces) {
            if (low)
                break;
            if ((piece.certain || !high) && inPiece(piece, p))
                (piece.certain ? low : high) = true;
        }
        high |= low;
        const bool in = inside(loops, p);
        if (side == Side::outwards)
            return {in || low, in || high};
        return {in && !high, in && !low};
    }

    // Asked at the point and around it, so that nothing is said within the band
    // of an edge of the expected shape.
    Cover answer(Point p) const {
        const auto [low, high] = at(p);
        if (low != high)
            return Cover::open;
        for (std::size_t i = 0; i < ring.size(); ++i) {
            const auto [l, h] = at(p + ring[i]);
            if (l != low || h != low)
                return Cover::open;
        }
        return low ? Cover::yes : Cover::no;
    }

private:
    void swept(const Edge& e, Point p, bool& low, bool& high) const {
        if (e.kind == Segment::Kind::line) {
            const Point along = unit(e.b - e.a), q = p - e.a;
            const double s = dot(q, along), h = dot(q, normal(along));
            low |= s >= -seam && s <= length(e.b - e.a) + seam && h >= -seam && h <= d + seam;
        } else if (e.kind == Segment::Kind::arc) {
            const Point q = p - e.centre;
            const double r = length(q);
            const bool away = (e.bulge > 0) == (side == Side::outwards);
            const double least = away ? e.radius : std::max(0., e.radius - d);
            const double most = away ? e.radius + d : e.radius;
            if (r < least - seam || r > most + seam)
                return;
            const Point start = e.a - e.centre;
            const double angle = e.bulge > 0 ? around(start, q) : around(q, start);
            const double slack = seam / std::max(r, seam);
            low |= angle <= std::abs(e.sweep()) + slack || angle >= 2 * pi - slack;
        } else {
            sweptByCubic(e, p, low, high);
        }
    }

    // Low is the exact sweep of the curve: where p lies at a right angle to it. High adds
    // what any chain of lines within the tolerance could sweep besides.
    void sweptByCubic(const Edge& e, Point p, bool& low, bool& high) const {
        const bool wedge = inWedge(e, p);
        high |= wedge;
        const std::size_t n = e.at.size() - 1;
        for (std::size_t i = 0; i < n; ++i) {
            if (i % Edge::kStride == 0) {
                Box box = e.runs[i / Edge::kStride];
                box.grow(1.01 * d + e.over[i / Edge::kStride] + curve);
                if (!box.holds(p)) {
                    i += Edge::kStride - 1;
                    continue;
                }
            }
            const Point step = e.at[i + 1] - e.at[i];
            const double len = e.lengths[i];
            const double bend = e.bends[i];
            // Towards the centre a long chord reaches past the sweep of the curve
            // itself, once the distance is more than the radius.
            const bool bent = (bend > 0) == (side == Side::inwards) && bend != 0;
            const double f = dot(p - e.at[i], e.along[i]);
            const double g = dot(p - e.at[i + 1], e.along[i + 1]);
            if (!wedge && (f >= -seam) != (g > seam)) {
                const double t = f == g ? 0.5 : std::clamp(f / (f - g), 0., 1.);
                const Point foot = e.at[i] + step * t;
                const Point n0 = normal(unit(e.along[i] + (e.along[i + 1] - e.along[i]) * t));
                const double h = dot(p - foot, n0);
                // Farther than two radii past a bend the lines that follow it leave gaps
                // between what they sweep, wherever they happen to end.
                const bool gaps = bent && h * std::abs(bend) > 1.9 * len;
                if (h >= -flat && h <= d) {
                    if (!gaps) {
                        low = true;
                        return;
                    }
                    high = true;
                }
            }
            if (len > 0 && bent && !high) {
                const double longest = e.longest(i);
                const Point along = step * (1 / len);
                const double s = dot(p - e.at[i], along);
                const double h = dot(p - e.at[i], normal(along));
                high = h >= -curve && h <= d + curve && s >= -std::min(longest, e.before[i]) &&
                       s <= len + std::min(longest, e.whole - e.before[i] - len);
            }
        }
    }

    // The line that replaces the end of a cubic has not quite its direction.
    bool inWedge(const Edge& e, Point p) const {
        for (bool start : {true, false}) {
            const Point c = start ? e.a : e.b;
            const Point q = p - c;
            const double r = length(q);
            if (r > d + curve)
                continue;
            const Point along = start ? e.along.front() : e.along.back();
            if (std::abs(angleBetween(normal(along), q)) <= (start ? e.startSlack : e.endSlack))
                return true;
        }
        return false;
    }
    static double wedgeAngle(const Edge& e, bool start) {
        const auto n = e.at.size();
        const auto pick = [&](std::size_t i) { return e.at[start ? i : n - 1 - i]; };
        const Point along = start ? e.along.front() : e.along.back() * -1;
        double widest = 0;
        for (std::size_t i = 1; i < n; ++i) {
            const Point chord = unit(pick(i) - pick(0));
            double off = 0;
            for (std::size_t j = 1; j < i; ++j)
                off = std::max(off, std::abs(cross(chord, pick(j) - pick(0))));
            if (off > curve)
                break;
            widest = std::max(widest, std::abs(angleBetween(along, chord)));
        }
        return 1.2 * widest + 1e-6;
    }

    static bool inPolygon(const std::vector<Point>& polygon, Point p) {
        bool ccw = true, cw = true;
        for (std::size_t i = 0; i < polygon.size(); ++i) {
            const Point a = polygon[i], b = polygon[(i + 1) % polygon.size()];
            const double h = cross(unit(b - a), p - a);
            ccw &= h >= -seam;
            cw &= h <= seam;
        }
        return ccw || cw;
    }
    bool inPiece(const Piece& piece, Point p) const {
        if (corners != Corners::round)
            return inPolygon(piece.polygon, p);
        const Point q = p - piece.c;
        const double angle = angleBetween(piece.from, q) * (piece.turn < 0 ? -1 : 1);
        return length(q) <= d + seam && angle >= 0 && angle <= std::abs(piece.turn);
    }

    // One edge that comes to the point (in) or leaves it.
    struct Ray {
        const Edge* edge;
        bool in;
        Point travel; // Direction of travel at the point.
        Point peek;   // A little way along, which orders rays that start alike.
        int pass;     // The same number for the two that the contour joins.
    };

    void addPiece(Point c, const Ray& in, const Ray& out, bool certain) {
        double t = angleBetween(in.travel, out.travel);
        // Nearly straight back: the directions cannot tell a spike from a slit.
        if (std::abs(t) > pi - 0.05)
            t = around(out.peek, in.peek) < pi ? std::abs(t) : -std::abs(t);
        // Material is on the left, so a turn to the left points out.
        if (side == Side::outwards ? t <= 0 : t >= 0)
            return;
        Piece piece{c, normal(in.travel), t, certain, {}};
        const Point a = c + piece.from * d, b = c + normal(out.travel) * d;
        piece.polygon = {c, a};
        const double half = std::abs(t) / 2;
        if (corners == Corners::sharp) {
            const Point middle = turned(piece.from, t / 2);
            if (1 / reach <= std::cos(half)) {
                piece.polygon.push_back(c + middle * (d / std::cos(half)));
            } else {
                const double on = (reach - std::cos(half)) * d / std::sin(half);
                piece.polygon.push_back(a + in.travel * on);
                piece.polygon.push_back(b - out.travel * on);
            }
        }
        piece.polygon.push_back(b);
        pieces.push_back(std::move(piece));
    }

    void findCorners() {
        std::vector<Point> done;
        for (const auto& loop : loops)
            for (const auto& edge : loop) {
                const Point c = edge.a;
                if (std::any_of(done.begin(), done.end(),
                                [c](Point o) { return length(o - c) <= touch; }))
                    continue;
                done.push_back(c);
                cornersAt(c);
            }
    }

    void cornersAt(Point c) {
        std::vector<Ray> rays;
        int pass = 0;
        double shortest = maxCoordinate;
        for (const auto& loop : loops)
            for (std::size_t i = 0; i < loop.size(); ++i) {
                const Edge& e = loop[i];
                const Edge& next = loop[(i + 1) % loop.size()];
                if (length(e.b - c) <= touch) {
                    rays.push_back({&e, true, e.look(1).second, {}, pass});
                    rays.push_back({&next, false, next.look(0).second, {}, pass++});
                    shortest = std::min({shortest, e.size(), next.size()});
                } else if (length(e.a - c) > touch) {
                    if (const double t = passes(e, c); t > 0) {
                        const Point along = e.look(t).second;
                        rays.push_back({&e, true, along, {}, pass});
                        rays.push_back({&e, false, along, {}, pass++});
                        shortest = std::min(shortest, e.size() * std::min(t, 1 - t));
                    }
                }
            }
        for (Ray& r : rays) {
            const double whole = r.edge->size(), s = 0.01 * shortest / whole;
            double t = r.in ? 1 : 0;
            if (length((r.in ? r.edge->b : r.edge->a) - c) > touch)
                t = passes(*r.edge, c);
            r.peek = r.edge->look(std::clamp(r.in ? t - s : t + s, 0., 1.)).first - c;
        }
        // Several contours in one point: the text does not say which two edges make the corner.
        // Either those that follow each other along a contour, or those with nothing
        // between them. Only what is a corner both ways is certain.
        for (const Ray& in : rays) {
            if (!in.in)
                continue;
            const Ray* follows = nullptr;
            const Ray* beside = nullptr;
            double least = 4 * pi;
            for (const Ray& out : rays) {
                if (out.in)
                    continue;
                if (out.pass == in.pass)
                    follows = &out;
                const double gap =
                    side == Side::outwards ? around(in.peek, out.peek) : around(out.peek, in.peek);
                if (gap < least) {
                    least = gap;
                    beside = &out;
                }
            }
            addPiece(c, in, *follows, follows == beside);
            if (follows != beside)
                addPiece(c, in, *beside, false);
        }
    }

    // The share of the edge at which it passes the point, or -1. Not for cubics.
    static double passes(const Edge& e, Point c) {
        double t = -1;
        if (e.kind == Segment::Kind::line) {
            t = dot(c - e.a, e.b - e.a) / dot(e.b - e.a, e.b - e.a);
        } else if (e.kind == Segment::Kind::arc) {
            const Point start = e.a - e.centre, q = c - e.centre;
            t = (e.bulge > 0 ? around(start, q) : around(q, start)) / std::abs(e.sweep());
        }
        return t > 0 && t < 1 && length(e.look(t).first - c) <= touch ? t : -1;
    }
};

constexpr Report good{Verdict::pass, "sampled checks passed"};
constexpr Report unknown{Verdict::inconclusive, "invalid fixture or sampling budget exceeded"};
} // namespace

Cover covers(const Region& source, double distance, Side side, Corners corners, Point point) {
    Definition want(distance, side, corners);
    return want.prepare(source) ? want.answer(point) : Cover::open;
}

Report offsetCorners(const Region& source, double distance, Side side, Corners corners,
                     const Region& result) {
    Definition want(distance, side, corners);
    std::vector<Loop> got;
    if (!want.prepare(source) || !build(result, got))
        return unknown;

    // Points to look beside, with the direction across.
    std::vector<std::pair<Point, Point>> spots;
    Box box;
    const auto follow = [&](const Edge& e, double by, int count) {
        for (int i = 0; i < count; ++i) {
            const auto [p, along] = e.look((i + 0.5) / count);
            const Point n = want.normal(along);
            spots.push_back({p + n * by, n});
            box.add(p + n * by);
        }
    };
    const auto many = [](const Edge& e) {
        return e.kind == Segment::Kind::line ? 12 : e.kind == Segment::Kind::arc ? 24 : 96;
    };
    // What follows a curve or goes around it comes in many short edges.
    std::size_t edges = 0;
    for (const auto& loop : got)
        edges += loop.size();
    const auto few = [&](const Edge& e) { return edges > 60 ? 3 : many(e); };
    for (const auto& loop : got)
        for (const auto& e : loop) {
            e.addTo(box);
            follow(e, 0, few(e));
        }
    for (const auto& loop : want.loops)
        for (const auto& e : loop) {
            e.addTo(box);
            follow(e, 0, many(e));
            follow(e, distance, many(e));
        }
    for (const auto& piece : want.pieces) {
        const auto& polygon = piece.polygon;
        Point sum{};
        for (std::size_t i = 0; i < polygon.size(); ++i) {
            const Point a = polygon[i], along = polygon[(i + 1) % polygon.size()] - a;
            box.add(a);
            sum = sum + a;
            for (int k = 0; k < 12; ++k)
                spots.push_back({a + along * ((k + 0.5) / 12), left(unit(along))});
            // The tips themselves, seen from the corner.
            spots.push_back({a, unit(a - piece.c)});
        }
        spots.push_back({sum * (1. / double(polygon.size())), {1, 0}});
        for (int k = 0; k <= 12; ++k) {
            const Point ray = turned(piece.from, piece.turn * k / 12);
            spots.push_back({piece.c + ray * distance, ray});
        }
    }

    const auto probe = [&](Point p) {
        // Asked once first. Only a point that disagrees has to be asked for around it.
        const auto [low, high] = want.at(p);
        if (low != high || low == inside(got, p))
            return good;
        const Cover cover = want.answer(p);
        if (cover == Cover::open)
            return good;
        return Report{Verdict::mismatch,
                      cover == Cover::yes ? "missing material" : "extra material", p};
    };
    for (const auto& [p, n] : spots)
        for (double by : {2 * want.band, -2 * want.band, 0.03 * distance, -0.03 * distance})
            if (auto r = probe(p + n * by); r.verdict != Verdict::pass)
                return r;

    if (box.low.x > box.high.x)
        return good;
    box.grow(0.1 * distance);
    std::mt19937 rng(20261224);
    const auto jitter = [&] { return double(rng()) / (double(rng.max()) + 1); };
    const Point cell = (box.high - box.low) * (1. / cornerGrid);
    for (int i = 0; i < cornerGrid; ++i)
        for (int j = 0; j < cornerGrid; ++j) {
            const double x = i + jitter(), y = j + jitter();
            if (auto r = probe(box.low + Point{x * cell.x, y * cell.y}); r.verdict != Verdict::pass)
                return r;
        }
    return good;
}
} // namespace oracle
