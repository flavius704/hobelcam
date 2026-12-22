// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include <QJsonArray>
#include <cstdio>

int main() {
    using namespace hobel::doc;
    using namespace hobel::test;
    Registry r;
    if (!addArrangeCommands(r) || !addTransformCommands(r))
        return 2;
    Project p = emptyProject();
    p.sheets = {
        sheet("s1", "Front", {layer("l1", "Cut", {square("v1", 0, 0), square("v2", 2, 0)})})};
    p.next.object = 3;
    Session s(r, p);
    const auto groupAll = [&]() {
        return s.run("arrange.group", {{"objects", "all"}}, Author::Cli);
    };
    if (!groupAll())
        return 2;
    const auto copied =
        s.run("transform.array",
              {{"objects", "all"}, {"kind", "grid"}, {"columns", 2}, {"spacing", QJsonArray{5, 0}}},
              Author::Cli);
    if (!copied || copied.value().changes.created.size() != 3 || !problems(s.project()).empty())
        return 2;
    for (int depth = 2; depth <= 32; ++depth)
        if (!groupAll())
            return 2;
    const auto before = s.version();
    auto tooDeep = groupAll();
    if (tooDeep || s.version() != before) {
        std::puts("accepted group nesting 33");
        return 1;
    }
    return 0;
}
