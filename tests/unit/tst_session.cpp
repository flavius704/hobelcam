// SPDX-License-Identifier: EUPL-1.2
#include "doc/session.h"
#include "doc_samples.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <random>

using namespace hobel;
using namespace hobel::doc;
using hobel::test::emptyProject;
using hobel::test::square;

namespace {

QString str(const char* text) { return QString::fromLatin1(text); }

Error failure(const char* code, const char* argument = "") {
    return {str(code), str("Refused."), {}, str(argument)};
}

// The error code, or "accepted", so that a wrong success fails the comparison.
template <typename T>
QString code(const Result<T>& result) {
    return result ? QStringLiteral("accepted") : result.error().code;
}

QString list(const std::vector<Id>& ids) {
    QStringList all(ids.begin(), ids.end());
    return all.join(u' ');
}

Command declare(const char* name, Command::Effect effect, std::vector<Field> arguments,
                CommandHandler run) {
    Command c;
    c.name = str(name);
    c.summary = str("For the tests.");
    c.effect = effect;
    c.arguments = std::move(arguments);
    c.run = std::move(run);
    return c;
}

constexpr auto kModifies = Command::Effect::Modifies;
constexpr auto kReads = Command::Effect::Reads;

// Commands that use the context the way real ones will.
Registry testCommands() {
    Registry r;
    const auto add = [&](Command c) {
        if (!r.add(std::move(c)))
            qFatal("A test command does not follow the registry rules.");
    };
    add(declare("test.add", kModifies,
                {Field::of(ValueType::Id, "into", "Layer or group.").require(),
                 Field::number("x", "Where.").orElse(0)},
                [](CommandContext& ctx, const Arguments& a) -> Result<QJsonObject> {
                    const auto id = ctx.newId(IdKind::Object);
                    if (!id)
                        return id.error();
                    if (!insertObject(ctx.project(), a.text("into"), 9999,
                                      square(id.value(), a.number("x"), 0)))
                        return failure("not_found", "into");
                    return QJsonObject{{str("id"), id.value()}};
                }));
    add(declare("test.remove", kModifies, {Field::of(ValueType::Id, "id", "What.").require()},
                [](CommandContext& ctx, const Arguments& a) -> Result<QJsonObject> {
                    if (!removeItem(ctx.project(), a.text("id")))
                        return failure("not_found", "id");
                    return QJsonObject{};
                }));
    add(declare("test.rename", kModifies,
                {Field::of(ValueType::Id, "id", "Layer.").require(),
                 Field::text("name", "New name.").require()},
                [](CommandContext& ctx, const Arguments& a) -> Result<QJsonObject> {
                    const auto place = findLayer(ctx.project(), a.text("id"));
                    if (!place)
                        return failure("not_found", "id");
                    auto layer = std::make_shared<Layer>(*place->layer);
                    layer->name = a.text("name");
                    replaceLayer(ctx.project(), std::move(layer));
                    return QJsonObject{};
                }));
    // Changes the copy and takes an id, then fails.
    add(declare("test.add-then-fail", kModifies, {},
                [](CommandContext& ctx, const Arguments&) -> Result<QJsonObject> {
                    const auto id = ctx.newId(IdKind::Object);
                    insertObject(ctx.project(), str("l1"), 0, square(id.value(), 0, 0));
                    return failure("planned");
                }));
    // Takes an id and leaves the project as it was.
    add(declare("test.nothing", kModifies, {},
                [](CommandContext& ctx, const Arguments&) -> Result<QJsonObject> {
                    (void)ctx.newId(IdKind::Object);
                    return QJsonObject{};
                }));
    add(declare("test.count", kReads, {},
                [](CommandContext& ctx, const Arguments&) -> Result<QJsonObject> {
                    return QJsonObject{
                        {str("objects"), qint64(test::objectIds(ctx.project()).size())}};
                }));
    add(declare("test.sneaky", kReads, {},
                [](CommandContext& ctx, const Arguments&) -> Result<QJsonObject> {
                    ctx.project().name = str("Changed");
                    return QJsonObject{};
                }));
    add(declare("test.batch", kModifies,
                {Field::of(ValueType::Call, "steps", "Commands.").many(1, 1024).require()},
                [](CommandContext& ctx, const Arguments& a) -> Result<QJsonObject> {
                    const auto done = ctx.runSteps(a.list("steps"));
                    if (!done)
                        return done.error();
                    return QJsonObject{};
                }));
    // Would take 100 rounds, and stops as soon as it is told to.
    add(declare("test.long", kModifies, {},
                [](CommandContext& ctx, const Arguments&) -> Result<QJsonObject> {
                    const auto id = ctx.newId(IdKind::Object);
                    insertObject(ctx.project(), str("l1"), 0, square(id.value(), 0, 0));
                    for (int i = 0; i < 100; ++i)
                        if (!ctx.goesOn(i / 100.0, str("Drilling")))
                            return CommandContext::cancelled();
                    return QJsonObject{};
                }));
    // A step that tries to undo from inside a batch.
    add(declare("test.undo-inside", kModifies, {},
                [](CommandContext& ctx, const Arguments&) -> Result<QJsonObject> {
                    const auto done = ctx.undo();
                    if (!done)
                        return done.error();
                    return QJsonObject{};
                }));
    // Runs a step that no registry check has seen, as a careless command might.
    add(declare("test.run-given", kModifies,
                {Field::text("step", "Command name.").require(),
                 Field::boolean("undo_first", "Undo before the step.").orElse(false)},
                [](CommandContext& ctx, const Arguments& a) -> Result<QJsonObject> {
                    if (a.boolean("undo_first") && !ctx.undo())
                        return failure("planned");
                    const auto done = ctx.runSteps(
                        {QJsonObject{{str("name"), a.text("step")}, {str("args"), QJsonObject{}}}});
                    if (!done)
                        return done.error();
                    return QJsonObject{};
                }));
    // Commands that misuse undo.
    add(declare("test.undo-and-rename", kModifies, {},
                [](CommandContext& ctx, const Arguments&) -> Result<QJsonObject> {
                    if (!ctx.undo())
                        return failure("planned");
                    const auto place = findLayer(ctx.project(), str("l1"));
                    auto layer = std::make_shared<Layer>(*place->layer);
                    layer->name = str("Changed");
                    replaceLayer(ctx.project(), std::move(layer));
                    return QJsonObject{};
                }));
    // Undo keeps the counters, so the journal entry for it can carry them unchanged.
    add(declare("test.undo-and-take", kModifies, {},
                [](CommandContext& ctx, const Arguments&) -> Result<QJsonObject> {
                    if (!ctx.undo())
                        return failure("planned");
                    (void)ctx.newId(IdKind::Layer);
                    return QJsonObject{};
                }));
    add(declare("test.undo-twice", kModifies, {},
                [](CommandContext& ctx, const Arguments&) -> Result<QJsonObject> {
                    if (!ctx.undo())
                        return failure("planned");
                    const auto again = ctx.undo();
                    if (!again)
                        return again.error();
                    return QJsonObject{};
                }));
    Command alone = declare("test.alone", kModifies, {},
                            [](CommandContext&, const Arguments&) -> Result<QJsonObject> {
                                return QJsonObject{};
                            });
    alone.allowedInBatch = false;
    add(std::move(alone));
    add(declare("test.steps", kReads, {},
                [](CommandContext& ctx, const Arguments&) -> Result<QJsonObject> {
                    return QJsonObject{{str("steps"), qint64(ctx.history().steps.size())},
                                       {str("cursor"), qint64(ctx.history().cursor)}};
                }));
    for (const char* name : {"test.undo", "test.redo"}) {
        Command c = declare(name, kModifies, {},
                            [undo = QLatin1String(name) == QLatin1String("test.undo")](
                                CommandContext& ctx, const Arguments&) -> Result<QJsonObject> {
                                const auto done = undo ? ctx.undo() : ctx.redo();
                                if (!done)
                                    return done.error();
                                return QJsonObject{};
                            });
        c.allowedInBatch = false;
        add(std::move(c));
    }
    return r;
}

QJsonObject args(std::initializer_list<std::pair<const char*, QJsonValue>> values) {
    QJsonObject o;
    for (const auto& [k, v] : values)
        o.insert(QLatin1String(k), v);
    return o;
}

QJsonObject step(const char* name, QJsonObject arguments = {}) {
    return QJsonObject{{str("name"), str(name)}, {str("args"), arguments}};
}

// Remembers what it was asked, and answers as it is told.
struct Watch final : RunWatch {
    bool cancelled = false;
    std::optional<Error> refusal;

