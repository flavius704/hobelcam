// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include <QJsonArray>
#include <cstdio>

int main() {
    using namespace hobel::doc;
    Registry r;
    if (!addDrawCommands(r) || !addTransformCommands(r))
        return 2;
    Session s(r, hobel::test::emptyProject());
    const QJsonArray centre{0, 0};
    if (!s.run("draw.rectangle", {{"on", "s1"}, {"corner", centre}, {"size", QJsonArray{2, 1}}},
               Author::Cli))
        return 2;
    const auto rotate = [&](double angle) {
        return s.run("transform.rotate", {{"objects", "all"}, {"angle", angle}, {"about", centre}},
                     Author::Cli);
    };
    if (!rotate(45))
        return 2;
    const auto matrix = [&]() {
        return std::get<Path>(findObject(s.project(), "v1")->object->content).matrix;
    };
    if (matrix().determinant() < .99)
        return 2;
    // Squeezing one axis is legal until the stored matrix becomes singular.
    // Rotation back onto the coordinate axes exposes cancellation.
    for (int i = 0; i < 2; ++i) {
        auto scale =
            s.run("transform.scale",
                  {{"objects", "all"}, {"about", centre}, {"x", 1e-10}, {"y", 1}}, Author::Cli);
        if (!scale)
            return scale.error().code == "degenerate" ? 0 : 2;
    }
    auto last = rotate(-45);
    if (!last)
        return last.error().code == "degenerate" ? 0 : 2;
    std::printf("committed determinant %.17g\n", matrix().determinant());
    return matrix().determinant() == 0;
}
