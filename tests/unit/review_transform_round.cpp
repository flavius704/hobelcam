// SPDX-License-Identifier: EUPL-1.2
// Chains of random transforms on ellipses, circles and rectangles with round corners,
// also inside groups and as copies. After every step the stored outline must be
//   - within tol::kCurve of the true outline of its parameters under its matrix,
//   - arcs and lines only while the matrix keeps circles round (circles and corners),
//   - at the same start point and with the same direction as the mapped outline,
//   - the only thing besides the matrix that changes: parameters stay.
#include "doc/commands.h"
#include "doc/selector.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/tolerance.h"

#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <random>

using namespace hobel::doc;
using namespace hobel::geom;

namespace {

int failed = 0;
double worstSeen = 0.0;
int checkedOutlines = 0;
int unmeasured = 0;

void fail(const char* what, const QString& id, const QString& call, double value = 0.0) {
    if (++failed <= 20)
        std::printf("FAIL %s %s (%g) after %s\n", qPrintable(id), what, value, qPrintable(call));
}

// The distance from p to the nearest of the points on(t), searched around t. On a very
// thin ellipse the search can end in the wrong place, so on(t) itself counts too.
template <typename On> double nearest(On on, double t, double reach, Vec2 p) {
    const double first = distance(on(t), p);
    double low = t - reach, high = t + reach;
    for (int step = 0; step < 40; ++step) {
        const double a = low + (high - low) / 3.0, b = high - (high - low) / 3.0;
        if (distance(on(a), p) < distance(on(b), p))
            high = b;
        else
            low = a;
    }
    return std::min(first, distance(on(0.5 * (low + high)), p));
}

double toLine(Vec2 a, Vec2 b, Vec2 p) {
    const Vec2 d = b - a;
    const double t =
        std::clamp(((p.x - a.x) * d.x + (p.y - a.y) * d.y) / (d.x * d.x + d.y * d.y), 0.0, 1.0);
    return distance(a + d * t, p);
}

// How far the outline is from the true one.
double error(const Path& path) {
    const Transform& m = path.matrix;
    const auto back = m.inverse();
    if (!back)
        return 0.0;
    const auto toEllipse = [&](Vec2 centre, double rx, double ry, Vec2 p) {
        const Vec2 local = (*back)(p);
        const auto on = [&](double t) {
            return m(Vec2{centre.x + rx * std::cos(t), centre.y + ry * std::sin(t)});
        };
        return nearest(on, std::atan2((local.y - centre.y) / ry, (local.x - centre.x) / rx), 0.05,
                       p);
    };
    double worst = 0.0;
    for (const Segment& s : path.contours.front().segments()) {
        for (int i = 0; i <= 16; ++i) {
            const Vec2 p = s.pointAt(i / 16.0);
            double off = 0.0;
            if (const auto* e = std::get_if<EllipseShape>(&path.live)) {
                off = toEllipse({e->cx, e->cy}, e->rx, e->ry, p);
            } else {
                const auto& r = std::get<RectangleShape>(path.live);
                const double left = r.x, bottom = r.y, right = r.x + r.width, top = r.y + r.height,
                             c = r.radius;
                off = std::min({toLine(m(Vec2{left + c, bottom}), m(Vec2{right - c, bottom}), p),
                                toLine(m(Vec2{right, bottom + c}), m(Vec2{right, top - c}), p),
                                toLine(m(Vec2{left + c, top}), m(Vec2{right - c, top}), p),
                                toLine(m(Vec2{left, bottom + c}), m(Vec2{left, top - c}), p)});
                const Vec2 local = (*back)(p);
                const Vec2 centre{local.x < 0.5 * (left + right) ? left + c : right - c,
                                  local.y < 0.5 * (bottom + top) ? bottom + c : top - c};
                off = std::min(off, toEllipse(centre, c, c, p));
            }
            worst = std::max(worst, off);
        }
    }
    return worst;
}

bool sameParameters(const Path& a, const Path& b) {
    return a.live == b.live;
}

void check(const Object& object, const Project& before, const QString& call) {
    if (const auto* group = std::get_if<Group>(&object.content)) {
        for (const ObjectPtr& child : group->children)
            check(*child, before, call);
        return;
    }
    const Path& path = std::get<Path>(object.content);
    const Contour& outline = path.contours.front();
    const Bounds box = outline.bounds();
    const double reach = std::max(
        {1.0, std::abs(box.min.x), std::abs(box.min.y), std::abs(box.max.x), std::abs(box.max.y)});
    ++checkedOutlines;
    // Mapping back to local coordinates magnifies the rounding of the stored ones by the
    // ratio of the scales. Where that alone reaches the tolerance there is nothing to
    // measure: hundreds of kilometres out, squeezed more than a million to one.
    const double large = path.matrix.largestScale();
    const double ratio = large * large / std::abs(path.matrix.determinant());
    const bool measurable = 1e-16 * reach * ratio < tol::kSamePoint;
    unmeasured += !measurable;
    const double off = measurable ? error(path) : 0.0;
    worstSeen = std::max(worstSeen, off);
    // Coordinates round relative to their size, over some steps.
    if (off > tol::kCurve + 1e-12 * reach + tol::kSamePoint)
        fail("is off the true outline", object.id, call, off);
    if ((outline.signedArea() > 0) != (path.matrix.determinant() > 0))
        fail("runs the wrong way", object.id, call);
    Vec2 start;
    bool round = true; // whether the parameters alone are round
    if (const auto* e = std::get_if<EllipseShape>(&path.live)) {
        start = {e->cx + e->rx, e->cy};
        round = e->rx == e->ry;
    } else {
        const auto& r = std::get<RectangleShape>(path.live);
        start = {r.x + r.radius, r.y};
    }
    if (distance(path.matrix(start), outline.start()) > 1e-12 * reach + tol::kSamePoint)
        fail("starts elsewhere", object.id, call);
    if (round && path.matrix.keepsCircles() &&
        std::ranges::any_of(outline.segments(),
                            [](const Segment& s) { return s.kind() == Segment::Kind::Cubic; }))
        fail("has curves where arcs are due", object.id, call);
    if (const auto place = findObject(before, object.id); place)
        if (const auto* was = std::get_if<Path>(&place->object->content);
            was && !sameParameters(*was, path))
            fail("has other parameters", object.id, call);
}

} // namespace