    int asked = 0;
    std::int64_t revision = -1;
    QJsonObject value;
    QString created;
    std::optional<Project> after;
    std::vector<std::pair<std::optional<double>, QString>> reports;

    bool isCancelled() const override { return cancelled; }
    void progress(std::optional<double> fraction, const QString& message) override {
        reports.emplace_back(fraction, message);
    }
    std::optional<Error> admit(const Reply& reply, const Project* project) override {
        ++asked;
        revision = reply.revision;
        value = reply.value;
        created = list(reply.changes.created);
        after = project ? std::optional(*project) : std::nullopt;
        return refusal;
    }
};

// Equal apart from the id counters, which undo leaves as they are.
bool sameApartFromCounters(const Project& a, Project b) {
    b.next = a.next;
    return sameContent(a, b);
}

} // namespace

class TestSession : public QObject {
    Q_OBJECT

private slots:
    void commandMakesOneStep();
    void refusalChangesNothing();
    void noOpKeepsRevision();
    void dryRunChangesNothing();
    void ifRevision();
    void reads();
    void batchIsOneStep();
    void batchRefusalNamesTheStep();
    void undoAndRedo();
    void undoMisused();
    void idsRunOut();
    void undoKeepsCounters();
    void newStepDropsRedo();
    void replayRebuildsTheSession();
    void replayRefusesWhatDoesNotFit();
    void replayKeepsCounters();
    void checkpoint();
    void gateComesBeforeTheCommit();
    void gateRefuses();
    void gateForMoves();
    void longCommandStops();
    void batchStopsBetweenSteps();
    void randomSequences();

private:
    Registry m_registry = testCommands();
};

