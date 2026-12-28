// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include <QJsonArray>
#include <cstdio>
#include <functional>

int main() {
    using namespace hobel::doc;
    using namespace hobel::geom;
    Registry r;
    const auto out = [](const TextShape& shape,
                        const std::function<bool()>&) -> Result<std::vector<Contour>> {
        if (shape.weight != 520 || shape.style != "Book" || !shape.italic)
            return Error{};
        double side = shape.em;
        return std::vector<Contour>{*ContourBuilder({0, 0})
                                         .lineTo({side, 0})
                                         .lineTo({side, side})
                                         .lineTo({0, side})
                                         .close()};
    };
    if (!addTextCommands(r, out))
        return 2;
    Session s(r, hobel::test::emptyProject());
    const auto draw = [&](double x) {
        return s.run("draw.text",
                     {{"on", "s1"},
                      {"text", "I"},
                      {"family", "Test"},
                      {"style", "Book"},
                      {"weight", 520},
                      {"italic", true},
                      {"em", 0x1p-26},
                      {"at", QJsonArray{x, x}}},
                     Author::Cli);
    };
    if (!draw(0))
        return 2;
    auto before = s.version();
    auto far = draw(0x1p29);
    if (!far)
        return far.error().code == "degenerate" && s.version() == before ? 0 : 2;
    const auto& contour =
        std::get<Path>(findObject(s.project(), "v2")->object->content).contours.front();
    std::printf("committed text with length %.17g\n", contour.length());
    return contour.length() == 0;
}
