// SPDX-License-Identifier: EUPL-1.2
// The real host with all commands of the program and a few more that take long, answer too
// much or fail. For tst_host it makes its projects itself, and with HOBEL_TEST_FILES, for
// tst_host_files, it opens and saves files as the program does.
#include "doc/commands.h"
#include "hobel/file_writer.h"
#include "hobel/hbl_store.h"
#include "hobel/run_host.h"
#include "unit/doc_samples.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QThread>

#include <new>

using namespace hobel;
using namespace hobel::doc;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

Command declare(const char* name, Command::Effect effect, std::vector<Field> arguments,
                std::vector<Field> results, CommandHandler run) {
    Command c;
    c.name = str(name);
    c.summary = str("For the tests.");
    c.effect = effect;
    c.arguments = std::move(arguments);
    c.results = std::move(results);
    c.run = std::move(run);
    return c;
}

constexpr auto kModifies = Command::Effect::Modifies;
constexpr auto kReads = Command::Effect::Reads;

std::optional<Error> addSquare(CommandContext& ctx) {
    const auto id = ctx.newId(IdKind::Object);
    if (!id)
        return id.error();
    insertObject(ctx.project(), str("l1"), 9999, test::square(id.value(), 0, 0));
    return std::nullopt;
}

QJsonObject big(const Arguments& a) {
    return {{str("text"), QString(a.integer("size"), u'x')}};
}

// Files whose names begin with "given-up" come out as if somebody had stopped it meanwhile, those
// that begin with "slow" take a while.
Result<std::vector<ImportNote>> writeAsNamed(const CommandContext& context, const Sheet& sheet,
                                             const ExportRequest& request) {
    const QString name = QFileInfo(request.file).fileName();
    if (name.startsWith(u"given-up"))
        return CommandContext::cancelled();
    if (name.startsWith(u"slow"))
        QThread::msleep(1600);
    return host::writeDrawing(context, sheet, request);
}

Registry commands(bool hasFiles) {
    Registry r;
    const auto check = [](const Result<bool>& added) {
        if (!added)
            qFatal("%ls", qUtf16Printable(added.error().message));
    };
    check(addStructureCommands(r));
    check(addDrawCommands(r));
    check(addQueryCommands(r));
    check(addSelectionCommands(r));
    check(addTransformCommands(r));
    check(addArrangeCommands(r));

    if (hasFiles)
        check(addFileCommands(r));
    if (hasFiles)
        check(addExportCommand(r, writeAsNamed));
    for (const char* name : hasFiles
                                ? std::vector<const char*>{}
                                : std::vector{"project.open", "project.new", "project.recover"}) {
        Command c = declare(name, kReads,
                            {Field::integer("rows", "Rows of 100 squares.").from(0).orElse(0),
                             Field::integer("ms", "How long it takes.").from(0).orElse(0),
                             Field::boolean("fail", "Whether it fails.").orElse(false)},
                            {}, [](CommandContext&, const Arguments&) -> Result<QJsonObject> {
                                return QJsonObject{};
                            });
        c.scope = Command::Scope::Program;
        c.allowedInBatch = false;
        check(r.add(std::move(c)));
    }
    // Asks whether to go on, and draws a square at the end.
    check(r.add(declare("test.slow", kModifies,
                        {Field::integer("ms", "How long it takes.").from(0).require(),
                         Field::boolean("endless", "Does not say how much is left.").orElse(false)},
                        {}, [](CommandContext& ctx, const Arguments& a) -> Result<QJsonObject> {
                            QElapsedTimer timer;
                            timer.start();
                            const auto most = double(a.integer("ms"));
                            while (double(timer.elapsed()) < most) {
                                std::optional<double> done;
                                if (!a.boolean("endless"))
                                    done = double(timer.elapsed()) / most;
                                if (!ctx.goesOn(done, str("Drilling")))
                                    return CommandContext::cancelled();
                                QThread::msleep(5);
                            }
                            if (const auto error = addSquare(ctx))
                                return *error;
                            return QJsonObject{};
                        })));
    // Never asks.
    check(r.add(declare("test.deaf", kModifies,
                        {Field::integer("ms", "How long it takes.").from(0).require()}, {},
                        [](CommandContext& ctx, const Arguments& a) -> Result<QJsonObject> {
                            QThread::msleep(static_cast<unsigned long>(a.integer("ms")));
                            if (const auto error = addSquare(ctx))
                                return *error;
                            return QJsonObject{};
                        })));
    const std::vector<Field> size{Field::integer("size", "Letters.").from(0).require()};
    const std::vector<Field> letters{Field::text("text", "The letters.").require()};
    check(r.add(declare(
        "test.big", kReads, size, letters,
        [](CommandContext&, const Arguments& a) -> Result<QJsonObject> { return big(a); })));
    check(r.add(declare("test.big-edit", kModifies, size, letters,
                        [](CommandContext& ctx, const Arguments& a) -> Result<QJsonObject> {
                            if (const auto error = addSquare(ctx))
                                return *error;
                            return big(a);
                        })));
    check(r.add(declare("test.many-ids", kModifies,
                        {Field::integer("count", "How many ids.").from(0).require(),
                         Field::text("list", "Their name.").orElse(str("ids"))},
                        {Field::of(ValueType::Id, "ids", "Of nothing.").many(),
                         Field::of(ValueType::Id, "vanished", "Of nothing.").many(),
                         Field::of(ValueType::Id, "gone", "Of nothing.").many()},
                        [](CommandContext& ctx, const Arguments& a) -> Result<QJsonObject> {
                            if (const auto error = addSquare(ctx))
                                return *error;
                            QJsonArray ids;
                            for (qint64 i = 0; i < a.integer("count"); ++i)
                                ids.append(QStringLiteral("v%1").arg(i, 7, 10, QLatin1Char('0')));
                            return QJsonObject{{a.text("list"), ids}, {str("last"), true}};
                        })));
    check(r.add(declare("test.throws", kModifies, {}, {},
                        [](CommandContext& ctx, const Arguments&) -> Result<QJsonObject> {
                            (void)addSquare(ctx);
                            throw std::bad_alloc();
                        })));
    return r;
}