void TestSession::commandMakesOneStep() {
    Session session(m_registry, emptyProject(), 5);
    const auto reply = session.run(str("test.add"), args({{"into", str("l1")}}), Author::Mcp);
    QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message));
    QCOMPARE(reply.value().value.value(str("id")).toString(), str("v1"));
    QCOMPARE(reply.value().revision, 6);
    QCOMPARE(list(reply.value().changes.created), str("v1"));
    QCOMPARE(list(reply.value().changes.changed), str("l1"));
    QCOMPARE(list(reply.value().changes.deleted), QString());
    QCOMPARE(reply.value().merged(),
             (QJsonObject{{str("id"), str("v1")},
                          {str("revision"), 6},
                          {str("created"), QJsonArray{str("v1")}},
                          {str("changed"), QJsonArray{str("l1")}},
                          {str("deleted"), QJsonArray{}}}));
    QCOMPARE(session.revision(), 6);
    QVERIFY(session.canUndo());
    QCOMPARE(session.history().steps.back(), (StepInfo{str("test.add"), Author::Mcp}));
    QVERIFY(findObject(session.project(), str("v1")));
    QVERIFY(session.lastCommit());
    QCOMPARE(session.lastCommit()->kind, Commit::Kind::Step);
    QCOMPARE(session.lastCommit()->revision, 6);
}

void TestSession::refusalChangesNothing() {
    Session session(m_registry, emptyProject());
    const ProjectPtr before = session.version();
    for (const char* name : {"test.add-then-fail", "test.undo", "test.redo"}) {
        const auto reply = session.run(str(name), {}, Author::Gui);
        QVERIFY(!reply);
        QCOMPARE(session.version(), before);
        QCOMPARE(session.revision(), 0);
        QVERIFY(!session.lastCommit());
    }
    QCOMPARE(code(session.run(str("test.undo"), {}, Author::Gui)), str("no_history"));
    QCOMPARE(code(session.run(str("test.add"), args({{"into", str("l9")}}), Author::Gui)),
             str("not_found"));
    QCOMPARE(code(session.run(str("test.add"), {}, Author::Gui)), str("missing_argument"));
    QCOMPARE(code(session.run(str("test.nope"), {}, Author::Gui)), str("unknown_command"));
    // No id was used up by the refused commands.
    const auto reply = session.run(str("test.add"), args({{"into", str("l1")}}), Author::Gui);
    QCOMPARE(reply.value().value.value(str("id")).toString(), str("v1"));
}

void TestSession::noOpKeepsRevision() {
    Session session(m_registry, emptyProject(), 3);
    const auto reply = session.run(str("test.nothing"), {}, Author::Cli);
    QVERIFY(reply);
    QCOMPARE(reply.value().revision, 3);
    QCOMPARE(list(reply.value().changes.created) + list(reply.value().changes.changed), QString());
    QVERIFY(!session.canUndo());
    QVERIFY(!session.lastCommit());
    QCOMPARE(session.project().next.object, 1); // the id it took is not used up

    // Renaming to the same name is no change either.
    QVERIFY(session.run(str("test.rename"), args({{"id", str("l1")}, {"name", str("Layer 1")}}),
                        Author::Cli));
    QCOMPARE(session.revision(), 3);
}

void TestSession::dryRunChangesNothing() {
    Session session(m_registry, emptyProject());
    const ProjectPtr before = session.version();
    const auto reply = session.run(
        str("test.add"), args({{"into", str("l1")}, {"dry_run", true}}), Author::Mcp);
    QVERIFY(reply);
    QCOMPARE(list(reply.value().changes.created), str("v1"));
    QCOMPARE(reply.value().revision, 0);
    QCOMPARE(session.version(), before);
    QVERIFY(!session.lastCommit());
    // The id it reported is not used up.
    const auto real = session.run(str("test.add"), args({{"into", str("l1")}}), Author::Mcp);
    QCOMPARE(real.value().value.value(str("id")).toString(), str("v1"));

    // A dry undo reports and does not move.
    const auto dryUndo = session.run(str("test.undo"), args({{"dry_run", true}}), Author::Mcp);
    QVERIFY(dryUndo);
    QCOMPARE(list(dryUndo.value().changes.deleted), str("v1"));
    QCOMPARE(session.revision(), 1);
    QVERIFY(findObject(session.project(), str("v1")));
}

void TestSession::ifRevision() {
    Session session(m_registry, emptyProject(), 7);
    const auto old = session.run(str("test.add"), args({{"into", str("l1")}, {"if_revision", 6}}),
                                 Author::Mcp);
    QVERIFY(!old);
    QCOMPARE(old.error().code, str("revision_conflict"));
    QVERIFY(old.error().message.contains(str("7")));
    QCOMPARE(session.revision(), 7);
    QVERIFY(session.run(str("test.add"), args({{"into", str("l1")}, {"if_revision", 7}}),
                        Author::Mcp));
    QCOMPARE(session.revision(), 8);
}

