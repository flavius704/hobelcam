// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"

#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <utility>

namespace {
using namespace hobel::doc;
using namespace hobel::test;
int failures = 0;
void check(bool ok, const char* message) {
    if (!ok) {
        ++failures;
        std::fprintf(stderr, "%s\n", message);
    }
}

Project drawing() {
    auto p = emptyProject();
    auto inner = group("v3", {square("v4", 0, 0), square("v5", 1, 0)});
    auto outer = group("v2", {inner, square("v6", 2, 0)});
    p.sheets = {sheet("s1", "Front", {layer("l1", "Cut", {square("v1", -1, 0), outer})})};
    p.next.object = 7;
    return p;
}

void pages(Session& s) {
    const auto version = s.version();
    auto read = [&](QString name, QJsonObject args) {
        auto result = s.run(name, args, Author::Mcp);
        check(result && !result.value().modifies && s.version() == version && !s.canUndo() &&
                  !s.lastCommit() && s.revision() == 0,
              "read or version invariant");
        return result ? result.value().value : QJsonObject{};
    };
    const auto summary = read("query.get", {{"object", "v3"}})["object"].toObject();
    check(summary["group"] == "v2" && summary["children"] == 2 && summary["segments"] == 8,
          "nested group summary");
    const auto inside = read("query.segments", {{"object", "v2"}, {"offset", 7}, {"limit", 2}});
    const auto items = inside["segments"].toArray();
    check(inside["total"] == 12 && items.size() == 2 && items[0].toObject()["object"] == "v5" &&
              items[0].toObject()["to"].toArray() == QJsonArray{1, 0} &&
              items[1].toObject()["object"] == "v6" &&
              items[1].toObject()["from"].toArray() == QJsonArray{2, 0} &&
              items[1].toObject()["contour"] == 0 && items[1].toObject()["closed"] == true,
          "page across nested group");
    auto end = read("query.segments", {{"object", "v2"}, {"offset", 12}});
    check(end["total"] == 12 && end["offset"] == 12 && end["segments"].isArray() &&
              end["segments"].toArray() == QJsonArray{},
          "terminal page");
    const auto outside = s.run(
        "query.segments", {{"object", "v2"}, {"offset", qint64(9007199254740991)}}, Author::Cli);
    check(!outside && outside.error().code == "out_of_range" &&
              outside.error().argument == "offset",
          "large offset");
    const QJsonObject selected{{"objects", "selected"}};
    const auto noWindow = s.run("query.find", selected, Author::Mcp);
    check(!noWindow && noWindow.error().code == "no_gui", "detached");
    s.setSelection(std::vector<Id>{});
    auto empty = read("query.bounds", selected);
    check(empty["count"] == 0 && !empty.contains("min") && !empty.contains("max"),
          "empty selection");
    std::vector<Id> input{"v2", "v1"};
    s.setSelection(input);
    input.clear();
    auto list = read("query.list", {{"objects", "selected"}, {"limit", 1}});
    check(list["total"] == 2 && list["objects"].toArray().at(0).toObject()["id"] == "v1",
          "document order");
    auto bounds = read("query.bounds", selected);
    check(bounds["min"].toArray() == QJsonArray{-1, 0} &&
              bounds["max"].toArray() == QJsonArray{3, 1},
          "aggregate bounds");
    auto measure = read("query.measure", selected);
    check(measure["count"] == 2 && measure["closed"] == 4 && measure["length"] == 16,
          "aggregate measure");
}

void pageBytes(const Registry& r) {
    // Whitespace increases the size of the live text while the outline
    // stays small. An item limit alone cannot bound the wire size.
    auto p = emptyProject();
    std::vector<ObjectPtr> objects;
    TextShape live;
    live.text = QStringLiteral("I") + QString(8192, QChar(u' '));
    live.family = QStringLiteral("Noto Sans");
    live.style = QStringLiteral("Regular");
    live.em = 10;
    for (int i = 0; i < 1024; ++i) {
        auto object = *square(nextId(p, IdKind::Object), 0, 0);
        std::get<Path>(object.content).live = live;
        objects.push_back(std::make_shared<const Object>(std::move(object)));
    }
    p.sheets = {sheet("s1", "Front", {layer("l1", "Text", std::move(objects))})};
    Session s(r, std::move(p));
    for (int limit : {1024, 512}) {
        auto result = s.run("query.list", {{"objects", "all"}, {"limit", limit}}, Author::Cli);
        if (!result) {
            check(limit == 1024 && result.error().code == "limit", "text page refusal");
            continue;
        }
        const auto& json = result.value().value;
        const auto count = json["objects"].toArray().size();
        const auto bytes = QJsonDocument(json).toJson(QJsonDocument::Compact).size();
        std::printf("text page: %lld items, %lld bytes\n", static_cast<long long>(count),
                    static_cast<long long>(bytes));
        check(json["total"] == 1024 && count > 0 && count <= limit, "text page count");
    }
}

void staleMembers(const Registry& r) {
    auto p = emptyProject();
    p.sheets = {sheet(
        "s1", "Front",
        {layer("l1", "Drop", {square("v1", 0, 0)}),
         layer("l2", "Keep",
               {square("v2", 1, 0), square("v3", 2, 0), group("v4", {square("v5", 3, 0)})})})};
    p.next = {2, 3, 6};
    const QJsonObject remove{{"name", "layer.remove"},
                             {"args", QJsonObject{{"id", "l1"}, {"with_objects", true}}}};
    for (bool mixed : {false, true}) {
        Session s(r, p);
        const auto snapshot = mixed ? std::vector<Id>{"v1", "v2"} : std::vector<Id>{"v1"};
        s.setSelection(snapshot);
        const auto batch = [&](QString text) {
            const QJsonObject find{{"name", "query.find"},
                                   {"args", QJsonObject{{"objects", text}}}};
            return s.run("project.batch", {{"steps", QJsonArray{remove, find}}}, Author::Cli);
        };
        auto deleted = batch("selected v1");
        check(!deleted && deleted.error().step == 1 && deleted.error().code == "not_found" &&
                  s.revision() == 0 && findObject(s.project(), "v1").has_value(),
              "explicit deleted id must roll back deletion");
        auto gone = batch("selected");
        check(bool(gone), "deleted snapshot member refused");
        if (gone) {
            const auto page = gone.value().value["results"].toArray().at(1).toObject();
            check(page["ids"].isArray() &&
                      page["ids"].toArray() == (mixed ? QJsonArray{"v2"} : QJsonArray{}) &&
                      s.revision() == 1 &&
                      s.selection() == (mixed ? std::vector<Id>{"v2"} : std::vector<Id>{}),
                  "deleted ids filtered without widening membership");
        }
        s.setSelection(std::vector<Id>{"v5", "v2"});
        auto literal = s.run("query.find", {{"objects", "selected v5"}}, Author::Cli);
        auto survivors = s.run("query.find", {{"objects", "selected"}}, Author::Cli);
        check(!literal && literal.error().code == "not_top_level" && survivors &&
                  survivors.value().value["ids"].toArray() == QJsonArray{"v2"},
              "nested snapshot versus explicit id");
    }
}

void childrenPages(const Registry& r) {
    auto p = emptyProject();
    std::vector<ObjectPtr> children;
    for (int i = 1026; i >= 3; --i)
        children.push_back(square(QStringLiteral("v%1").arg(i), i, 0));
    children.push_back(group("v2", {square("v1027", 0, 0)}));
    p.sheets = {sheet("s1", "Front", {layer("l1", "Cut", {group("v1", std::move(children))})})};
    p.next.object = 1028;
    Session s(r, p);
    for (int offset : {0, 1024, 1025}) {
        auto result = s.run("query.children", {{"object", "v1"}, {"offset", offset}}, Author::Mcp);
        check(bool(result), "children page refused");
        if (!result)
            continue;
        const auto& page = result.value().value;
        const auto ids = page["ids"].toArray();
        check(page["total"] == 1025 && page["offset"] == offset &&
                  ids.size() == std::min(1024, 1025 - offset),
              "children page metadata");
        for (qsizetype i = 0; i < ids.size(); ++i)
            check(ids[i].toString() == QStringLiteral("v%1").arg(1026 - offset - i),
                  "child order or nesting");
    }
    auto leaf = s.run("query.children", {{"object", "v2"}}, Author::Mcp);
    check(leaf && leaf.value().value["ids"].toArray() == QJsonArray{"v1027"} && s.revision() == 0,
          "nested child page");
}

void selectorCollisions(const Registry& r) {
    auto p = emptyProject();
    p.sheets = {sheet("s1", "Front", {layer("l1", "Cut", {square("v1", 0, 0)})}),
                sheet("s2", "s1", {layer("l2", "l1", {square("v2", 1, 0)})}),
                sheet("s3", "l2", {layer("l3", "s2", {square("v3", 2, 0)})})};
    p.next = {4, 4, 4};
    Session s(r, p);
    s.setSelection(std::vector<Id>{"v2", "v1"});
    const auto find = [&](QString selector, int offset, int total, QJsonArray expected) {
        const auto result = s.run(
            "query.find", {{"objects", selector}, {"limit", 1}, {"offset", offset}}, Author::Mcp);
        check(result && result.value().value["total"].toInt(-1) == total &&
                  result.value().value["offset"].toInt(-1) == offset &&
                  result.value().value["ids"].isArray() &&
                  result.value().value["ids"].toArray() == expected,
              qPrintable(selector));
    };
    find("selected layer=l1", 0, 1, {"v1"});
    find(R"(selected layer="l1")", 0, 1, {"v2"});
    find(R"(sheet="s1" layer=l1)", 0, 0, {});
    find(R"(sheet="s1" layer="l1")", 0, 1, {"v2"});
    find("sheet=l2 layer=s2", 0, 1, {"v3"});
    find("selected layer=s2", 0, 0, {});
    const auto both = R"(selected layer="l1" layer=l1 layer=l1)";
    find(both, 0, 2, {"v1"});
    find(both, 1, 2, {"v2"});
    find(both, 2, 2, {});
    const auto absent = s.run("query.find", {{"objects", R"(layer=l1 layer="l2")"}}, Author::Cli);
    check(!absent && absent.error().code == "not_found" && absent.error().argument == "objects" &&
              s.revision() == 0 && !s.lastCommit(),
          "missing name fell back to an id");
}

// The host can close the window and destroy its vector, or attach
// a window while the command still has no GUI.
void hostAttachment(const Registry& r, std::function<void()>& notifyHost) {
    Session s(r, drawing());
    const QJsonObject selected{{"objects", "selected"}};
    const QJsonObject find{{"name", "query.find"}, {"args", selected}};
    const QJsonArray steps{QJsonObject{{"name", "test.progress"}}, find};
    const auto run = [&] { return s.run("project.batch", {{"steps", steps}}, Author::Mcp); };

    s.setSelection(std::vector<Id>{"v1", "v2"});
    notifyHost = [&] { s.setSelection(std::nullopt); };
    const auto first = run();
    check(first && first.value().value["results"].toArray().at(1).toObject()["ids"].toArray() ==
                       QJsonArray{"v1", "v2"},
          "callback detach invalidated a live selection");
    const auto detached = s.run("query.find", selected, Author::Cli);
    check(!detached && detached.error().code == "no_gui", "next command missed GUI detach");

    notifyHost = [&] { s.setSelection(std::vector<Id>{}); };
    const auto second = run();
    check(!second && second.error().step == 1 && second.error().code == "no_gui",
          "callback attach changed a headless batch");
    const auto attached = s.run("query.find", selected, Author::Cli);
    check(attached && attached.value().value["total"].toInt(-1) == 0 && s.revision() == 0,
          "next command missed attached empty selection");
    notifyHost = {};
}

void hostUpdates(Session& s) {
    s.setSelection(std::vector<Id>{"v1"});
    const QJsonObject selected{{"objects", "selected"}};
    const QJsonObject find{{"name", "query.find"}, {"args", selected}};
    const QJsonArray steps{find, QJsonObject{{"name", "test.progress"}}, find};
    auto reply = s.run("project.batch", {{"steps", steps}}, Author::Mcp);
    check(bool(reply), "batch refused");
    if (reply) {
        const auto all = reply.value().value["results"].toArray();
        std::printf("batch: %s\n", QJsonDocument(all).toJson(QJsonDocument::Compact).constData());
        check(all.size() == 3 && all[0].toObject()["ids"].toArray() == QJsonArray{"v1"} &&
                  all[2].toObject()["ids"].toArray() == QJsonArray{"v1"},
              "selection changed within one batch");
    }
    const auto next = s.run("query.find", selected, Author::Mcp);
    check(next && next.value().value["ids"].toArray() == QJsonArray{"v2"} && s.revision() == 0,
          "next command selection");
    const auto edit = s.run("sheet.rename", {{"id", "s1"}, {"name", "Back"}}, Author::Cli);
    const auto after = s.version();
    s.setSelection(std::nullopt);
    check(edit && s.lastCommit() && s.lastCommit()->revision == 1 && s.version() == after &&
              s.revision() == 1 && s.history().steps.size() == 1,
          "detaching lost a journal record");
    auto detached = s.run("query.find", selected, Author::Cli);
    check(!detached && detached.error().code == "no_gui", "detach did not clear selection");
}
} // namespace

int main() {
    Registry r;
    if (!addStructureCommands(r) || !addQueryCommands(r))
        return 2;
    // Simulate a host callback during a long-running step, all on one
    // thread. No nested Session::run or selection command is involved.
    std::function<void()> notifyHost;
    Command progress;
    progress.name = "test.progress";
    progress.summary = "Notify the test host.";
    progress.run = [&](CommandContext&, const Arguments&) -> Result<QJsonObject> {
        notifyHost();
        return QJsonObject{};
    };
    if (!r.add(std::move(progress)))
        return 2;
    Session s(r, drawing());
    notifyHost = [&] { s.setSelection(std::vector<Id>{"v2"}); };
    selectorCollisions(r);
    staleMembers(r);
    childrenPages(r);
    pageBytes(r);
    pages(s);
    hostUpdates(s);
    hostAttachment(r, notifyHost);
    std::printf("%d failures\n", failures);
    return failures != 0;
}