// Rows of 100 squares, 2 mm apart, at revision 0.
Result<host::Loaded> load(const Registry& registry, const Arguments& a, RunWatch& watch) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < a.integer("ms")) {
        if (watch.isCancelled())
            return CommandContext::cancelled();
        watch.progress(std::nullopt, str("Reading"));
        QThread::msleep(5);
    }
    if (a.boolean("fail"))
        return Error{str("damaged"), str("The file is damaged."), {}, {}};
    Project project = test::emptyProject();
    std::vector<ObjectPtr> objects;
    for (int i = 0; i < 100 * a.integer("rows"); ++i)
        objects.push_back(
            test::square(test::nextId(project, IdKind::Object), 2 * (i % 100), 2 * (i / 100)));
    auto layer = std::make_shared<Layer>(*findLayer(project, str("l1"))->layer);
    layer->objects = std::move(objects);
    replaceLayer(project, std::move(layer));

    host::Loaded loaded;
    loaded.session = std::make_unique<Session>(registry, std::move(project));
    loaded.savedRevision = 0;
    // Stands in for the sizes that the file format allows.
    loaded.check = [](const Project& after) -> std::optional<Error> {
        const auto place = findLayer(after, str("l1"));
        if (place && place->layer->name == u"too much")
            return Error{str("limit"), str("This could not be saved."), {}, {}};
        return std::nullopt;
    };
    return loaded;
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (app.arguments().value(1) != u"host")
        return 1;
    const bool hasFiles = qEnvironmentVariableIsSet("HOBEL_TEST_FILES");
    const Registry registry = commands(hasFiles);
    host::HostTimes times;
    // Tests that wait for a limit do not have ten seconds for each.
    if (const int ms = qEnvironmentVariableIntValue("HOBEL_TEST_LIMIT"); ms > 0) {
        times.starter = std::chrono::milliseconds(ms);
        times.connection.hello = times.starter;
        times.connection.partial = times.starter;
    }
    // For how long the host waits for a client it has sent away to hang up.
    if (const int ms = qEnvironmentVariableIntValue("HOBEL_TEST_GOODBYE"); ms > 0)
        times.connection.goodbye = std::chrono::milliseconds(ms);
    // Between two looks whether others still find it.
    if (const int ms = qEnvironmentVariableIntValue("HOBEL_TEST_REGISTRATION"); ms > 0)
        times.registration = std::chrono::milliseconds(ms);
    if (hasFiles)
        return host::runHost(app.arguments().mid(2), registry,
                             host::hblLoader(registry, {str("HobelCAM"), str("0.1.0")}), times);
    return host::runHost(
        app.arguments().mid(2), registry,
        [&](const host::Source&, const Arguments& a, RunWatch& watch) {
            return load(registry, a, watch);
        },
        times);
}