void TestSession::gateComesBeforeTheCommit() {
    Session session(m_registry, emptyProject());
    Watch watch;
    const auto run = [&](const char* name, const QJsonObject& given = {}) {
        return session.run(str(name), given, Author::Mcp, 1, &watch);
    };
    auto reply = run("test.add", args({{"into", str("l1")}}));
    QVERIFY(reply);
    QCOMPARE(watch.asked, 1);
    QCOMPARE(watch.revision, 1);
    QCOMPARE(reply.value().revision, 1);
    QCOMPARE(watch.value, reply.value().value);
    QCOMPARE(watch.created, str("v1"));
    QVERIFY(watch.after && sameContent(*watch.after, session.project()));

    // What a preview leads to is known, but its revision never comes.
    reply = run("test.add", args({{"into", str("l1")}, {"dry_run", true}}));
    QVERIFY(reply);
    QCOMPARE(watch.asked, 2);
    QCOMPARE(watch.revision, 1);
    QCOMPARE(watch.created, str("v2"));
    QVERIFY(watch.after && !sameContent(*watch.after, session.project()));
    QCOMPARE(session.revision(), 1);

    QVERIFY(run("test.nothing"));
    QCOMPARE(watch.asked, 3);
    QCOMPARE(watch.revision, 1);
    QVERIFY(!watch.after);
    QVERIFY(run("test.count"));
    QCOMPARE(watch.asked, 4);
    QCOMPARE(watch.revision, 1);
    QVERIFY(!watch.after);

    // Nobody is asked about what does not come to an end.
    QCOMPARE(code(run("test.add-then-fail")), str("planned"));
    QCOMPARE(code(run("test.sneaky")), str("internal_error"));
    QCOMPARE(code(run("test.none")), str("unknown_command"));
    QCOMPARE(watch.asked, 4);
}

void TestSession::gateRefuses() {
    Session session(m_registry, emptyProject());
    QVERIFY(session.run(str("test.add"), args({{"into", str("l1")}}), Author::Cli));
    QVERIFY(session.run(str("test.undo"), {}, Author::Cli));
    const History before = session.history();
    Watch watch;
    watch.refusal = failure("limit");
    watch.refusal->data = args({{"allowed", 8}});
    for (const char* name : {"test.long", "test.nothing", "test.count", "test.redo"}) {
        const auto refused = session.run(str(name), {}, Author::Cli, 1, &watch);
        QVERIFY(!refused);
        QCOMPARE(refused.error(), *watch.refusal);
        QVERIFY(!session.lastCommit());
        QCOMPARE(session.revision(), before.revision);
        QCOMPARE(session.history().versions, before.versions);
        QCOMPARE(session.history().steps, before.steps);
        QCOMPARE(session.history().cursor, before.cursor);
    }
    QCOMPARE(watch.asked, 4);
    // Not even the redo is lost, or the id.
    QVERIFY(session.canRedo());
    const auto next = session.run(str("test.add"), args({{"into", str("l1")}}), Author::Cli);
    QVERIFY(next);
    QCOMPARE(list(next.value().changes.created), str("v2"));
}

void TestSession::gateForMoves() {
    Session session(m_registry, emptyProject());
    QVERIFY(session.run(str("test.add"), args({{"into", str("l1")}}), Author::Cli));
    Watch watch;
    for (const char* name : {"test.undo", "test.redo"}) {
        const std::int64_t before = session.revision();
        const auto reply = session.run(str(name), {}, Author::Cli, 1, &watch);
        QVERIFY(reply);
        QCOMPARE(reply.value().revision, before + 1);
        QCOMPARE(session.revision(), before + 1);
        QCOMPARE(watch.revision, before + 1);
        QVERIFY(watch.after && sameContent(*watch.after, session.project()));
    }
    // An undone step that changed nothing cannot exist, but a preview of undo can.
    const auto preview =
        session.run(str("test.undo"), args({{"dry_run", true}}), Author::Cli, 1, &watch);
    QVERIFY(preview);
    QCOMPARE(preview.value().revision, session.revision());
    QCOMPARE(watch.revision, session.revision());
    QVERIFY(watch.after && !sameContent(*watch.after, session.project()));
}

void TestSession::longCommandStops() {
    Session session(m_registry, emptyProject());
    Watch watch;
    QVERIFY(session.run(str("test.long"), {}, Author::Cli, 1, &watch));
    QCOMPARE(watch.reports.size(), std::size_t(100));
    QCOMPARE(watch.reports[50].first, 0.5);
    QCOMPARE(watch.reports[50].second, str("Drilling"));

    // A batch tells its steps. Inside one its own fractions would mislead.
    watch.reports.clear();
    const auto batch = args({{"steps", QJsonArray{step("test.long"), step("test.long")}}});
    QVERIFY(session.run(str("test.batch"), batch, Author::Cli, 1, &watch));
    using Report = std::pair<std::optional<double>, QString>;
    QCOMPARE(watch.reports, (std::vector<Report>{{0.0, str("Step 1 of 2: test.long")},
                                                 {0.5, str("Step 2 of 2: test.long")}}));

    watch.reports.clear();
    watch.cancelled = true;
    watch.asked = 0;
    const Project before = session.project();
    QCOMPARE(code(session.run(str("test.long"), {}, Author::Cli, 1, &watch)), str("cancelled"));
    QCOMPARE(code(session.run(str("test.batch"), batch, Author::Cli, 1, &watch)), str("cancelled"));
    QCOMPARE(watch.reports.size(), std::size_t(2));
    QCOMPARE(watch.asked, 0);
    QCOMPARE(session.revision(), 2);
    QVERIFY(sameContent(session.project(), before));
}

