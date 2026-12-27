// SPDX-License-Identifier: EUPL-1.2
// Unknown data in every place docs/hbl-format.md gives it, carried through every command
// that changes a project (M1-31). Each item's data names the item, so that a copy with the
// data of another one is found too. After each command:
//   - every item has exactly the bytes it, or the item it was copied from, began with;
//   - a converted object lost those of its parameters and nothing else;
//   - replaying the commit, as recovery does, gives the same project.
// Undo and redo pass through the same versions again.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"

#include <QJsonArray>
#include <QSet>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <map>

using namespace hobel::doc;
using namespace hobel::geom;

namespace {

int failed = 0;

void fail(const char* what, const QString& where) {
    ++failed;
    std::printf("%s: %s\n", what, qPrintable(where));
}

// Text that no JSON library gives back once it has read it: a number beyond 2^53, others
// in a spelling of their own, an escape that is not needed, members out of order, spaces.
Members members(const QString& tag) {
    return {{"a " + tag, "{\"z\":12345678901234567890, \"b\":[1.50e+0,-0,\"\\u0041\"]}"},
            {"later", ("\"" + tag + "\"").toUtf8()},
            // Above U+FFFF, where the orders of UTF-8 and UTF-16 differ.
            {QString::fromUtf8("\xEF\xBF\xBD"), "0.10"},
            {QString::fromUtf8("\xF0\x9F\x98\x80"), "null"}};
}

// Two prefixes for one namespace, one of them declared elsewhere, and none.
Attributes attributes(const QString& tag) {
    return {{kXmlnsNamespace, "w", "urn:w"},
            {"", "plain", " a\t\"b\"\n<&> "},
            {"urn:w", "mark", tag, "w"},
            {"urn:w", "other", "2.0", "far"}};
}

ObjectPtr leaf(const QString& id, Live live, Contour contour) {
    Path path;
    path.contours.push_back(std::move(contour));
    if (!std::holds_alternative<std::monostate>(live))
        path.unknownParams = members(id);
    path.live = std::move(live);
    return std::make_shared<const Object>(Object{id, std::move(path), attributes(id)});
}

ObjectPtr group(const QString& id, std::vector<ObjectPtr> children) {
    return std::make_shared<const Object>(Object{id, Group{std::move(children)}, attributes(id)});
}

LayerPtr layer(const QString& id, std::vector<ObjectPtr> objects) {
    Layer made = *hobel::test::layer(id, "Layer " + id, std::move(objects));
    made.unknown = members(id);
    made.unknownAttributes = attributes(id);
    return std::make_shared<const Layer>(std::move(made));
}

SheetPtr sheet(const QString& id, std::vector<LayerPtr> layers) {
    Sheet made = *hobel::test::sheet(id, "Sheet " + id, std::move(layers));
    made.unknown = members(id);
    made.rootAttributes = attributes(id + " root");
    made.wrapperAttributes = attributes(id + " wrapper");
    return std::make_shared<const Sheet>(std::move(made));
}

Project sample() {
    TextShape text;
    text.text = "I";
    text.family = "Example";
    text.em = 10;
    const auto box = [](double x) { return *rectangleOutline({x, 0}, 4, 2, 0.5); };
    Project p;
    p.name = "Sample";
    p.defaultSize = {300, 200};
    p.next = {3, 4, 9};
    p.unknown = members("project");
    p.unknownNext = members("next");
    p.unknownManifest = members("manifest");
    p.extensions = {{"tools.json", "{ \"a\":1.0 }"}, {"sheets/s1/toolpaths.json", "[]\n"}};
    p.sheets = {sheet("s1", {layer("l1", {leaf("v1", RectangleShape{0, 0, 4, 2, 0.5}, box(0)),
                                          group("v2", {leaf("v3", EllipseShape{0, 0, 2, 1},
                                                            *ellipseOutline({0, 0}, 2, 1)),
                                                       group("v4", {leaf("v5", {}, box(20))})}),
                                          leaf("v6", PolygonShape{9, 9, 3, 5, 0},
                                               *polygonOutline({9, 9}, 3, 5, 0))}),
                             layer("l2", {leaf("v7", StarShape{30, 9, 3, 1, 5, 0},
                                               *starOutline({30, 9}, 3, 1, 5, 0))})}),
                sheet("s2", {layer("l3", {leaf("v8", text, box(40))})})};
    return p;
}

// Which item the data came from, from what the test put in it.
QString tagOf(const Attributes& unknown) {
    for (const Attribute& attribute : unknown)
        if (attribute.name == "mark")
            return attribute.value;
    return "-";
}

// The tag of each item by its id, after checking that everything it holds is of that tag.
std::map<Id, QString> checked(const Project& p, const QString& call) {
    std::map<Id, QString> tags;
    const auto check = [&](const Id& id, const QString& tag, bool same) {
        tags[id] = tag;
        if (!same)
            fail("unknown data changed", id + " after " + call);
    };
    const auto nothing = [](const QString& tag) { return tag == "-"; };
    std::function<void(const std::vector<ObjectPtr>&)> walk = [&](const auto& objects) {
        for (const ObjectPtr& object : objects) {
            const QString tag = tagOf(object->unknown);
            bool same = object->unknown == (nothing(tag) ? Attributes{} : attributes(tag));
            if (const auto* inside = std::get_if<Group>(&object->content)) {
                walk(inside->children);
            } else {
                const Path& path = std::get<Path>(object->content);
                const bool live = !std::holds_alternative<std::monostate>(path.live);
                same = same &&
                       path.unknownParams == (live && !nothing(tag) ? members(tag) : Members{});
            }
            check(object->id, tag, same);
        }
    };
    for (const SheetPtr& s : p.sheets) {
        const QString root = tagOf(s->rootAttributes);
        const QString tag = nothing(root) ? root : root.chopped(5);
        check(s->id, tag,
              nothing(tag)
                  ? s->unknown.empty() && s->rootAttributes.empty() && s->wrapperAttributes.empty()
                  : s->unknown == members(tag) && s->rootAttributes == attributes(root) &&
                        s->wrapperAttributes == attributes(tag + " wrapper"));
        for (const LayerPtr& l : s->layers) {
            const QString own = tagOf(l->unknownAttributes);
            check(l->id, own,
                  nothing(own)
                      ? l->unknown.empty() && l->unknownAttributes.empty()
                      : l->unknown == members(own) && l->unknownAttributes == attributes(own));
            walk(l->objects);
        }
    }
    const Project first = sample();
    if (p.unknown != first.unknown || p.unknownNext != first.unknownNext ||
        p.unknownManifest != first.unknownManifest || p.extensions != first.extensions)
        fail("the project's unknown data changed", call);
    return tags;
}

} // namespace

