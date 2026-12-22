// SPDX-License-Identifier: EUPL-1.2
#include "doc/selector.h"
#include "doc_samples.h"

#include <cstdio>

int main() {
    using namespace hobel::doc;
    using namespace hobel::test;
    auto p = emptyProject();
    p.next = {3, 3, 3};
    p.sheets = {sheet("s1", "Front", {layer("l1", "Cut", {square("v1", 0, 0)})}),
                sheet("s2", "s1", {layer("l2", "l1", {square("v2", 2, 0)})})};
    if (!problems(p).empty())
        return 2;
    int failed = 0;
    const auto test = [&](QString text, QString expected) {
        const auto s = parseSelector(text);
        if (!s) {
            ++failed;
            return;
        }
        const auto back = parseSelector(selectorText(s.value()));
        if (!back || back.value() != s.value()) {
            ++failed;
            return;
        }
        auto result = resolve(p, back.value(), nullptr, "objects");
        if (!result || result.value().size() != 1 || result.value()[0].object->id != expected) {
            std::printf("%s expected only %s, got %zu objects\n", qPrintable(text),
                        qPrintable(expected), result ? result.value().size() : 0);
            ++failed;
        }
    };
    test("sheet=s1", "v1");
    test("sheet=\"s1\"", "v2");
    test("layer=l1", "v1");
    test("layer=\"l1\"", "v2");
    test("sheet=Front layer=Cut", "v1");
    test("closed width<=1 inside=3,1,2,0", "v2");
    auto sel = parseSelector("selected");
    if (!sel)
        return 2;
    auto noGui = resolve(p, sel.value(), nullptr, "objects");
    const std::vector<Id> empty;
    auto none = resolve(p, sel.value(), &empty, "objects");
    if (noGui || noGui.error().code != "no_gui" || !none || !none.value().empty())
        ++failed;
    auto gone = parseSelector("v3");
    if (!gone)
        return 2;
    auto absent = resolve(p, gone.value(), nullptr, "objects");
    if (absent || absent.error().code != "not_found")
        ++failed;
    std::printf("%d failures\n", failed);
    return failed != 0;
}
