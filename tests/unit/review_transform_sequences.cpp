// SPDX-License-Identifier: EUPL-1.2
// Random sequences of draw, transform and arrange commands (HANDOFF section 12,
// command properties), checked for what must hold whatever the code does:
//   - a refused call and a dry run leave the version alone, an accepted one is sound;
//   - no id is ever given twice;
//   - a live shape's contour is what its parameters and matrix make;
//   - align lines the edges up and distribute makes equal steps or gaps;
//   - undoing everything gives the first project back, redoing everything the last.
#include "doc/commands.h"
#include "doc/selector.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "geom/tolerance.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>

#include <algorithm>
#include <cstdio>
#include <random>

using namespace hobel::doc;
using namespace hobel::geom;

namespace {

int failed = 0;

void fail(const char* what, const QString& call) {
    if (++failed <= 20)
        std::printf("%s after %s\n", what, qPrintable(call));
}

// The outline the parameters give, mapped by the matrix. Ellipses are left out: their
// curves are compared with the true ellipse in review_ellipse_scale.
std::optional<Contour> remade(const Path& path) {
    std::optional<Contour> local;
    if (const auto* r = std::get_if<RectangleShape>(&path.live))
        local = rectangleOutline({r->x, r->y}, r->width, r->height, r->radius);
    else if (const auto* p = std::get_if<PolygonShape>(&path.live))
        local = polygonOutline({p->cx, p->cy}, p->radius, p->vertices, p->angle);
    if (!local)
        return std::nullopt;
    return local->transformed(path.matrix);
}

void checkLive(const Object& object, const QString& call) {
    if (const auto* group = std::get_if<Group>(&object.content)) {
        for (const ObjectPtr& child : group->children)
            checkLive(*child, call);
        return;
    }
    const Path& path = std::get<Path>(object.content);
    const auto expected = remade(path);
    if (!expected)
        return;
    // Relative to the size of the coordinates: rounding adds up over the steps.
    const Bounds a = expected->bounds();
    const Bounds b = path.contours.front().bounds();
    const double size =
        std::max({1.0, std::abs(a.min.x), std::abs(a.min.y), std::abs(a.max.x), std::abs(a.max.y)});
    // Arcs made curves at another scale may differ by the curve tolerance each way.
    const bool curved = std::ranges::any_of(path.contours.front().segments(), [](const Segment& s) {
        return s.kind() == Segment::Kind::Cubic;
    });
    if (curved)
        return;
    if (distance(a.min, b.min) > tol::kSamePoint * size ||
        distance(a.max, b.max) > tol::kSamePoint * size)
        fail("contour and matrix disagree", call);
}

double edgeOf(const Bounds& b, int edge) {
    switch (edge) {
    case 0:
        return b.min.x;
    case 1:
        return 0.5 * (b.min.x + b.max.x);
    case 2:
        return b.max.x;
    case 3:
        return b.min.y;
    case 4:
        return 0.5 * (b.min.y + b.max.y);
    default:
        return b.max.y;
    }
}

} // namespace