int main() {
    Registry registry;
    const TextOutliner outliner = [](const TextShape&,
                                     const std::function<bool()>&) -> Result<std::vector<Contour>> {
        return std::vector<Contour>{*rectangleOutline({0, 0}, 1, 1, 0)};
    };
    const CurveTextOutliner onCurve =
        [](const CurveTextShape&, const std::function<bool()>&) -> Result<std::vector<Contour>> {
        return std::vector<Contour>{*rectangleOutline({0, 0}, 1, 1, 0)};
    };
    const DrawingReader reader = [](const CommandContext&,
                                    const ImportRequest&) -> Result<ImportedDrawing> {
        ImportedDrawing drawing;
        const ImportedObject object{{*rectangleOutline({0, 0}, 1, 1, 0)}};
        drawing.layers = {{"Mine", {}, true, false, {object}}, {"Imported", {}, true, false, {object}}};
        return drawing;
    };
    if (!addStructureCommands(registry) || !addDrawCommands(registry) ||
        !addTransformCommands(registry) || !addArrangeCommands(registry) ||
        !addShapeCommands(registry) || !addTextCommands(registry, outliner) ||
        !addCurveTextCommands(registry, onCurve) || !addImportCommand(registry, reader))
        return 2;
    if (!problems(sample()).isEmpty())
        return 2;
    Session session(registry, sample());
    Session recovered(registry, sample());
    std::vector<ProjectPtr> versions{session.version()};
    QSet<QString> used{"project.undo", "project.redo"}; // below
    std::map<Id, QString> before = checked(session.project(), "loading");

    // `made` has the tags of what the command creates, "-" for new items without any.
    const auto run = [&](const QString& name, const QJsonObject& args,
                         const QString& made = {}) -> QJsonObject {
        used.insert(name);
        const auto reply = session.run(name, args, Author::Cli);
        if (!reply) {
            fail("refused", name + ' ' + reply.error().message);
            return {};
        }
        if (session.version() == versions.back()) {
            fail("did nothing", name);
            return {};
        }
        versions.push_back(session.version());
        const std::map<Id, QString> after = checked(session.project(), name);
        QStringList created;
        for (const auto& [id, tag] : after) {
            const auto was = before.find(id);
            if (was == before.end())
                created << tag;
            else if (was->second != tag)
                fail("an item has the data of another", id + " after " + name);
        }
        created.sort();
        if (created.join(' ') != made)
            fail("copies without their data", name + " made " + created.join(' '));
        before = after;
        if (!recovered.replay(*session.lastCommit()) ||
            !sameContent(recovered.project(), session.project()))
            fail("replaying gives something else", name);
        return reply.value().value;
    };
    const auto on = [](const char* objects, QJsonObject more = {}) {
        more["objects"] = objects;
        return more;
    };
    const auto at = [](double x, double y) { return QJsonArray{x, y}; };

    // A path keeps its data when it is cut; what becomes a path of its own starts without any.
    const QString cut =
        run("arrange.copy", on("v1", {{"by", at(0, 100)}}), "v1")["ids"][0].toString();
    const auto cutAt = [&](const QJsonArray& p) { return QJsonObject{{"object", cut}, {"at", p}}; };
    run("path.break-apart", {{"objects", cut}, {"into", "segments"}}, "- - - - - - -");
    run("path.join", on("all"));
    run("path.split", cutAt({QJsonValue(at(2, 100))}));
    run("path.close", {{"objects", cut}});
    run("path.split", cutAt({at(1, 100), at(3, 102)}), "-");
    run("path.join", on("all"));
    run("path.split", {{"object", cut}, {"nodes", QJsonArray{0, 2}}}, "-");
    run("path.join", on("all"));
    run("draw.line", {{"on", "l1"}, {"from", at(2, 90)}, {"to", at(2, 110)}}, "-");
    run("path.trim", cutAt(at(4, 101)));
    run("draw.line", {{"on", "l1"}, {"from", at(3, 90)}, {"to", at(3, 110)}}, "-");
    run("path.extend", cutAt(at(2, 100)));
    run("path.fit-arcs", {{"objects", cut}, {"tolerance", 1}});
    const QString star =
        run("arrange.copy", on("v7", {{"by", at(0, 100)}}), "v7")["ids"][0].toString();
    run("path.simplify", {{"objects", star}, {"tolerance", 1.5}});
    const auto node = [&](QJsonObject more) {
        more["object"] = star;
        return more;
    };
    run("node.move", node({{"nodes", QJsonArray{0}}, {"by", at(0, 1)}}));
    run("node.set-kind", node({{"segments", QJsonArray{0}}, {"kind", "curve"}}));
    run("node.move-handle", node({{"node", 0}, {"side", "out"}, {"to", at(33, 111)}}));
    run("node.bend", node({{"segment", 0}, {"to", at(34, 112)}}));
    run("node.set-type", node({{"nodes", QJsonArray{1}}, {"type", "smooth"}}));
    run("node.add", node({{"at", at(30.3, 108)}, {"radius", 5}}));
    run("node.remove", node({{"nodes", QJsonArray{1}}}));
    run("node.remove-segments", node({{"segments", QJsonArray{2}}}));
    run("path.close", {{"objects", star}, {"gap", 1000}});
    run("node.set-start", node({{"node", 1}}));
    run("node.reverse", {{"objects", star}});
    const QString twin = run("draw.line", {{"on", "l1"}, {"from", at(5, 95)}, {"to", at(9, 95)}},
                             "-")["id"]
                             .toString();
    run("arrange.copy", on(qPrintable(twin), {{"by", at(1, 0)}}), "-");
    run("path.cut-leftover", {{"sheet", "s1"}, {"distance", 5}}, "- -"); // a layer and a line
    run("path.chop-contour", {{"sheet", "s1"}, {"per_x", 1}, {"per_y", 0}, {"clearance", 0}},
        "- -"); // a layer and a line
    run("path.remove-doubled", on("inside=0,90,99,110"));
    run("arrange.delete", on("inside=0,90,99,110"));

    run("transform.move", on("all", {{"by", at(3, 4)}}));
    run("transform.rotate", on("v1 v2", {{"angle", 30}}));
    run("transform.scale", on("v2 v6 v8", {{"x", 2}, {"y", 0.5}}));
    run("transform.mirror", on("v2 v7", {{"angle", 90}}));
    run("transform.skew", on("v1 v2", {{"x", 10}}));
    run("transform.align", on("v1 v2 v6", {{"edge", "left"}}));
    run("transform.align", on("v1 v2 v6", {{"edge", "centre"}, {"to", "sheet"}, {"as", "group"}}));
    run("transform.move", on("v6", {{"by", at(50, 0)}}));
    run("transform.distribute", on("v1 v2 v6", {{"axis", "x"}}));
    run("transform.array",
        on("v1 v2", {{"kind", "grid"}, {"columns", 2}, {"rows", 1}, {"spacing", at(50, 0)}}),
        "v1 v2 v3 v4 v5");
    run("transform.array", on("v7", {{"kind", "circle"}, {"count", 3}, {"centre", at(0, 0)}}),
        "v7 v7");
    run("arrange.copy", on("v2"), "v2 v3 v4 v5");
    // Onto another sheet, whose svg element need not declare the same prefixes.
    run("arrange.copy", on("v2 v6", {{"to", "l3"}, {"by", at(1, 0)}}), "v2 v3 v4 v5 v6");
    const QString pair = run("arrange.group", on("v1 v6"), "-")["id"].toString();
    run("arrange.ungroup", on("v2"));
    run("arrange.convert-to-path", on("v3 v8"));
    run("sheet.rename", {{"id", "s1"}, {"name", "New"}});
    run("sheet.resize", {{"id", "s1"}, {"size", at(10, 10)}});
    run("sheet.reorder", {{"id", "s1"}, {"position", 1}});
    run("sheet.add", {}, "- -");
    run("sheet.duplicate", {{"id", "s2"}}, "l3 s2 v2 v3 v4 v5 v6 v8");
    run("layer.rename", {{"id", "l1"}, {"name", "New"}});
    run("layer.colour", {{"id", "l1"}, {"colour", "#123456"}});
    run("layer.show", {{"id", "l1"}, {"visible", false}});
    run("layer.lock", {{"id", "l1"}, {"locked", true}});
    run("layer.lock", {{"id", "l1"}, {"locked", false}});
    run("layer.reorder", {{"id", "l1"}, {"position", 1}});
    run("layer.set-active", {{"id", "l2"}});
    run("layer.add", {{"sheet", "s1"}}, "-");
    const QString drawn =
        run("draw.rectangle", {{"on", "l1"}, {"corner", at(0, 0)}, {"size", at(2, 3)}}, "-")["id"]
            .toString();
    run("draw.circle", {{"on", "l1"}, {"centre", at(0, 0)}, {"radius", 3}}, "-");
    run("draw.ellipse", {{"on", "l1"}, {"centre", at(0, 0)}, {"radii", at(2, 3)}}, "-");
    run("draw.polygon", {{"on", "l1"}, {"centre", at(0, 0)}, {"radius", 3}, {"vertices", 5}}, "-");
    run("draw.text", {{"on", "l1"}, {"text", "I"}, {"family", "F"}, {"em", 5}, {"at", at(0, 0)}},
        "-");
    const auto plain = [&](const char* command, QJsonObject shape, QJsonObject change) {
        shape["on"] = "l1";
        change["object"] = run(command, shape, "-")["id"];
        return change;
    };
    run("shape.rectangle",
        plain("draw.rectangle", {{"corner", at(0, 0)}, {"size", at(2, 3)}}, {{"width", 5}}));
    run("shape.ellipse", plain("draw.circle", {{"centre", at(0, 0)}, {"radius", 3}}, {{"rx", 5}}));
    run("shape.polygon",
        plain("draw.polygon", {{"centre", at(0, 0)}, {"radius", 3}, {"vertices", 5}},
              {{"vertices", 6}}));
    run("shape.star",
        plain("draw.star", {{"centre", at(0, 0)}, {"outer", 3}, {"inner", 1}, {"tips", 5}},
              {{"tips", 6}}));
    run("shape.text",
        plain("draw.text", {{"text", "I"}, {"family", "F"}, {"em", 5}, {"at", at(0, 0)}},
              {{"em", 6}}));
    run("shape.curvetext",
        plain("draw.curvetext", {{"text", "I"}, {"family", "F"}, {"em", 5}, {"along", "v1"}},
              {{"offset", 6}}));
    run("layer.rename", {{"id", "l2"}, {"name", "Mine"}});
    run("project.import", {{"sheet", "s1"}, {"file", "/a.dxf"}}, "- - -");
    run("project.batch",
        {{"steps", QJsonArray{QJsonObject{{"name", "arrange.copy"}, {"args", on("v7")}},
                              QJsonObject{{"name", "transform.move"},
                                          {"args", on("v7", {{"by", at(5, 5)}})}}}}},
        "v7");
    run("arrange.reorder", on("v4", {{"to", "front"}}));
    run("layer.move-objects", on("v3 v4", {{"to", "l2"}}));
    // Paths keep the data of the object they were, inside groups too, and lose the parameters.
    run("corner.dogbone", on("v7", {{"radius", 0.05}, {"side", "outside"}}));
    run("corner.fillet", on("v7", {{"radius", 0.02}}));
    run("corner.chamfer", {{"objects", pair}, {"distance", 0.05}});
    run("corner.t-bone", {{"objects", drawn}, {"radius", 0.1}, {"side", "inside"}});
    const auto around = [&](double distance) {
        const QJsonObject made = run("path.offset", on("v7", {{"distance", distance}}), "-");
        return made["ids"][0].toString();
    };
    run("boolean.subtract", on("v7", {{"cutters", around(-0.1)}}));
    run("boolean.intersect", {{"objects", "v7 " + around(1)}});
    run("boolean.union", {{"objects", "v7 " + around(1)}});
    run("layer.merge", {{"id", "l1"}, {"into", "l2"}});
    run("arrange.delete", on("v4"));
    run("layer.remove", {{"id", "l2"}, {"with_objects", true}});
    run("sheet.remove", {{"id", "s2"}});

    // A new command must be thought about here. The other draw commands put their new
    // object in place with the same function as those above.
    for (const Command* command : registry.all())
        if (command->effect == Command::Effect::Modifies && !used.contains(command->name) &&
            !command->name.startsWith("draw."))
            fail("a command is not tested", command->name);

    const auto same = [&](std::size_t version) {
        Project expected = *versions[version];
        expected.next = session.project().next; // never set back
        return sameContent(expected, session.project());
    };
    for (std::size_t i = versions.size() - 1; i-- > 0;)
        if (!session.run("project.undo", {}, Author::Cli) || !same(i))
            fail("undo gives something else", QString::number(i));
    checked(session.project(), "undoing everything");
    for (std::size_t i = 1; i < versions.size(); ++i)
        if (!session.run("project.redo", {}, Author::Cli) || !same(i))
            fail("redo gives something else", QString::number(i));

    std::printf("%zu versions, %d failures\n", versions.size(), failed);
    return failed != 0;
}