// Also when no step ever asks whether to go on.
void TestSession::batchStopsBetweenSteps() {
    struct StopsAt final : RunWatch {
        std::size_t at = 0;
        std::size_t reports = 0;
        bool isCancelled() const override { return reports > at; }
        void progress(std::optional<double>, const QString&) override { ++reports; }
        std::optional<Error> admit(const Reply&, const Project*) override { return {}; }
    };
    const QJsonObject add = step("test.add", args({{"into", str("l1")}}));
    const auto batch = args({{"steps", QJsonArray{add, add, add}}});
    for (std::size_t at = 0; at < 4; ++at) {
        Session session(m_registry, emptyProject());
        const Project before = session.project();
        StopsAt watch;
        watch.at = at;
        const auto reply = session.run(str("test.batch"), batch, Author::Cli, 1, &watch);
        QCOMPARE(watch.reports, std::min(at + 1, std::size_t(3)));
        if (at == 3) {
            QVERIFY(reply);
            continue;
        }
        QCOMPARE(code(reply), str("cancelled"));
        QVERIFY(!reply.error().step); // no step was refused
        QCOMPARE(session.revision(), 0);
        QVERIFY(sameContent(session.project(), before));
    }
}

void TestSession::reads() {
    Session session(m_registry, emptyProject());
    QVERIFY(session.run(str("test.add"), args({{"into", str("l1")}}), Author::Cli));
    const auto count = session.run(str("test.count"), {}, Author::Cli);
    QVERIFY(count);
    QCOMPARE(count.value().value.value(str("objects")).toInteger(), 1);
    QCOMPARE(count.value().revision, 1);
    QVERIFY(!count.value().modifies);
    QCOMPARE(count.value().merged(), count.value().value);
    QVERIFY(!session.lastCommit());
    // A read takes no dry_run.
    QCOMPARE(code(session.run(str("test.count"), args({{"dry_run", true}}), Author::Cli)),
             str("unknown_argument"));

    const ProjectPtr before = session.version();
    const auto sneaky = session.run(str("test.sneaky"), {}, Author::Cli);
    QVERIFY(!sneaky);
    QCOMPARE(sneaky.error().code, str("internal_error"));
    QCOMPARE(session.version(), before);
    QCOMPARE(session.revision(), 1);
}

void TestSession::batchIsOneStep() {
    Session session(m_registry, emptyProject());
    const QJsonArray steps{step("test.add", args({{"into", str("l1")}})),
                           step("test.add", args({{"into", str("l1")}, {"x", 5}})),
                           step("test.remove", args({{"id", str("v1")}})),
                           step("test.rename", args({{"id", str("l1")}, {"name", str("Oak")}}))};
    const auto reply = session.run(str("test.batch"), args({{"steps", steps}}), Author::Mcp);
    QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message));
    // One net change: v1 came and went, so it is in no list.
    QCOMPARE(list(reply.value().changes.created), str("v2"));
    QCOMPARE(list(reply.value().changes.changed), str("l1"));
    QCOMPARE(list(reply.value().changes.deleted), QString());
    QCOMPARE(session.revision(), 1);
    QCOMPARE(session.history().steps.size(), std::size_t(1));
    QCOMPARE(session.history().steps[0].command, str("test.batch"));
    QVERIFY(session.run(str("test.undo"), {}, Author::Mcp));
    QVERIFY(sameApartFromCounters(emptyProject(), session.project()));
    // Undo does not give v1 and v2 back.
    QCOMPARE(session.project().next.object, 3);
}

void TestSession::batchRefusalNamesTheStep() {
    Session session(m_registry, emptyProject());
    const ProjectPtr before = session.version();
    const auto refuse = [&](QJsonArray steps) {
        const auto reply = session.run(str("test.batch"), args({{"steps", steps}}), Author::Mcp);
        return reply ? failure("accepted") : reply.error();
    };
    const auto addStep = step("test.add", args({{"into", str("l1")}}));

    Error e = refuse({addStep, addStep, step("test.remove", args({{"id", str("v9")}}))});
    QCOMPARE(e.code, str("not_found"));
    QCOMPARE(e.step, std::optional<int>(2));
    e = refuse({addStep, step("test.add-then-fail")});
    QCOMPARE(e.code, str("planned"));
    QCOMPARE(e.step, std::optional<int>(1));
    // Caught by the registry before anything runs.
    e = refuse({addStep, step("test.undo")});
    QCOMPARE(e.code, str("not_in_batch"));
    QCOMPARE(e.step, std::optional<int>(1));
    e = refuse({step("test.add", args({{"into", str("l1")}, {"dry_run", true}}))});
    QCOMPARE(e.step, std::optional<int>(0));
    // Caught by the context.
    e = refuse({addStep, step("test.undo-inside")});
    QCOMPARE(e.code, str("not_in_batch"));
    QCOMPARE(e.step, std::optional<int>(1));
    e = refuse({step("test.batch", args({{"steps", QJsonArray{addStep}}}))});
    QCOMPARE(e.code, str("not_in_batch"));
    // Steps that only the context sees.
    const auto runGiven = [&](QJsonObject a) {
        const auto reply = session.run(str("test.run-given"), a, Author::Mcp);
        return reply ? failure("accepted") : reply.error();
    };
    for (const char* alone : {"test.undo", "test.alone"}) {
        e = runGiven(args({{"step", str(alone)}}));
        QCOMPARE(e.code, str("not_in_batch"));
        QCOMPARE(e.step, std::optional<int>(0));
    }
    // A step inside a step: test.run-given may be a step, but not at depth two.
    QVERIFY(m_registry.lookUp(str("test.run-given")));
    e = refuse({step("test.run-given", args({{"step", str("test.nothing")}}))});
    QCOMPARE(e.code, str("not_in_batch"));
    e = runGiven(args({{"step", str("test.nope")}}));
    QCOMPARE(e.code, str("unknown_command"));
    QCOMPARE(e.step, std::optional<int>(0));

    QCOMPARE(session.version(), before);
    QCOMPARE(session.revision(), 0);
    QCOMPARE(session.project().next.object, 1);
}

