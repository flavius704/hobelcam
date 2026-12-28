// SPDX-License-Identifier: EUPL-1.2
// Reviewer's checks for the memory that undo keeps: what every command leaves in the lists of a
// document, and that going back and forth finds each version as it was.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QTest>

using namespace hobel;
using namespace hobel::doc;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        if (!addStructureCommands(made) || !addDrawCommands(made) || !addTransformCommands(made) ||
            !addArrangeCommands(made) || !addShapeCommands(made))
            qFatal("The commands do not follow the registry rules.");
        return made;
    }();
    return r;
}

struct Step {
    const char* name;
    const char* args;
};

// The objects are numbered from v1 in the order they are drawn.
const Step kSteps[] = {
    {"draw.rectangle", R"({"on":"l1","corner":[0,0],"size":[5,5]})"},      // v1
    {"draw.rectangle", R"({"on":"l1","corner":[10,0],"size":[5,5]})"},     // v2
    {"draw.rectangle", R"({"on":"l1","corner":[20,0],"size":[5,5]})"},     // v3
    {"draw.rectangle", R"({"on":"l1","corner":[30,0],"size":[5,5]})"},     // v4
    {"draw.rectangle", R"({"on":"l1","corner":[40,0],"size":[5,5]})"},     // v5
    {"draw.line", R"({"on":"l1","from":[0,50],"to":[10,50]})"},            // v6
    {"draw.line", R"({"on":"l1","from":[10,50],"to":[10,60]})"},           // v7
    {"draw.circle", R"({"on":"l1","centre":[80,80],"radius":4})"},         // v8
    {"draw.circle", R"({"on":"l1","centre":[83,80],"radius":4})"},         // v9
    {"draw.circle", R"({"on":"l1","centre":[100,100],"radius":4})"},       // v10
    {"draw.circle", R"({"on":"l1","centre":[110,100],"radius":4})"},       // v11
    {"draw.circle", R"({"on":"l1","centre":[120,100],"radius":4})"},       // v12
    {"draw.circle", R"({"on":"l1","centre":[130,100],"radius":4})"},       // v13
    {"draw.circle", R"({"on":"l1","centre":[140,100],"radius":4})"},       // v14
    {"draw.rectangle", R"({"on":"l1","corner":[100,90],"size":[20,20]})"}, // v15
    {"arrange.group", R"({"objects":"v1 v2 v3 v4 v5 v6 v7"})"},            // v16
    {"arrange.group", R"({"objects":"v10 v11 v12 v13 v14"})"},             // v17
    {"transform.move", R"({"objects":"v16","by":[1,1]})"},
    {"arrange.copy", R"({"objects":"v16"})"},
    {"arrange.convert-to-path", R"({"objects":"v16"})"},
    {"path.join", R"({"objects":"v16"})"},
    {"path.split", R"({"object":"v2","at":[[12,1],[14,6]]})"},
    {"draw.line", R"({"on":"l1","from":[23,-5],"to":[23,15]})"},
    {"path.trim", R"({"object":"v3","at":[22,1]})"},
    {"boolean.subtract", R"({"objects":"v17","cutters":"v15"})"},
    {"arrange.reorder", R"({"objects":"v16","to":"front"})"},
    {"boolean.union", R"({"objects":"v8 v9"})"},
    {"transform.array", R"({"objects":"v17","kind":"grid","columns":3,"spacing":[60,0]})"},
    {"arrange.ungroup", R"({"objects":"v16"})"},
    {"sheet.duplicate", R"({"id":"s1"})"},
    {"layer.add", R"({"sheet":"s1","name":"Holes"})"},
    {"layer.move-objects", R"({"objects":"v1 v2","to":"l3"})"},
    {"arrange.delete", R"({"objects":"v3"})"},
};

std::vector<ObjectPtr> everything(const Project& project) {
    std::vector<ObjectPtr> all;
    for (const auto& sheet : project.sheets)
        for (const auto& layer : sheet->layers)
            all.insert(all.end(), layer->objects.begin(), layer->objects.end());
    return all;
}

} // namespace

class ReviewManySteps : public QObject {
    Q_OBJECT
private slots:
    void noCommandLeavesRoomToSpare();
};

void ReviewManySteps::noCommandLeavesRoomToSpare() {
    Session session(registry(), test::emptyProject());
    std::vector<std::vector<ObjectPtr>> were{everything(session.project())};
    std::vector<std::vector<Id>> ids{test::objectIds(session.project())};
    QStringList left;
    for (const Step& step : kSteps) {
        const auto args = QJsonDocument::fromJson(step.args).object();
        const auto reply = session.run(str(step.name), args, Author::Gui, 1);
        if (!reply) {
            left += QStringLiteral("%1 refused: %2").arg(str(step.name), reply.error().message);
            continue;
        }
        if (session.history().steps.size() + 1 == were.size())
            left += str(step.name) + str(" did nothing");
        else {
            were.push_back(everything(session.project()));
            ids.push_back(test::objectIds(session.project()));
        }
        if (const std::size_t room = test::roomToSpare(session.project()); room > 0)
            left += QStringLiteral("%1 left room for %2").arg(str(step.name)).arg(room);
    }
    // Each version is there again, with the very same objects.
    for (std::size_t i = were.size() - 1; i-- > 0;) {
        QVERIFY(session.run(str("project.undo"), {}, Author::Gui, 1));
        QVERIFY(everything(session.project()) == were[i]);
        QCOMPARE(test::objectIds(session.project()), ids[i]);
    }
    for (std::size_t i = 1; i < were.size(); ++i) {
        QVERIFY(session.run(str("project.redo"), {}, Author::Gui, 1));
        QVERIFY(everything(session.project()) == were[i]);
    }
    QVERIFY2(left.isEmpty(), qPrintable(left.join(str("\n"))));
}

QTEST_GUILESS_MAIN(ReviewManySteps)
#include "review_many_steps.moc"
