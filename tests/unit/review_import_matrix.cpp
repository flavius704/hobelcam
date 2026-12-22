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
    if (!addTransformCommands(r))
        return 2;
    auto p = emptyProject();
    auto shape = std::make_shared<Object>(*square("v1", 0, 0, 10));
    auto& path = std::get<Path>(shape->content);
    path.live = RectangleShape{0, 0, 10, 10, 0};
    // This finite matrix is invertible, though outside the numerical
    // inverse threshold. The two columns differ only in the second row.
    path.matrix = {1, 0, 1, 0x1p-60, 0, 0};
    path.contours.front() = path.contours.front().transformed(path.matrix);
    if (!insertObject(p, "l1", 0, shape))
        return 2;
    p.next.object = 2;
    if (!problems(p).empty())
        return 2;
    Session s(r, p);
    auto before = s.version();
    auto result =
        s.run("transform.rotate", {{"objects", "v1"}, {"about", QJsonArray{0, 0}}, {"angle", 45}},
              Author::Cli);
    if (!result)
        return s.version() == before && result.error().code == "degenerate" ? 0 : 2;
    auto m = std::get<Path>(findObject(s.project(), "v1")->object->content).matrix;
    std::printf("determinant before %.17g, after %.17g\n", path.matrix.determinant(),
                m.determinant());
    return m.determinant() == 0;
}
