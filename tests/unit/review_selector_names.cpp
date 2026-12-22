// SPDX-License-Identifier: EUPL-1.2
#include "doc/selector.h"
#include "doc_samples.h"

#include <QStringList>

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
    // Existing ids can double as names of a different kind. Two
    // different layers may also share the same literal name.
    p.sheets.push_back(
        sheet("s3", "l2",
              {layer("l3", "l1", {square("v3", 3, 0)}), layer("l4", "s2", {square("v4", 4, 0)}),
               layer("l5", "l01", {square("v5", 5, 0)}),
               layer("l6", "l9007199254740991", {square("v6", 6, 0)}),
               layer("l7", "l9007199254740992", {square("v7", 7, 0)}),
               layer("l8", "v1", {square("v8", 8, 0)})}));
    p.next = {4, 9, 9};
    if (!problems(p).empty())
        return 2;
    const auto many = [&](QString text, std::vector<Id> expected) {
        const auto first = parseSelector(text);
        if (!first) {
            ++failed;
            return;
        }
        const auto written = selectorText(first.value());
        const auto second = parseSelector(written);
        if (!second || first.value() != second.value() || selectorText(second.value()) != written) {
            std::printf("round trip failed for %s\n", qPrintable(text));
            ++failed;
            return;
        }
        auto result = resolve(p, second.value(), nullptr, "objects");
        std::vector<Id> got;
        if (result)
            for (const auto& place : result.value())
                got.push_back(place.object->id);
        else
            got.push_back(result.error().code);
        if (got != expected) {
            std::printf("unexpected targets for %s\n", qPrintable(text));
            ++failed;
        }
    };
    many(R"(layer="l1")", {"v2", "v3"});
    many(R"(layer=l1 layer="l1" layer=l1)", {"v1", "v2", "v3"});
    many(R"(layer="l1" layer=l1 layer="l1")", {"v1", "v2", "v3"});
    many(R"(sheet="s1" sheet=s1 layer="l1")", {"v2"});
    many(R"(sheet=l2 layer=s2)", {"v4"});
    many(R"(sheet="l2" layer="s2")", {"v4"});
    many("sheet=s2 layer=s2", {});
    many("layer=l01", {"v5"});
    many("layer=v1", {"v8"});
    many("layer=l9007199254740991", {"not_found"});
    many(R"(layer="l9007199254740991")", {"v6"});
    many("layer=l9007199254740992", {"v7"});
    many(R"(layer="l9007199254740991" layer=l9007199254740991)", {"not_found"});
    many(R"(layer=l1 layer="l2")", {"not_found"});
    // Apply the hint in the presence of unrelated names. Here layer=s2
    // would select v4 and sheet=l2 would select every object on s3.
    const auto tryHint = [&](const QString& id, const QString& filter, const Id& expected) {
        const auto s = parseSelector("closed\t" + id + "  kind=path", "targets");
        if (s || s.error().code != "invalid_format" || s.error().argument != "targets" ||
            !s.error().message.contains(id) || s.error().hint.count('=') != 1 ||
            !s.error().hint.split(' ').contains(filter)) {
            std::printf("wrong hint for %s\n", qPrintable(id));
            ++failed;
            return;
        }
        many("closed " + filter + " kind=path", {expected});
    };
    tryHint("s2", "sheet=s2", "v2");
    tryHint("l2", "layer=l2", "v2");
    tryHint("s9007199254740991", "sheet=s9007199254740991", "not_found");
    tryHint("l9007199254740991", "layer=l9007199254740991", "not_found");
    many("v9007199254740991", {"not_found"});
    for (const QString& bad : {QString("s0"), QString("l02"), QString("s9007199254740992"),
                               QString("l9007199254740992")}) {
        const auto s = parseSelector(bad);
        if (s || s.error().code != "invalid_format" || s.error().hint.contains("=" + bad))
            ++failed;
    }
    std::printf("%d failures\n", failed);
    return failed != 0;
}
