// SPDX-License-Identifier: EUPL-1.2
#include "doc/command.h"

#include <QJsonArray>
#include <cstdio>

using namespace hobel::doc;

int main() {
    int failures = 0;
    const auto expect = [&](bool ok, const char* why) {
        if (!ok) {
            std::fprintf(stderr, "%s\n", why);
            ++failures;
        }
    };
    Command read;
    read.name = QStringLiteral("import.list");
    read.summary = QStringLiteral("Read drawings.");
    read.run = [](CommandContext&, const Arguments&) -> Result<QJsonObject> {
        return QJsonObject{};
    };
    const QJsonArray paths{QStringLiteral("a"), QStringLiteral("../b")};
    read.arguments = {
        Field::of(ValueType::InputFile, "paths", "Drawing paths.").many(1, 2).orElse(paths)};
    Command batch = read;
    batch.name = QStringLiteral("project.batch");
    batch.effect = Command::Effect::Modifies;
    batch.arguments = {Field::of(ValueType::Call, "steps", "Steps.").many(1, 1024).require()};
    Registry reg;
    if (!reg.add(read) || !reg.add(batch))
        return 10;
    const auto run = [&](QJsonArray steps) {
        return reg.check(batch, {{QStringLiteral("steps"), steps}});
    };
    const QJsonObject item{{QStringLiteral("name"), read.name}};
    QJsonArray steps;
    for (int i = 0; i < 1024; ++i)
        steps.append(item);
    const auto full = run(steps);
    if (!full)
        return 11;
    const auto replay = reg.check(batch, full.value().json());
    expect(replay && replay.value().json() == full.value().json(),
           "checking a second time changed defaults");
    const auto files = reg.files(batch, full.value());
    expect(files.size() == 2048 && files.back().step == 1023 && !files.back().writes &&
               files.back().path == QStringLiteral("../b"),
           "a defaulted nested file escaped enumeration");
    steps.append(item);
    expect(!run(steps), "1025 steps accepted");
    QJsonObject control = item;
    control.insert(QStringLiteral("args"), QJsonObject{{QStringLiteral("if_revision"), 2}});
    const auto refused = run({item, control});
    expect(!refused && refused.error().step == 1, "step revision not refused at index 1");

    // The safe upper bound applies even in the absence of an explicit maximum.
    Command impossible = read;
    impossible.arguments = {Field::integer("n", "Count.").above(9007199254740991.)};
    expect(!declarationProblems(impossible).isEmpty(),
           "empty integer range accepted at implicit ceiling");
    // A read command must not be able to claim the batch control names.
    Command query = read;
    query.name = QStringLiteral("project.query");
    query.arguments = {Field::integer("if_revision", "Step revision.")};
    if (reg.add(query)) {
        control.insert(QStringLiteral("name"), query.name);
        expect(!run({control}), "read step accepted reserved if_revision");
    }
    return failures;
}