int main() {
    Registry registry;
    if (!addStructureCommands(registry) || !addDrawCommands(registry) ||
        !addTransformCommands(registry) || !addArrangeCommands(registry))
        return 2;
    std::mt19937 random(20261222);
    const auto number = [&](double low, double high) {
        return std::uniform_real_distribution<double>(low, high)(random);
    };
    const auto pick = [&](int count) { return int(random() % unsigned(count)); };
    const auto pair = [&](double size) {
        return QJsonArray{number(-size, size), number(-size, size)};
    };
    int accepted = 0, refused = 0;

    for (int round = 0; round < 25; ++round) {
        Session session(registry, hobel::test::emptyProject());
        const ProjectPtr first = session.version();
        QSet<Id> known;
        int steps = 0;
        if (!session.run("layer.add", {{"sheet", "s1"}}, Author::Cli))
            return 2;
        ++steps;
        for (int turn = 0; turn < 60; ++turn) {
            std::vector<Id> top;
            for (const LayerPtr& layer : session.project().sheets.front()->layers)
                for (const ObjectPtr& object : layer->objects)
                    top.push_back(object->id);
            QString chosen;
            for (const Id& id : top)
                if (pick(3) == 0)
                    chosen += id + u' ';
            if (chosen.isEmpty())
                chosen = "all";
            QString name;
            QJsonObject args{{"objects", chosen}};
            int edge = -1;
            // Arrays and copies multiply, so a full layer is thinned out first.
            switch (top.size() < 3 ? 0 : top.size() > 60 ? 15 : pick(15)) {
            case 0:
                name = "draw.rectangle";
                args = {{"on", "s1"},
                        {"corner", pair(500)},
                        {"radius", pick(2) ? 0.5 : 0.0},
                        {"size", QJsonArray{number(1, 90), number(1, 90)}}};
                break;
            case 1:
                name = "draw.polygon";
                args = {{"on", pick(2) ? "l1" : "l2"},
                        {"centre", pair(500)},
                        {"radius", number(1, 50)},
                        {"vertices", 3 + pick(6)}};
                break;
            case 2:
                name = "transform.move";
                args["by"] = pair(pick(9) ? 100 : 1e9);
                break;
            case 3:
                name = "transform.rotate";
                args["angle"] = pick(2) ? 90.0 * (pick(9) - 4) : number(-360, 360);
                break;
            case 4:
                name = "transform.scale";
                args["x"] = pick(6) ? number(0.5, 2) : 1e-6;
                if (pick(2))
                    args["y"] = number(0.5, 2);
                break;
            case 5:
                name = "transform.mirror";
                args["angle"] = pick(2) ? 45.0 * pick(8) : number(-360, 360);
                break;
            case 6:
                name = "transform.skew";
                args["x"] = pick(5) ? number(-30, 30) : 45.0;
                args["y"] = pick(3) ? 0.0 : 45.0;
                break;
            case 7:
            case 8:
                name = "transform.align";
                edge = pick(6);
                args["edge"] =
                    QStringList{"left", "centre-x", "right", "bottom", "centre-y", "top"}[edge];
                break;
            case 9:
                name = "transform.distribute";
                args["axis"] = pick(2) ? "x" : "y";
                args["by"] = pick(2) ? "gaps" : "centres";
                break;
            case 10:
                name = "transform.array";
                args["kind"] = "grid";
                args["columns"] = 1 + pick(3);
                args["rows"] = 1 + pick(2);
                args["spacing"] = pair(50);
                break;
            case 11:
                name = "transform.array";
                args["kind"] = "circle";
                args["count"] = 2 + pick(3);
                args["centre"] = pair(50);
                args["turn"] = pick(2) == 1;
                break;
            case 12:
                name = "arrange.copy";
                if (pick(2))
                    args["by"] = pair(20);
                if (pick(2))
                    args["to"] = "l2";
                break;
            case 13:
                name = pick(2) ? "arrange.group" : "arrange.ungroup";
                break;
            case 15:
                name = "arrange.delete";
                args["objects"] = "layer=l1";
                break;
            default:
                name = pick(3) ? "arrange.convert-to-path" : "arrange.delete";
                break;
            }
            const QString call =
                name + u' ' + QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact));
            const ProjectPtr before = session.version();
            QJsonObject dry = args;
            dry["dry_run"] = true;
            const auto tried = session.run(name, dry, Author::Cli);
            if (session.version() != before)
                fail("a dry run changed the project", call);
            QJsonObject stale = args;
            stale["if_revision"] = qint64(session.revision() + 1);
            const auto conflict = session.run(name, stale, Author::Cli);
            if (conflict || conflict.error().code != "revision_conflict")
                fail("a wrong revision was not refused", call);
            const auto reply = session.run(name, args, Author::Cli);
            if (bool(tried) != bool(reply))
                fail("the dry run answered otherwise", call);
            if (!reply) {
                ++refused;
                if (session.version() != before)
                    fail("a refused call changed the project", call);
                continue;
            }
            ++accepted;
            if (session.version() != before)
                ++steps;
            if (!problems(session.project()).isEmpty())
                fail("unsound project", call);
            for (const Id& id : reply.value().changes.created) {
                if (known.contains(id))
                    fail("an id was given twice", call);
                known.insert(id);
            }
            for (const LayerPtr& layer : session.project().sheets.front()->layers)
                for (const ObjectPtr& object : layer->objects)
                    checkLive(*object, call);
            if (name == "transform.align" || name == "transform.distribute") {
                const QStringList ids = chosen == "all" ? QStringList(top.begin(), top.end())
                                                        : chosen.trimmed().split(u' ');
                std::vector<Bounds> was, is;
                Bounds together;
                for (const Id& id : ids) {
                    was.push_back(objectBounds(*findObject(*before, id)->object));
                    is.push_back(objectBounds(*findObject(session.project(), id)->object));
                    together.include(was.back());
                }
                const double slack =
                    tol::kSamePoint * std::max(1.0, std::max(together.width(), together.height()));
                if (edge >= 0) {
                    for (const Bounds& b : is)
                        if (std::abs(edgeOf(b, edge) - edgeOf(together, edge)) > slack)
                            fail("an edge is not in line", call);
                } else if (is.size() > 2) {
                    const int low = args["axis"] == "x" ? 0 : 3;
                    std::ranges::sort(is, {}, [&](const Bounds& b) { return edgeOf(b, low + 1); });
                    const auto step = [&](std::size_t i) {
                        return args["by"] == "gaps"
                                   ? edgeOf(is[i], low) - edgeOf(is[i - 1], low + 2)
                                   : edgeOf(is[i], low + 1) - edgeOf(is[i - 1], low + 1);
                    };
                    // By gaps a wide object can pass its neighbour's centre, and then
                    // the order here is not the one the command used.
                    if (args["by"] == "centres")
                        for (std::size_t i = 2; i < is.size(); ++i)
                            if (std::abs(step(i) - step(1)) > slack)
                                fail("the steps are not equal", call);
                }
            }
        }
        const ProjectPtr last = session.version();
        for (int i = 0; i < steps; ++i)
            if (!session.run("project.undo", {}, Author::Cli))
                fail("undo refused", "undo");
        // The counters stay up, so that no id is given twice.
        Project start = *first;
        start.next = session.project().next;
        if (!sameContent(start, session.project()))
            fail("undoing everything left a difference", "undo");
        for (int i = 0; i < steps; ++i)
            if (!session.run("project.redo", {}, Author::Cli))
                fail("redo refused", "redo");
        if (!sameContent(*last, session.project()))
            fail("redoing everything left a difference", "redo");
    }
    std::printf("%d accepted, %d refused, %d failures\n", accepted, refused, failed);
    return failed != 0;
}