int main() {
    Registry registry;
    if (!addStructureCommands(registry) || !addDrawCommands(registry) ||
        !addTransformCommands(registry) || !addArrangeCommands(registry))
        return 2;
    std::mt19937 random(13);
    const auto number = [&](double low, double high) {
        return std::uniform_real_distribution<double>(low, high)(random);
    };
    const auto pick = [&](int count) { return int(random() % unsigned(count)); };
    int accepted = 0, refused = 0;
    for (int round = 0; round < 15; ++round) {
        Session session(registry, hobel::test::emptyProject());
        const auto draw = [&](const char* name, QJsonObject args) {
            args["on"] = "l1";
            return bool(session.run(name, args, Author::Cli));
        };
        const double size = std::pow(10.0, number(-2, 3));
        const double w = size * number(0.1, 1), h = size * number(0.1, 1);
        const QJsonArray at{number(-100, 100), number(-100, 100)};
        if (!draw("draw.ellipse", {{"centre", at}, {"radii", QJsonArray{w, h}}}) ||
            !draw("draw.circle", {{"centre", at}, {"radius", w}}) ||
            !draw("draw.rectangle", {{"corner", at},
                                     {"size", QJsonArray{w, h}},
                                     {"radius", std::min(w, h) * (pick(2) ? 0.5 : 0.2)}}))
            return 2;
        if (pick(2) && !session.run("arrange.group", {{"objects", "all"}}, Author::Cli))
            return 2;
        for (int turn = 0; turn < 20; ++turn) {
            QString name;
            QJsonObject args{{"objects", "all"}};
            switch (pick(7)) {
            case 0:
                name = "transform.move";
                args["by"] = QJsonArray{number(-1e4, 1e4), number(-1e4, 1e4)};
                break;
            case 1:
                name = "transform.rotate";
                args["angle"] = pick(2) ? 90.0 * pick(4) : number(-360, 360);
                break;
            case 2:
            case 3:
                name = "transform.scale";
                args["x"] = std::pow(10.0, number(-2, 2));
                if (pick(2))
                    args["y"] = std::pow(10.0, number(-2, 2));
                break;
            case 4:
                name = "transform.mirror";
                args["angle"] = number(-360, 360);
                break;
            case 5:
                name = "transform.skew";
                args["x"] = number(-60, 60);
                break;
            default:
                name = "arrange.copy";
                args["by"] = QJsonArray{number(-10, 10), 0};
                if (session.project().sheets.front()->layers.front()->objects.size() > 4)
                    continue;
            }
            const ProjectPtr before = session.version();
            const QString call =
                name + u' ' + QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact));
            if (!session.run(name, args, Author::Cli)) {
                ++refused;
                continue;
            }
            ++accepted;
            for (const ObjectPtr& object :
                 session.project().sheets.front()->layers.front()->objects)
                check(*object, *before, call);
        }
    }
    std::printf(
        "%d accepted, %d refused, %d outlines (%d not measurable), worst %.7f mm, %d failures\n",
        accepted, refused, checkedOutlines, unmeasured, worstSeen, failed);
    return failed != 0;
}