void TestSession::undoAndRedo() {
    Session session(m_registry, emptyProject());
    QVERIFY(session.run(str("test.add"), args({{"into", str("l1")}}), Author::Cli));
    QVERIFY(session.run(str("test.rename"), args({{"id", str("l1")}, {"name", str("Oak")}}), Author::Gui));
    const ProjectPtr last = session.version();

    auto reply = session.run(str("test.undo"), {}, Author::Gui);
    QVERIFY(reply);
    QCOMPARE(list(reply.value().changes.changed), str("l1"));
    QCOMPARE(reply.value().revision, 3);
    QCOMPARE(session.lastCommit()->kind, Commit::Kind::Undo);
    QCOMPARE(findLayer(session.project(), str("l1"))->layer->name, str("Layer 1"));
    QVERIFY(session.canRedo());

    reply = session.run(str("test.undo"), {}, Author::Gui);
    QCOMPARE(list(reply.value().changes.deleted), str("v1"));
    QCOMPARE(session.revision(), 4);
    QVERIFY(!session.canUndo());

    reply = session.run(str("test.redo"), {}, Author::Gui);
    QCOMPARE(list(reply.value().changes.created), str("v1"));
    reply = session.run(str("test.redo"), {}, Author::Gui);
    QCOMPARE(session.revision(), 6);
    QCOMPARE(session.lastCommit()->kind, Commit::Kind::Redo);
    QVERIFY(sameContent(session.project(), *last));
    QVERIFY(!session.run(str("test.redo"), {}, Author::Gui));
    QCOMPARE(session.revision(), 6);
}

void TestSession::undoMisused() {
    Session session(m_registry, emptyProject());
    QVERIFY(session.run(str("test.add"), args({{"into", str("l1")}}), Author::Cli));
    QVERIFY(session.run(str("test.add"), args({{"into", str("l1")}}), Author::Cli));
    const ProjectPtr before = session.version();
    for (const char* name : {"test.undo-and-rename", "test.undo-twice", "test.undo-and-take"}) {
        const auto reply = session.run(str(name), {}, Author::Cli);
        QVERIFY(!reply);
        QCOMPARE(reply.error().code, str("internal_error"));
    }
    // A step after undo is refused too.
    const auto reply = session.run(
        str("test.run-given"), args({{"step", str("test.nothing")}, {"undo_first", true}}),
        Author::Cli);
    QVERIFY(!reply);
    QCOMPARE(reply.error().code, str("not_in_batch"));
    QCOMPARE(session.version(), before);
    QCOMPARE(session.revision(), 2);
}

void TestSession::idsRunOut() {
    Project project = emptyProject();
    // The last number stays unused, so that the counter after the last id is still
    // an integer the file format allows.
    project.next.object = kLastIdNumber - 1;
    Session session(m_registry, project);
    const auto last = session.run(str("test.add"), args({{"into", str("l1")}}), Author::Cli);
    QVERIFY(last);
    QCOMPARE(last.value().value.value(str("id")).toString(), str("v9007199254740990"));
    QCOMPARE(session.project().next.object, kLastIdNumber);
    QVERIFY(problems(session.project()).isEmpty());
    const ProjectPtr before = session.version();
    const auto none = session.run(str("test.add"), args({{"into", str("l1")}}), Author::Cli);
    QVERIFY(!none);
    QCOMPARE(none.error().code, str("ids_exhausted"));
    QCOMPARE(session.version(), before);
    QCOMPARE(session.revision(), 1);
}

void TestSession::undoKeepsCounters() {
    Session session(m_registry, emptyProject());
    QVERIFY(session.run(str("test.add"), args({{"into", str("l1")}}), Author::Cli));
    QVERIFY(session.run(str("test.undo"), {}, Author::Cli));
    const auto again = session.run(str("test.add"), args({{"into", str("l1")}}), Author::Cli);
    QCOMPARE(again.value().value.value(str("id")).toString(), str("v2"));
    QCOMPARE(session.lastCommit()->next.object, 3);
}

void TestSession::newStepDropsRedo() {
    Session session(m_registry, emptyProject());
    QVERIFY(session.run(str("test.add"), args({{"into", str("l1")}}), Author::Cli));
    QVERIFY(session.run(str("test.add"), args({{"into", str("l1")}}), Author::Cli));
    QVERIFY(session.run(str("test.undo"), {}, Author::Cli));
    QVERIFY(session.run(str("test.rename"), args({{"id", str("l1")}, {"name", str("Oak")}}), Author::Cli));
    QVERIFY(!session.canRedo());
    QCOMPARE(session.history().versions.size(), std::size_t(3));
    QCOMPARE(session.history().steps.size(), std::size_t(2));
    QVERIFY(!findObject(session.project(), str("v2")));
    QVERIFY(historyProblems(session.history()).isEmpty());
    const auto seen = session.run(str("test.steps"), {}, Author::Cli);
    QCOMPARE(seen.value().value, (QJsonObject{{str("steps"), 2}, {str("cursor"), 2}}));
}

