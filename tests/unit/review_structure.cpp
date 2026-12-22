// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"

#include <QJsonArray>
#include <cstdio>

int main() {
    using namespace hobel::doc;
    using namespace hobel::test;
    Registry reg;
    if (!addStructureCommands(reg))
        return 2;
    Project p = emptyProject();
    auto child = square("v3", 1, 2);
    auto parent = group("v1", {group("v2", {child})});
    if (!insertObject(p, "l1", 0, parent))
        return 2;
    p.next.object = 4;
    auto first = std::make_shared<Sheet>(*p.sheets[0]);
    first->unknown.push_back({"vendor", "123"});
    p.sheets[0] = first;
    Session s(reg, p);
    const auto run = [&](QString name, QJsonObject args) { return s.run(name, args, Author::Cli); };
    auto copy = run("sheet.duplicate", {{"id", "s1"}, {"position", 0}});
    if (!copy || copy.value().changes.created.size() != 5 || !problems(s.project()).empty())
        return 3;
    const auto& sheet = *s.project().sheets[0];
    const auto leaf = findObject(s.project(), "v6");
    if (sheet.activeLayer != "l2" || sheet.unknown != first->unknown || !leaf || !leaf->group ||
        leaf->group->id != "v5" || leaf->sheet != &sheet)
        return 4;
    for (int i = 0; i < 2; ++i) {
        if (!run("layer.lock", {{"id", "l2"}}) || s.revision() != 2)
            return 5;
    }
    const auto before = s.version();
    const QJsonArray steps{
        QJsonObject{{"name", "sheet.duplicate"}, {"args", QJsonObject{{"id", "s2"}}}},
        QJsonObject{{"name", "layer.rename"}, {"args", QJsonObject{{"id", "l2"}, {"name", ""}}}}};
    auto bad = run("project.batch", {{"steps", steps}});
    if (bad || bad.error().step != 1 || s.version() != before || s.lastCommit())
        return 6;
    auto wrong = run("layer.lock", {{"id", "s2"}});
    if (wrong || wrong.error().code != "not_found")
        return 7;
    auto removed = run("sheet.remove", {{"id", "s2"}});
    if (!removed || removed.value().changes.deleted.size() != 5)
        return 8;
    if (!run("project.undo", {}) || !sameContent(s.project(), *before))
        return 9;
    std::puts("nested copy, retry, rollback, wrong kind, locked sheet removal and undo passed");
}