void TestSession::replayRebuildsTheSession() {
    Session live(m_registry, emptyProject(), 10);
    Session recovered(m_registry, emptyProject(), 10);
    const auto runAndReplay = [&](const char* name, QJsonObject a) {
        const auto reply = live.run(str(name), a, Author::Mcp);
        QVERIFY(reply);
        if (!live.lastCommit())
            return;
        const auto replayed = recovered.replay(*live.lastCommit());
        QVERIFY2(replayed, replayed ? "" : qPrintable(replayed.error().message));
    };
    runAndReplay("test.add", args({{"into", str("l1")}}));
    runAndReplay("test.add", args({{"into", str("l1")}, {"x", 3}}));
    runAndReplay("test.undo", {});
    runAndReplay("test.nothing", {});
    runAndReplay("test.rename", args({{"id", str("l1")}, {"name", str("Oak")}}));
    runAndReplay("test.undo", {});
    runAndReplay("test.redo", {});
    QCOMPARE(recovered.revision(), live.revision());
    QCOMPARE(recovered.history().cursor, live.history().cursor);
    QCOMPARE(recovered.history().steps, live.history().steps);
    QVERIFY(sameContent(recovered.project(), live.project()));
    for (std::size_t i = 0; i < live.history().versions.size(); ++i)
        QVERIFY(sameContent(*recovered.history().versions[i], *live.history().versions[i]));
}

void TestSession::replayRefusesWhatDoesNotFit() {
    Session live(m_registry, emptyProject());
    QVERIFY(live.run(str("test.add"), args({{"into", str("l1")}}), Author::Mcp));
    const Commit commit = *live.lastCommit();

    Session recovered(m_registry, emptyProject());
    QVERIFY(recovered.replay(commit));
    // Twice: the revision is wrong.
    QCOMPARE(code(recovered.replay(commit)), str("journal_mismatch"));
    // With the revision right but the content not fitting.
    Commit again = commit;
    again.revision = 2;
    QCOMPARE(code(recovered.replay(again)), str("journal_mismatch"));
    QCOMPARE(recovered.revision(), 1);

    Session fresh(m_registry, emptyProject());
    QCOMPARE(code(fresh.replay(Commit{Commit::Kind::Undo, {}, {}, 1, {}})),
             str("journal_mismatch"));
    QCOMPARE(fresh.revision(), 0);
}

// From B's review of M1-07: a journal entry that sets the counters back would let a
// later command give an id that an undone or present object has.
void TestSession::replayKeepsCounters() {
    Session live(m_registry, emptyProject());
    QVERIFY(live.run(str("test.add"), args({{"into", str("l1")}}), Author::Mcp));
    const Commit step = *live.lastCommit();
    QVERIFY(live.run(str("test.undo"), {}, Author::Mcp));
    const Commit undo = *live.lastCommit();
    QCOMPARE(undo.next, step.next);

    Session recovered(m_registry, emptyProject());
    QVERIFY(recovered.replay(step));
    const ProjectPtr before = recovered.version();
    for (const auto change : {+[](NextIds& n) { n.object = 1; }, +[](NextIds& n) { n.layer += 1; },
                              +[](NextIds& n) { n.sheet = 1 + n.sheet; }}) {
        Commit wrong = undo;
        change(wrong.next);
        QCOMPARE(code(recovered.replay(wrong)), str("journal_mismatch"));
        QCOMPARE(recovered.version(), before);
        QCOMPARE(recovered.revision(), 1);
    }
    QVERIFY(recovered.replay(undo));
    // A redo with stale counters, the same way.
    Commit redo{Commit::Kind::Redo, {}, {}, 3, emptyProject().next};
    QCOMPARE(code(recovered.replay(redo)), str("journal_mismatch"));
    QCOMPARE(recovered.history().cursor, std::size_t(0));
    redo.next = step.next;
    QVERIFY(recovered.replay(redo));
    QVERIFY(findObject(recovered.project(), str("v1")));
    QCOMPARE(recovered.project().next, step.next);

    // A step whose counters do not lie beyond what it creates, or go back.
    Session fresh(m_registry, emptyProject());
    Commit atCounter = step;
    atCounter.next.object = atCounter.delta.next.object = 1;
    QCOMPARE(code(fresh.replay(atCounter)), str("journal_mismatch"));
    Commit mismatched = step;
    mismatched.next.object = 7;
    QCOMPARE(code(fresh.replay(mismatched)), str("journal_mismatch"));
    QCOMPARE(fresh.revision(), 0);
    QVERIFY(fresh.replay(step));
    QVERIFY(live.run(str("test.redo"), {}, Author::Mcp));
    QVERIFY(live.run(str("test.add"), args({{"into", str("l1")}}), Author::Mcp));
    Commit back = *live.lastCommit();
    back.revision = 2;
    back.next.layer = back.delta.next.layer = 0;
    QCOMPARE(code(fresh.replay(back)), str("journal_mismatch"));
    QCOMPARE(fresh.revision(), 1);

    // From B's re-review: after an undo, a step that creates v1 again although
    // both counters are past it. Only a redo may bring v1 back.
    Session undone(m_registry, emptyProject());
    QVERIFY(undone.replay(step));
    QVERIFY(undone.replay(undo));
    Commit again = step;
    again.revision = 3;
    const ProjectPtr cursor = undone.version();
    QCOMPARE(code(undone.replay(again)), str("journal_mismatch"));
    QCOMPARE(undone.version(), cursor);
    QCOMPARE(undone.revision(), 2);
    QVERIFY(undone.canRedo());
    // Counters past the largest number the format allows.
    Session high(m_registry, emptyProject());
    for (const auto change : {+[](NextIds& n) { n.object = kLastIdNumber + 1; },
                              +[](NextIds& n) { n.layer = kLastIdNumber + 1; },
                              +[](NextIds& n) { n.sheet = kLastIdNumber + 1; }}) {
        Commit beyond = step;
        change(beyond.next);
        change(beyond.delta.next);
        QCOMPARE(code(high.replay(beyond)), str("journal_mismatch"));
        QCOMPARE(high.revision(), 0);
    }
}

void TestSession::checkpoint() {
    Session live(m_registry, emptyProject());
    QVERIFY(live.run(str("test.add"), args({{"into", str("l1")}}), Author::Mcp));
    QVERIFY(live.run(str("test.add"), args({{"into", str("l1")}}), Author::Mcp));
    QVERIFY(live.run(str("test.undo"), {}, Author::Mcp));
    QVERIFY(historyProblems(live.history()).isEmpty());
    Session restored(m_registry, live.history());
    QVERIFY(restored.run(str("test.redo"), {}, Author::Gui));
    QVERIFY(findObject(restored.project(), str("v2")));
    QCOMPARE(restored.revision(), 4);

    History broken = live.history();
    broken.steps.pop_back();
    QVERIFY(!historyProblems(broken).isEmpty());
    broken = live.history();
    broken.cursor = 9;
    QVERIFY(!historyProblems(broken).isEmpty());
    QVERIFY(!historyProblems(History{}).isEmpty());
    // The version seen must have the newest counters, or redoing would bring back
    // an id that a new command could give again.
    broken = live.history();
    QCOMPARE(broken.cursor, std::size_t(1));
    broken.versions[1] = std::make_shared<const Project>([&] {
        Project p = *broken.versions[1];
        p.next.object = 2;
        return p;
    }());
    QVERIFY(problems(*broken.versions[1]).isEmpty());
    QVERIFY(!historyProblems(broken).isEmpty());
}

// HANDOFF section 12, property 4: undoing everything gives the original document, and
// a failed command leaves the revision unchanged. Also: redoing everything gives the
// last, and replaying the journal gives the same session.
void TestSession::randomSequences() {
    std::mt19937 random(122026);
    for (int round = 0; round < 40; ++round) {
        Session session(m_registry, emptyProject(), round);
        Session replica(m_registry, emptyProject(), round);
        std::vector<ProjectPtr> seen{session.version()};
        for (int i = 0; i < 30; ++i) {
            const std::int64_t revision = session.revision();
            const ProjectPtr before = session.version();
            const auto layers = test::layerIds(session.project());
            const auto objects = test::objectIds(session.project());
            QJsonObject call;
            QString name;
            switch (random() % 6) {
            case 0:
            case 1:
                name = str("test.add");
                call = args({{"into", layers[random() % layers.size()]}});
                break;
            case 2:
                name = str("test.remove");
                call = args({{"id", objects.empty() ? str("v999") : objects[random() % objects.size()]}});
                break;
            case 3:
                name = str("test.rename");
                call = args({{"id", layers[random() % layers.size()]},
                             {"name", QString::number(random() % 3)}});
                break;
            case 4:
                name = str("test.add-then-fail");
                break;
            default: {
                QJsonArray steps;
                for (int k = 0; k < 3; ++k)
                    steps.append(step("test.add", args({{"into", str("l1")}})));
                if (random() % 3 == 0)
                    steps.append(step("test.remove", args({{"id", str("v999")}})));
                name = str("test.batch");
                call = args({{"steps", steps}});
            }
            }
            const auto reply = session.run(name, call, Author::Cli);
            if (!reply) {
                QCOMPARE(session.revision(), revision);
                QCOMPARE(session.version(), before);
                continue;
            }
            if (session.lastCommit()) {
                QVERIFY(replica.replay(*session.lastCommit()));
                seen.push_back(session.version());
            }
        }
        QVERIFY(seen.size() > 5);
        QVERIFY(sameContent(replica.project(), session.project()));

        const ProjectPtr last = session.version();
        while (session.canUndo())
            QVERIFY(session.run(str("test.undo"), {}, Author::Cli));
        QVERIFY(sameApartFromCounters(emptyProject(), session.project()));
        while (session.canRedo())
            QVERIFY(session.run(str("test.redo"), {}, Author::Cli));
        QVERIFY(sameContent(*last, session.project()));
        // Each step once, then undone and redone.
        QCOMPARE(session.revision(), round + 3 * std::int64_t(seen.size() - 1));
        QVERIFY(historyProblems(session.history()).isEmpty());
    }
}

HOBEL_TEST_MAIN(TestSession)
#include "tst_session.moc"
