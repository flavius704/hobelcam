// SPDX-License-Identifier: EUPL-1.2
// docs/command-line.md: what is typed, what is printed, the exit codes, and real files.
#include "doc/commands.h"
#include "hobel/command_line.h"
#include "hobel/journal.h"
#include "hobel/typed_call.h"
#include "io/staged_file.h"
#include "support/peer.h"
#include "support/sandbox.h"
#include "support/small_pdf.h"
#include "support/test_parts.h"
#include "support/work_timer.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>

#include <csignal>
#include <functional>
#include <map>
#include <memory>
#include <thread>

using namespace hobel;
using namespace hobel::cli;
using namespace hobel::test;

namespace {

constexpr auto kAll = QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner;
constexpr int kLong = 60000;

const doc::Registry& commands() {
    static const doc::Registry registry = [] {
        doc::Registry all;
        // Texts are drawn by the program itself, never in here.
        const auto noFonts = [](const doc::TextShape&, const std::function<bool()>&)
            -> doc::Result<std::vector<geom::Contour>> { qFatal("Nothing here may draw text"); };
        const auto noCurves = [](const doc::CurveTextShape&, const std::function<bool()>&)
            -> doc::Result<std::vector<geom::Contour>> { qFatal("Nothing here may draw text"); };
        const auto noFiles = [](const doc::CommandContext&,
                                const doc::ImportRequest&) -> doc::Result<doc::ImportedDrawing> {
            qFatal("Nothing here may read a drawing");
        };
        const auto noWriting =
            [](const doc::CommandContext&, const doc::Sheet&,
               const doc::ExportRequest&) -> doc::Result<std::vector<doc::ImportNote>> {
            qFatal("Nothing here may write a drawing");
        };
        const auto noPictures = [](const doc::CommandContext&, const doc::Sheet&,
                                   const doc::PictureRequest&) -> doc::Result<doc::SheetPicture> {
            qFatal("Nothing here may draw a picture");
        };
        const auto noSaving = [](const doc::CommandContext&, const QByteArray&,
                                 const doc::FileRequest&) -> doc::Result<bool> {
            qFatal("Nothing here may write a file");
        };
        const auto noCopying = [](const doc::Sheet&) -> doc::Result<QByteArray> {
            qFatal("Nothing here may copy");
        };
        const auto noPasting = [](const doc::CommandContext&,
                                  const doc::ClipRequest&) -> doc::Result<doc::Pasted> {
            qFatal("Nothing here may paste");
        };
        if (!doc::addProgramCommands(all, {noFonts, noCurves, noFiles, noWriting, noPictures,
                                           noSaving, noCopying, noPasting}))
            qFatal("The commands do not fit together");
        return all;
    }();
    return registry;
}

QStringList words(std::initializer_list<const char*> typed) {
    QStringList all;
    for (const char* word : typed)
        all << QString::fromUtf8(word);
    return all;
}

Input lines(const QByteArray& input) {
    return [input] { return doc::Result<QByteArray>(input); };
}
doc::Result<QByteArray> noInput() {
    qFatal("Nothing here may read the input");
}

// A value that fits the declaration, as it is typed and as JSON.
struct Example {
    QString typed;
    QJsonValue json;
};
Example exampleOf(const doc::Field& field) {
    using doc::ValueType;
    switch (field.type) {
    case ValueType::Boolean:
        return {str("true"), true};
    case ValueType::Integer:
        return {str("3"), 3};
    case ValueType::Number:
        return {str("0.5"), 0.5};
    case ValueType::Text:
        return {str("two words"), str("two words")};
    case ValueType::Choice:
        return {field.choices.last(), field.choices.last()};
    case ValueType::Point:
        return {str("-10.5,20"), QJsonArray{-10.5, 20}};
    case ValueType::Size:
        return {str("30.5x20"), QJsonArray{30.5, 20}};
    case ValueType::Colour:
        return {str("#102030"), str("#102030")};
    case ValueType::Id:
        return {str("v12"), str("v12")};
    case ValueType::Selector:
        return {str("v12"), str("v12")};
    case ValueType::InputFile:
    case ValueType::OutputFile:
        return {str("sub/out.hbl"), QDir::current().absoluteFilePath(str("sub/out.hbl"))};
    case ValueType::Call:
        return {str(R"({"name":"layer.rename","args":{"id":"l1","name":"Oak"}})"),
                obj({{"name", "layer.rename"}, {"args", obj({{"id", "l1"}, {"name", "Oak"}})}})};
    case ValueType::Object:
        break;
    }
    qFatal("An argument cannot be free JSON");
}

struct Ran {
    int exit = -1;
    QByteArray out;
    QByteArray err;

    QJsonObject json() const { return QJsonDocument::fromJson(out).object(); }
    // The members of {"error": ...}, the last line of stderr.
    QJsonObject error() const {
        return QJsonDocument::fromJson(err.trimmed().split('\n').last())
            .object()
            .value(str("error"))
            .toObject();
    }
};

} // namespace

class CommandLineTest : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;

    QString file(const char* name) const { return m_dir->path() + u'/' + str(name); }

    QStringList files() const {
        return QDir(m_dir->path()).entryList(QDir::Files | QDir::Hidden, QDir::Name);
    }

    // `hobel` as a shell starts it, in the directory with the files.
    Ran hobel(const QStringList& typed, const QByteArray& input = {},
              const QString& program = str(HOBEL_PROGRAM)) const {
        QProcess process;
        process.setWorkingDirectory(m_dir->path());
        process.start(program, typed);
        process.write(input);
        process.closeWriteChannel();
        if (!process.waitForFinished(kLong) || process.exitStatus() != QProcess::NormalExit)
            return {};
        return {process.exitCode(), process.readAllStandardOutput(),
                process.readAllStandardError()};
    }
    // The same with --json. Its result, or an empty object with the reason in the log.
    QJsonObject ask(QStringList typed, const QByteArray& input = {}) const {
        const Ran ran = hobel(typed << str("--json"), input);
        if (ran.exit != 0)
            qWarning("Exit code %d: %s", ran.exit, ran.err.constData());
        return ran.exit == 0 ? ran.json() : QJsonObject();
    }
    void makeProject(const char* name) const {
        QCOMPARE(hobel(words({"project", "new", name, "--size", "200x100"})).exit, 0);
    }

    std::unique_ptr<Peer> opened(const char* name, const char* program = HOBEL_PROGRAM) const {
        HostFinder finder(Registry::open().value(),
                          ProjectPath::of(file(name), ProjectPath::For::Existing).value(),
                          Role::Gui, Mode::Open, str(program), test::patientTimes());
        std::unique_ptr<Peer> peer;
        connect(&finder, &HostFinder::found, &finder,
                [&] { peer = std::make_unique<Peer>(finder.take()); });
        finder.start();
        if (!QTest::qWaitFor([&] { return peer != nullptr; }, kLong) ||
            doneAt(peer->command("project.open")) != 0)
            return nullptr;
        return peer;
    }

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        QVERIFY(QDir(m_dir->path()).mkdir(str("run")));
        QVERIFY(QFile::setPermissions(file("run"), kAll));
        qputenv("XDG_RUNTIME_DIR", file("run").toUtf8());
        qputenv("HOBEL_TEST_FILES", "1");
    }

    // ---- What is typed

    // Each with all its arguments, in both forms, and with --help.
    void everyCommand_data() {
        QTest::addColumn<QString>("name");
        for (const doc::Command* command : commands().all())
            QTest::newRow(qPrintable(command->name)) << command->name;
    }
    void everyCommand() {
        QFETCH(QString, name);
        const doc::Command& command = *commands().find(name);
        const QStringList start = name.split(u'.');
        QJsonObject given;
        QStringList apart = start;
        QStringList joined = start;
        for (const doc::Field& field : command.allArguments()) {
            const Example example = exampleOf(field);
            const QString option = optionFor(field.name);
            QVERIFY2(!option.contains(u'_'), qPrintable(option));
            const auto times = std::max<qsizetype>(field.list ? 2 : 1, field.leastItems);
            QJsonArray items;
            for (qsizetype i = 0; i < times; ++i) {
                items.append(example.json);
                apart << option << example.typed;
                joined << option + u'=' + example.typed;
            }
            given.insert(field.name, field.list ? QJsonValue(items) : example.json);
        }
        // Not every argument goes with every other, but the command line has to say the same
        // as the registry.
        const auto expected = commands().check(command, given);
        for (QStringList typed : {apart << str("job.hbl"), joined << str("job.hbl")}) {
            const auto read = readTyped(commands(), typed, noInput);
            if (!expected) {
                const auto* error = std::get_if<TypedError>(&read);
                QVERIFY(error);
                QCOMPARE(error->error.message, expected.error().message);
                continue;
            }
            const auto* call = std::get_if<TypedCall>(&read);
            QVERIFY(call);
            QCOMPARE(call->command, &command);
            QCOMPARE(call->project, str("job.hbl"));
            QJsonObject all = call->args;
            for (auto it = call->controls.begin(); it != call->controls.end(); ++it) {
                QVERIFY(!all.contains(it.key()));
                all.insert(it.key(), it.value());
            }
            QCOMPARE(all, given);
            QCOMPARE(call->controls.size(), command.effect == doc::Command::Effect::Modifies
                                                ? qsizetype(doc::controlFields().size())
                                                : 0);
        }
        const auto help = readTyped(commands(), start + words({"--help"}), noInput);
        const auto* shown = std::get_if<Information>(&help);
        QVERIFY(shown);
        QVERIFY(shown->text.contains(str("hobel ") + start.join(u' ') + str(" <project.hbl>")));
        for (const doc::Field& field : command.allArguments())
            QVERIFY(shown->text.contains(optionFor(field.name)));
    }

    void information() {
        const auto textOf = [](const QStringList& typed) {
            const auto read = readTyped(commands(), typed, noInput);
            const auto* shown = std::get_if<Information>(&read);
            return shown ? shown->text : QString();
        };
        for (const char* help : {"--help", "-h", "help"}) {
            const QString all = textOf({str(help)});
            for (const doc::Command* command : commands().all())
                QVERIFY(all.contains(QString(command->name).replace(u'.', u' ')));
        }
        const QString layers = textOf(words({"layer", "--help"}));
        QVERIFY(layers.contains(str("layer rename")) && !layers.contains(str("sheet add")));
        QVERIFY(textOf({str("--version")}).startsWith(str("HobelCAM ")));
        QVERIFY(textOf(words({"batch", "--help"})).contains(str("--dry-run")));
        QCOMPARE(textOf({str("reference")}), doc::referencePage(commands()));
    }

    void referencePageIsCurrent() {
        QFile page(str(HOBEL_DOCS "/commands.md"));
        QVERIFY(page.open(QIODevice::ReadOnly));
        QVERIFY2(QString::fromUtf8(page.readAll()) == doc::referencePage(commands()),
                 "Make it again with: hobel reference > docs/commands.md");
    }

    void typedWords_data() {
        QTest::addColumn<QStringList>("typed");
        QTest::addColumn<QJsonObject>("args");
        QTest::addColumn<QJsonObject>("controls");
        const auto row = [](const char* name, std::initializer_list<const char*> typed,
                            const QJsonObject& args, const QJsonObject& controls = {}) {
            QTest::newRow(name) << words(typed) << args << controls;
        };
        row("alone is true", {"layer", "show", "a.hbl", "--id", "l1", "--visible"},
            obj({{"id", "l1"}, {"visible", true}}));
        row("then the project", {"layer", "show", "--id", "l1", "--visible", "a.hbl"},
            obj({{"id", "l1"}, {"visible", true}}));
        row("false", {"layer", "show", "a.hbl", "--id", "l1", "--visible", "false"},
            obj({{"id", "l1"}, {"visible", false}}));
        row("=false", {"layer", "show", "a.hbl", "--id", "l1", "--visible=false"},
            obj({{"id", "l1"}, {"visible", false}}));
        row("dry run", {"layer", "rename", "--dry-run", "a.hbl", "--id", "l1", "--name", "Oak"},
            obj({{"id", "l1"}, {"name", "Oak"}}), obj({{"dry_run", true}}));
        row("text with =", {"layer", "rename", "a.hbl", "--id=l1", "--name=a=b"},
            obj({{"id", "l1"}, {"name", "a=b"}}));
        row("text like an option", {"layer", "rename", "a.hbl", "--id", "l1", "--name", "--id"},
            obj({{"id", "l1"}, {"name", "--id"}}));
        row("a dash ends nothing", {"layer", "rename", "--id", "l1", "--name", "x", "--", "a.hbl"},
            obj({{"id", "l1"}, {"name", "x"}}));
        const QString drawing = QDir::current().absoluteFilePath(str("-b.dxf"));
        row("import", {"import", "a.hbl", "--sheet", "s1", "--", "-b.dxf"},
            obj({{"sheet", "s1"}, {"file", drawing}}));
        row("import with the option", {"import", "--file=-b.dxf", "a.hbl", "--sheet", "s1"},
            obj({{"sheet", "s1"}, {"file", drawing}}));
        row("the whole name", {"project", "import", "a.hbl", "--sheet=s1", "--file=-b.dxf"},
            obj({{"sheet", "s1"}, {"file", drawing}}));
        row("export", {"export", "a.hbl", "--sheet", "s1", "--", "-b.dxf"},
            obj({{"sheet", "s1"}, {"file", drawing}}));
        row("export to replace", {"export", "a.hbl", "--overwrite", "--sheet=s1", "--file=-b.dxf"},
            obj({{"sheet", "s1"}, {"file", drawing}, {"overwrite", true}}));
        row("check", {"check", "a.hbl"}, QJsonObject());
        row("check for some", {"check", "a.hbl", "--only", "open", "--only=gap", "--gap", "0.5"},
            obj({{"only", QJsonArray{str("open"), str("gap")}}, {"gap", 0.5}}));
        row("negative", {"transform", "move", "a.hbl", "--objects", "v1", "--by", "-1,-2.5"},
            obj({{"objects", "v1"}, {"by", QJsonArray{-1, -2.5}}}));
    }
    void typedWords() {
        QFETCH(QStringList, typed);
        const auto read = readTyped(commands(), typed, noInput);
        const auto* call = std::get_if<TypedCall>(&read);
        QVERIFY(call);
        QCOMPARE(call->project, str("a.hbl"));
        QTEST(call->args, "args");
        QTEST(call->controls, "controls");
    }

    void typedWrong_data() {
        QTest::addColumn<QStringList>("typed");
        QTest::addColumn<QString>("code");
        const auto row = [](const char* name, std::initializer_list<const char*> typed,
                            const char* code) { QTest::newRow(name) << words(typed) << str(code); };
        row("nothing", {}, "missing_argument");
        row("only an option", {"--json"}, "missing_argument");
        row("no group", {"paint", "a.hbl"}, "unknown_command");
        row("no action", {"layer"}, "missing_argument");
        row("no such action", {"layer", "renam", "a.hbl"}, "unknown_command");
        row("the name of the protocol", {"layer.rename", "a.hbl"}, "unknown_command");
        row("no project", {"project", "info"}, "missing_argument");
        row("empty project", {"project", "info", ""}, "missing_argument");
        row("two projects", {"project", "info", "a.hbl", "b.hbl"}, "unexpected_argument");
        row("no such option", {"project", "info", "a.hbl", "--fast"}, "unknown_argument");
        row("the name in the protocol",
            {"layer", "rename", "a.hbl", "--id", "l1", "--name", "x", "--dry_run"},
            "unknown_argument");
        row("no value", {"layer", "rename", "a.hbl", "--id"}, "missing_argument");
        row("left out", {"layer", "rename", "a.hbl", "--id", "l1"}, "missing_argument");
        row("twice", {"layer", "rename", "a.hbl", "--id", "l1", "--id", "l2", "--name", "x"},
            "invalid_format");
        row("not yes or no", {"layer", "show", "a.hbl", "--id", "l1", "--visible=1"},
            "invalid_format");
        row("decimal comma", {"transform", "rotate", "a.hbl", "--objects", "v1", "--angle", "1,5"},
            "invalid_format");
        row("too large", {"project", "new", "a.hbl", "--size", "1e9x10"}, "out_of_range");
        row("a dry read", {"project", "info", "a.hbl", "--dry-run"}, "unknown_argument");
        row("import nothing", {"import", "a.hbl", "--sheet", "s1"}, "missing_argument");
        row("import two", {"import", "a.hbl", "b.dxf", "c.dxf", "--sheet", "s1"},
            "unexpected_argument");
        row("import twice", {"import", "a.hbl", "b.dxf", "--file", "b.dxf", "--sheet", "s1"},
            "invalid_format");
        row("import after the whole name", {"project", "import", "a.hbl", "b.dxf", "--sheet", "s1"},
            "unexpected_argument");
        row("export nothing", {"export", "a.hbl", "--sheet", "s1"}, "missing_argument");
        row("export without a sheet", {"export", "a.hbl", "b.dxf"}, "missing_argument");
        row("export two", {"export", "a.hbl", "b.dxf", "c.dxf", "--sheet", "s1"},
            "unexpected_argument");
        row("export in another format",
            {"export", "a.hbl", "b.pdf", "--sheet", "s1", "--format", "pdf"}, "invalid_choice");
        row("steps twice", {"batch", "a.hbl", "--steps", "{}"}, "unexpected_argument");
    }
    void typedWrong() {
        QFETCH(QStringList, typed);
        const auto read = readTyped(commands(), typed, noInput);
        const auto* error = std::get_if<TypedError>(&read);
        QVERIFY(error);
        QTEST(error->error.code, "code");
        QVERIFY(!error->error.message.isEmpty() && !error->error.hint.isEmpty());
    }

    void batchLines() {
        const auto read = [](const QByteArray& input) {
            return readTyped(commands(), words({"batch", "a.hbl", "--dry-run"}), lines(input));
        };
        const QByteArray one = R"({"name":"layer.rename","args":{"id":"l1","name":"Oak"}})";
        // Empty lines, the line ends of Windows, and no end of the last line.
        const auto good = read("\n" + one + "\r\n\n  \n" + one);
        const auto* call = std::get_if<TypedCall>(&good);
        QVERIFY(call);
        QCOMPARE(call->command->name, str("project.batch"));
        QCOMPARE(call->args.value(str("steps")).toArray().size(), 2);
        QCOMPARE(call->lines, (std::vector{2, 5}));
        QCOMPARE(call->controls, obj({{"dry_run", true}}));

        const auto wrongAt = [&](const QByteArray& input) {
            const auto bad = read(input);
            const auto* error = std::get_if<TypedError>(&bad);
            return error ? error->line.value_or(0) : -1;
        };
        QCOMPARE(wrongAt(one + "\n\n{"), 3);
        QCOMPARE(wrongAt(one + "\n[]"), 2);
        QCOMPARE(wrongAt(one + "\n" + one + one), 2);
        QCOMPARE(wrongAt(R"({"name":"a","name":"b"})"), 1);
        QCOMPARE(wrongAt("\n" + one + "\n{\"name\":\"layer.renam\",\"args\":{}}"), 3);
        QCOMPARE(wrongAt("\n" + one + "\n{\"name\":\"project.save\",\"args\":{}}"), 3);
        QCOMPARE(wrongAt(R"({"name":"transform.rotate","args":{"objects":"v1","angle":1e999}})"),
                 1);
        // No single line is at fault if there is none.
        QCOMPARE(wrongAt("\n\n"), 0);
    }

    // ---- What is printed

    void readableText() {
        const std::vector<doc::Field> fields{
            doc::Field::text("name", "N."), doc::Field::number("size", "S."),
            doc::Field::of(doc::ValueType::Id, "ids", "I.").many(),
            doc::Field::of(doc::ValueType::Id, "created", "C.").many(),
            doc::Field::of(doc::ValueType::Object, "layers", "L.").many()};
        QCOMPARE(readable(fields, obj({{"name", "Two words"},
                                       {"size", 0.1},
                                       {"ids", QJsonArray{str("v1"), str("v2")}},
                                       {"created", QJsonArray()},
                                       {"layers", QJsonArray{obj({{"colour", "#102030"},
                                                                  {"id", "l1"},
                                                                  {"name", "Two \"words\""}})}}})),
                 str("name: Two words\nsize: 0.1\nids: v1 v2\nlayers:\n"
                     "  id=l1 name=\"Two \\\"words\\\"\" colour=#102030\n"));
        QCOMPARE(readable(fields, obj({{"ids", QJsonArray()}})), str("ids: none\n"));
        // A list that came cut short must not look like all of it.
        const QString cut =
            readable(fields, obj({{"ids", QJsonArray{str("v1")}}, {"ids_total", 800000}}));
        QVERIFY2(cut.contains(str("800000")), qPrintable(cut));
        QCOMPARE(readable(fields, obj({{"size", 1e6}})), str("size: 1000000\n"));
        QCOMPARE(readable(fields, obj({{"size", -0.0}})), str("size: 0\n"));
        QCOMPARE(readable(fields, obj({{"size", 1e300}})), str("size: 1e+300\n"));
        // Orders to the terminal, a second line, and text that turns around.
        const QString bad = QString::fromUtf8("a\x1b[2Jb\nc\xc2\x9b\xe2\x80\xae");
        for (const QJsonObject& result : {obj({{"name", bad}}), obj({{"ids", QJsonArray{bad}}}),
                                          obj({{"layers", QJsonArray{obj({{"name", bad}})}}})}) {
            const QString shown = readable(fields, result);
            QVERIFY2(shown.contains(str("a\\u001b[2Jb\\u000ac\\u009b\\u202e")), qPrintable(shown));
            QVERIFY(!shown.contains(QChar(0x1b)));
        }
    }

    // A list of ids that can come cut short has a total to say so. What is a page has one anyway.
    void listsHaveTotals() {
        QStringList with;
        for (const doc::Command* command : commands().all()) {
            QStringList names;
            for (const doc::Field& field : command->allResults())
                names << field.name;
            QVERIFY2(QStringList(names).removeDuplicates() == 0, qPrintable(command->name));
            const bool changes = command->effect == doc::Command::Effect::Modifies;
            for (const char* list : {"ids", "vanished", "gone"}) {
                const bool hasTotal = names.contains(doc::totalOf(str(list)));
                QVERIFY2(hasTotal == (changes && names.contains(str(list)) &&
                                      !names.contains(str("total"))),
                         qPrintable(command->name));
                if (hasTotal)
                    with << command->name;
            }
        }
        for (const char* name : {"arrange.ungroup", "arrange.copy", "path.break-apart"})
            QVERIFY2(with.contains(str(name)), name);
        QVERIFY(!with.contains(str("query.find")));
        const std::vector<doc::Field> copied =
            commands().find(str("sheet.duplicate"))->allResults();
        QVERIFY(std::ranges::find(copied, str("layers_total"), &doc::Field::name) != copied.end());
    }

    // ---- Real files

    void newEditAndLook() {
        const Ran made = hobel(words({"project", "new", "job.hbl", "--size", "200x100.5"}));
        QCOMPARE(made.exit, 0);
        QCOMPARE(made.err, QByteArray());
        QCOMPARE(files(), QStringList{str("job.hbl")});

        const Ran drawn = hobel(words({"draw", "rectangle", "job.hbl", "--on", "l1", "--corner",
                                       "10.5,10", "--size", "50x30"}));
        QCOMPARE(drawn.exit, 0);
        QCOMPARE(drawn.err, QByteArray());
        QVERIFY2(drawn.out.contains("created: v1\n"), drawn.out.constData());
        // From another start, so from the file.
        const QJsonObject bounds = ask(words({"query", "bounds", "job.hbl", "--objects", "v1"}));
        QCOMPARE(bounds.value(str("min")), QJsonValue(QJsonArray{10.5, 10}));
        QCOMPARE(bounds.value(str("max")), QJsonValue(QJsonArray{60.5, 40}));
        const Ran shown = hobel(words({"query", "bounds", "job.hbl", "--objects", "v1"}));
        QVERIFY2(shown.out.contains("min: 10.5,10\n"), shown.out.constData());
        QCOMPARE(files(), QStringList{str("job.hbl")});
        QVERIFY(QDir(file("run"))
                    .entryList(QDir::Files | QDir::System | QDir::NoDotAndDotDot)
                    .filter(str(".sock"))
                    .isEmpty());
    }

    void writesOnlyChanges() {
        makeProject("job.hbl");
        const auto bytes = [&] {
            QFile f(file("job.hbl"));
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        const auto writtenAt = [&] { return QFileInfo(file("job.hbl")).lastModified(); };
        const QByteArray before = bytes();
        const QDateTime then = writtenAt();
        QVERIFY(!before.isEmpty());
        const auto draw = words(
            {"draw", "circle", "job.hbl", "--on", "l1", "--centre", "50,50", "--radius", "5"});
        QCOMPARE(ask(draw + words({"--dry-run"})).value(str("created")),
                 QJsonValue(QJsonArray{str("v1")}));
        QVERIFY(!ask(words({"project", "info", "job.hbl"})).isEmpty());
        QVERIFY(bytes() == before && writtenAt() == then);
        QVERIFY(!ask(draw).isEmpty());
        QVERIFY(bytes() != before);
    }

    void namesOutsideAscii() {
        makeProject("\u0160onas.hbl");
        QCOMPARE(files(), words({"\u0160onas.hbl"}));
        const Ran renamed = hobel(words({"layer", "rename", "\u0160onas.hbl", "--id", "l1",
                                         "--name", "\u0104\u017euolas \U0001fab5"}));
        QCOMPARE(renamed.exit, 0);
        QCOMPARE(renamed.err, QByteArray());
        const Ran shown = hobel(words({"project", "info", "\u0160onas.hbl"}));
        QCOMPARE(shown.err, QByteArray());
#ifdef Q_OS_MACOS // where QProcess takes the letters of arguments apart
        const QString out = QString::fromUtf8(shown.out).normalized(QString::NormalizationForm_C);
#else
        const QString out = QString::fromUtf8(shown.out);
#endif
        QVERIFY2(out.contains(QString::fromUtf8("\u0104\u017euolas \U0001fab5")),
                 shown.out.constData());
    }

    void exitCodes() {
        makeProject("job.hbl");
        const auto json = [&](std::initializer_list<const char*> typed) {
            return hobel(words(typed) << str("--json"));
        };
        // Refused by the document, and nothing of it is saved.
        Ran ran = json({"layer", "rename", "job.hbl", "--id", "l7", "--name", "x"});
        QCOMPARE(ran.exit, 1);
        QCOMPARE(ran.out, QByteArray());
        QVERIFY(!ran.error().value(str("code")).toString().isEmpty());
        // By the files.
        ran = json({"project", "info", "none.hbl"});
        QCOMPARE(ran.exit, 1);
        QCOMPARE(ran.out, QByteArray());
        ran = json({"project", "new", "job.hbl"});
        QCOMPARE(ran.exit, 1);
        QFile bad(file("bad.hbl"));
        QVERIFY(bad.open(QIODevice::WriteOnly) && bad.write("not a project") > 0);
        bad.close();
        QCOMPARE(json({"project", "info", "bad.hbl"}).exit, 1);
        // Typed wrong. Without --json it is text.
        ran = json({"layer", "rename", "job.hbl", "--id", "l1"});
        QCOMPARE(ran.exit, 2);
        QCOMPARE(ran.error().value(str("code")).toString(), str("missing_argument"));
        ran = hobel(words({"layer", "rename", "job.hbl", "--id", "l1"}));
        QCOMPARE(ran.exit, 2);
        QCOMPARE(ran.out, QByteArray());
        QVERIFY2(ran.err.startsWith("Error: --name: "), ran.err.constData());
        QCOMPARE(hobel({}).exit, 2);
        QCOMPARE(hobel(words({"--help"})).exit, 0);
        QCOMPARE(files(), words({"bad.hbl", "job.hbl"}));
    }

    // A program without the MCP server has no trace of it. With it, --json is refused as an option
    // that hobel mcp does not have, so no server starts here.
    void agentServer() {
        const Ran ran = hobel(words({"mcp", "--root", ".", "--json"}));
        const QByteArray help = hobel(words({"--help"})).out;
#ifdef HOBEL_MCP
        QVERIFY(help.contains("hobel mcp --root"));
        QVERIFY2(!ran.err.contains("unknown_command"), ran.err);
#else
        QVERIFY(!help.toLower().contains("mcp"));
        QCOMPARE(ran.exit, 2);
        QCOMPARE(ran.out, QByteArray());
        QCOMPARE(ran.error().value(str("code")).toString(), str("unknown_command"));
#endif
        QVERIFY(!hobel(words({"reference"})).out.toLower().contains("mcp"));
    }

    void batch() {
        makeProject("job.hbl");
        const QByteArray steps =
            "{\"name\":\"draw.circle\",\"args\":{\"on\":\"l1\",\"centre\":[50,50],\"radius\":5}}\n"
            "\n"
            "{\"name\":\"transform.move\",\"args\":{\"objects\":\"$0.id\",\"by\":[1,0]}}\n";
        const QJsonObject done = ask(words({"batch", "job.hbl"}), steps);
        QCOMPARE(done.value(str("created")), QJsonValue(QJsonArray{str("v1")}));
        QCOMPARE(done.value(str("results")).toArray().size(), 2);
        QCOMPARE(ask(words({"query", "bounds", "job.hbl", "--objects", "v1"})).value(str("min")),
                 QJsonValue(QJsonArray{46, 45}));

        // The document refuses the step on the fourth line, and all of it is taken back.
        const Ran refused =
            hobel(words({"batch", "job.hbl"}),
                  steps + "{\"name\":\"layer.rename\",\"args\":{\"id\":\"l7\",\"name\":\"x\"}}\n");
        QCOMPARE(refused.exit, 1);
        QVERIFY2(refused.err.startsWith("Error: Line 4: "), refused.err.constData());
        QCOMPARE(ask(words({"query", "find", "job.hbl", "--objects", "layer=l1"}))
                     .value(str("ids"))
                     .toArray()
                     .size(),
                 1);
        // Typed wrong, so nothing was opened.
        const Ran wrong = hobel(words({"batch", "none.hbl", "--json"}), steps + "x\n");
        QCOMPARE(wrong.exit, 2);
        QCOMPARE(wrong.error().value(str("line")).toInt(), 4);
    }

    void importDrawing() {
        makeProject("job.hbl");
        QFile drawing(file("sign.svg"));
        QVERIFY(drawing.open(QIODevice::WriteOnly));
        drawing.write("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 100 50'>"
                      "<g id='Holes'><circle cx='10' cy='10' r='4'/></g>"
                      "<g id='Holes'><path d='M50,8h5h1e-13v5'/></g></svg>");
        drawing.close();
        const Ran refused = hobel(words({"import", "job.hbl", "sign.svg", "--sheet", "s1"}));
        QCOMPARE(refused.exit, 1);
        QVERIFY2(refused.err.contains("--units"), refused.err.constData());
        const QJsonObject done = ask(words({"import", "job.hbl", "sign.svg", "--sheet", "s1",
                                            "--units", "mm", "--at", "20,30"}));
        QCOMPARE(done.value(str("created")),
                 QJsonValue(QJsonArray{str("l2"), str("v1"), str("v2")}));
        QCOMPARE(done.value(str("notes"))[0][str("code")], QJsonValue(str("tiny_pieces")));
        // From the saved file.
        const QJsonObject bounds = ask(words({"query", "bounds", "job.hbl", "--objects", "v1"}));
        QCOMPARE(bounds.value(str("min")), QJsonValue(QJsonArray{20, 30}));
        QCOMPARE(bounds.value(str("max")), QJsonValue(QJsonArray{28, 38}));
        // A piece shorter than the spacing of numbers at the new place could not be moved.
        QCOMPARE(hobel(words({"transform", "move", "job.hbl", "--objects", "v2", "--by", "1000,0"}))
                     .exit,
                 0);
        QCOMPARE(hobel(words({"import", "job.hbl", "none.svg", "--sheet", "s1"})).exit, 1);
        QCOMPARE(hobel(words({"import", "job.hbl", "sign.svg", "--sheet", "s1", "--units", "mm",
                              "--page", "1"}))
                     .exit,
                 1);

        QFile pages(file("sign.pdf"));
        QVERIFY(pages.open(QIODevice::WriteOnly));
        pages.write(hobel::test::smallPdf({"1 1 m 2 2 l S", "3 3 m 5 6 l S"}));
        pages.close();
        const QJsonObject second =
            ask(words({"import", "job.hbl", "sign.pdf", "--sheet", "s1", "--page", "2"}));
        QCOMPARE(second.value(str("pages")), QJsonValue(2));
        QCOMPARE(second.value(str("notes")), QJsonValue(QJsonArray()));
        QCOMPARE(second.value(str("max")), QJsonValue(QJsonArray{5, 6}));
        QCOMPARE(hobel(words({"import", "--help"})).exit, 0);
    }

    void checkDrawing() {
        makeProject("job.hbl");
        ask(words({"draw", "line", "job.hbl", "--on", "l1", "--from", "10,10", "--to", "20,10"}));
        const QJsonObject done = ask(words({"check", "job.hbl"}));
        QCOMPARE(done.value(str("total")), QJsonValue(1));
        QCOMPARE(done.value(str("findings"))[0][str("kind")], QJsonValue(str("open")));
        QCOMPARE(done.value(str("findings"))[0][str("objects")], QJsonValue(QJsonArray{str("v1")}));
        // That something was found is a result, not a failure.
        const Ran found = hobel(words({"check", "job.hbl"}));
        QCOMPARE(found.exit, 0);
        QVERIFY2(found.out.contains("open"), found.out.constData());
    }

    void exportDrawing() {
        makeProject("job.hbl");
        ask(words(
            {"draw", "circle", "job.hbl", "--on", "l1", "--centre", "50,60", "--radius", "7.5"}));
        const auto contentOf = [&](const char* name) {
            QFile opened(file(name));
            return opened.open(QIODevice::ReadOnly) ? opened.readAll() : QByteArray();
        };
        const QByteArray project = contentOf("job.hbl");
        const QJsonObject done = ask(words({"export", "job.hbl", "sign.dxf", "--sheet", "s1"}));
        QCOMPARE(done.value(str("format")), QJsonValue(str("dxf")));
        QCOMPARE(done.value(str("total")), QJsonValue(1));
        QVERIFY(contentOf("sign.dxf").contains("\r\nCIRCLE\r\n"));
        // A command that only reads leaves the project alone.
        QVERIFY(contentOf("job.hbl") == project);

        const Ran refused = hobel(words({"export", "job.hbl", "sign.dxf", "--sheet", "s1"}));
        QCOMPARE(refused.exit, 1);
        QVERIFY2(refused.err.contains("already exists"), refused.err.constData());
        QCOMPARE(
            hobel(words({"export", "job.hbl", "sign.dxf", "--sheet", "s1", "--overwrite"})).exit,
            0);
        QCOMPARE(hobel(words({"export", "job.hbl", "sign.svg", "--sheet", "s1", "--objects",
                              "kind=text"}))
                     .exit,
                 1);
        QCOMPARE(contentOf("sign.svg"), QByteArray());

        ask(words({"import", "job.hbl", "sign.dxf", "--sheet", "s1"}));
        const QJsonObject bounds = ask(words({"query", "bounds", "job.hbl", "--objects", "v2"}));
        QCOMPARE(bounds.value(str("min")), QJsonValue(QJsonArray{42.5, 52.5}));
        QCOMPARE(bounds.value(str("max")), QJsonValue(QJsonArray{57.5, 67.5}));
        QCOMPARE(hobel(words({"export", "--help"})).exit, 0);
    }

    void renderSheet() {
        makeProject("job.hbl");
        ask(words(
            {"draw", "circle", "job.hbl", "--on", "l1", "--centre", "50,60", "--radius", "7.5"}));
        const auto contentOf = [&](const char* name) {
            QFile opened(file(name));
            return opened.open(QIODevice::ReadOnly) ? opened.readAll() : QByteArray();
        };
        const QByteArray project = contentOf("job.hbl");
        const QByteArray png = "\x89PNG\r\n";
        // A small one is in every project file.
        QVERIFY(project.contains("preview.png") && project.contains(png));

        const QJsonObject done = ask(words(
            {"render", "job.hbl", "a.png", "--sheet", "s1", "--around", "v1", "--pixels", "300"}));
        QCOMPARE(done.value(str("width")), QJsonValue(300));
        QCOMPARE(done.value(str("min")), QJsonValue(QJsonArray{41, 51}));
        QCOMPARE(done.value(str("max")), QJsonValue(QJsonArray{59, 69}));
        QVERIFY(!done.contains(str("image")));
        QVERIFY(contentOf("a.png").startsWith(png));
        QVERIFY(contentOf("job.hbl") == project);
        const Ran again = hobel(words({"render", "job.hbl", "a.png", "--sheet", "s1"}));
        QCOMPARE(again.exit, 1);
        QVERIFY2(again.err.contains("already exists"), again.err.constData());

        // Pages of letters are for programs only.
        const Ran bare = hobel(words({"render", "job.hbl", "--sheet", "s1"}));
        QCOMPARE(bare.exit, 2);
        QVERIFY2(bare.err.startsWith("Error: --file: "), bare.err.constData());
        const QJsonObject inResult = ask(words({"view", "render", "job.hbl", "--sheet", "s1"}));
        QVERIFY(QByteArray::fromBase64(inResult.value(str("image")).toString().toLatin1())
                    .startsWith(png));
    }

    // Fonts without a display, whatever the desktop has set.
    void text() {
        makeProject("job.hbl");
        qunsetenv("DISPLAY");
        qunsetenv("WAYLAND_DISPLAY");
        qputenv("QT_QPA_PLATFORM", "xcb");
        qputenv("QT_QPA_PLATFORMTHEME", "gtk3");
        const auto forget = qScopeGuard([] {
            qunsetenv("QT_QPA_PLATFORM");
            qunsetenv("QT_QPA_PLATFORMTHEME");
        });
        const auto typed = [](const QString& family, const char* text) {
            return words({"draw", "text", "job.hbl", "--on", "l1", "--at", "10,20", "--em", "10",
                          "--text", text, "--family"})
                   << family;
        };
        const Ran none = hobel(typed(str("No such font"), "I") << str("--json"));
        QCOMPARE(none.exit, 1);
        QCOMPARE(none.error().value(str("code")).toString(), str("font_not_found"));
        QCOMPARE(none.error().value(str("field")).toString(), str("family"));

        QString family;
        for (const char* name : {"Noto Sans", "DejaVu Sans", "Liberation Sans", "Arial"})
            if (family.isEmpty() && hobel(typed(str(name), "I") << str("--dry-run")).exit == 0)
                family = str(name);
        if (family.isEmpty())
            QSKIP("None of the fonts is installed");
        // A window's program would take this text for an option of its own.
        Ran ran = hobel(typed(family, "-platform"));
        QCOMPARE(ran.exit, 0);
        QCOMPARE(ran.err, QByteArray());
        const QJsonObject drawn = ask(words({"query", "get", "job.hbl", "--object", "v1"}));
        QVERIFY2(QJsonDocument(drawn).toJson().contains("\"-platform\""),
                 QJsonDocument(drawn).toJson().constData());
        const QJsonArray min = ask(words({"query", "bounds", "job.hbl", "--objects", "v1"}))
                                   .value(str("min"))
                                   .toArray();
        QVERIFY(min.size() == 2 && min[0].toDouble() > 10 && min[0].toDouble() < 12);
        QVERIFY(min[1].toDouble() < 20 && min[1].toDouble() > 15);

        // The same in a host that a window has started.
        const auto gui = opened("job.hbl");
        QVERIFY(gui);
        QJsonObject args = obj({{"on", "l1"},
                                {"text", QString::fromUtf8("Ą\nI")},
                                {"family", family},
                                {"em", 10},
                                {"at", QJsonArray{0, 0}}});
        const QJsonObject done = gui->command("draw.text", args);
        QVERIFY2(doneAt(done) > 0, QJsonDocument(done).toJson().constData());
        QCOMPARE(textsOf(done.value(str("created"))), QStringList{str("v2")});
        args.insert(str("family"), str("No such font"));
        QCOMPARE(codeOf(gui->command("draw.text", args)), str("font_not_found"));
        QVERIFY(gui->isConnected());
    }

    // The host's reply has the first 1024 only.
    void allIds() {
        makeProject("job.hbl");
        QVERIFY(!ask(words({"draw", "circle", "job.hbl", "--on", "l1", "--centre", "5,5",
                            "--radius", "0.5"}))
                     .isEmpty());
        const QJsonObject done =
            ask(words({"transform", "array", "job.hbl", "--objects", "v1", "--kind", "grid",
                       "--columns", "60", "--rows", "50", "--spacing", "3,1.5"}));
        const QStringList ids = textsOf(done.value(str("created")));
        QCOMPARE(ids.size(), 2999);
        QCOMPARE(QSet<QString>(ids.begin(), ids.end()).size(), 2999);
    }

    // ---- With another program

    void unsavedAfterACrash() {
        qputenv("XDG_STATE_HOME", file("state").toUtf8());
        QCOMPARE(hobel(words({"unsaved"})).out, QByteArray("projects: none\n"));
        QCOMPARE(ask(words({"unsaved"})), obj({{"projects", QJsonArray()}}));
        makeProject("job.hbl");
        const auto gui = opened("job.hbl");
        QVERIFY(gui);
        QCOMPARE(doneAt(gui->command("layer.rename", obj({{"id", "l1"}, {"name", "Oak"}}))), 1);
        gui->process->kill();
        QVERIFY(gui->process->waitForFinished(kLong));
        const QString path = QFileInfo(file("job.hbl")).canonicalFilePath();
        const QJsonArray found = ask(words({"unsaved"})).value(str("projects")).toArray();
        QCOMPARE(found.size(), 1);
        QCOMPARE(found[0][str("path")].toString(), path);
        QCOMPARE(found[0][str("state")].toString(), str("unsaved"));
        QCOMPARE(found[0][str("untitled")], QJsonValue(false));
        const auto changed =
            QDateTime::fromString(found[0][str("changed")].toString(), Qt::ISODate);
        QVERIFY(std::abs(changed.secsTo(QDateTime::currentDateTime())) < 120);
        const Ran shown = hobel(words({"unsaved"}));
        QCOMPARE(shown.exit, 0);
        QVERIFY2(shown.out.contains("state=unsaved") && shown.out.contains("job.hbl"),
                 shown.out.constData());

        // Every other command leaves them alone.
        Ran ran = hobel(words({"project", "info", "job.hbl", "--json"}));
        QCOMPARE(ran.exit, 1);
        QCOMPARE(ran.error().value(str("code")).toString(), str("recovery_required"));
        ran = hobel(words({"project", "recover", "job.hbl", "--json"}));
        QVERIFY2(ran.exit == 0, ran.err.constData());
        QCOMPARE(ask(words({"unsaved"})), obj({{"projects", QJsonArray()}}));
        auto again = opened("job.hbl");
        QVERIFY(again);
        QVERIFY(QJsonDocument(again->command("project.info")).toJson().contains("Oak"));

        // Somebody has replaced the file since. Then the changes stay where they are.
        QCOMPARE(doneAt(again->command("layer.rename", obj({{"id", "l1"}, {"name", "Ash"}}))), 1);
        again->process->kill();
        QVERIFY(again->process->waitForFinished(kLong));
        makeProject("other.hbl");
        QVERIFY(QFile::remove(file("job.hbl")) &&
                QFile::rename(file("other.hbl"), file("job.hbl")));
        for (int i = 0; i < 2; ++i) {
            ran = hobel(words({"project", "recover", "job.hbl", "--json"}));
            QCOMPARE(ran.exit, 1);
            QCOMPARE(ran.error().value(str("code")).toString(), str("file_changed"));
            QTRY_COMPARE(ask(words({"unsaved"})).value(str("projects")).toArray().size(), 1);
        }

        ran = hobel(words({"unsaved", "job.hbl"}));
        QCOMPARE(ran.exit, 2);
        QVERIFY(ran.out.isEmpty() && ran.err.startsWith("Error: "));
        ran = hobel(words({"unsaved", "job.hbl", "--json"}));
        QCOMPARE(ran.exit, 2);
        QCOMPARE(ran.error().value(str("code")).toString(), str("unexpected_argument"));
    }

    // The host was killed while it noted that the project is in another file now. The recovery
    // finds that out, and what the command does next has to go there.
    void recoveredElsewhere_data() {
        QTest::addColumn<QStringList>("command");
        QTest::addColumn<bool>("isSaved"); // all of it, before the crash
        const auto row = [](const char* name, const char* line, bool isSaved) {
            QTest::newRow(name) << str(line).split(u' ') << isSaved;
        };
        row("recover", "project recover job.hbl", true);
        row("recover, more unsaved", "project recover job.hbl", false);
        row("save", "project save job.hbl", true);
        row("save, more unsaved", "project save job.hbl", false);
    }
    void recoveredElsewhere() {
        QFETCH(const QStringList, command);
        QFETCH(const bool, isSaved);
        qputenv("XDG_STATE_HOME", file("state").toUtf8());
        const auto pathOf = [&](const char* of) {
            return ProjectPath::of(file(of), ProjectPath::For::Existing).value();
        };
        const auto journalOf = [&](const char* of) {
            return host::JournalFolder::ofUser().file(pathOf(of).key());
        };
        const auto bytesOf = [](const QString& of) {
            QFile f(of);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        makeProject("job.hbl");
        const auto gui = opened("job.hbl");
        QVERIFY(gui);
        const auto rename = [&](const char* to) {
            return doneAt(gui->command("layer.rename", obj({{"id", "l1"}, {"name", to}})));
        };
        QCOMPARE(rename("Oak"), 1);
        QCOMPARE(rename("Ash"), 2);
        const QByteArray before = bytesOf(journalOf("job.hbl"));
        QVERIFY(!before.isEmpty());
        QVERIFY(gui->command("project.save-as", obj({{"path", file("other.hbl")}}))
                    .contains(str("value")));
        const QByteArray old = bytesOf(file("job.hbl"));
        const QByteArray saved = bytesOf(file("other.hbl"));
        gui->process->kill();
        QVERIFY(gui->process->waitForFinished(kLong));
        QVERIFY(QFile::remove(journalOf("other.hbl")));
        {
            QFile journal(journalOf("job.hbl"));
            QVERIFY(journal.open(QIODevice::WriteOnly) && journal.write(before) == before.size());
        }
        {
            const doc::Registry none;
            const auto found =
                host::Journal::find(host::JournalFolder::ofUser(), pathOf("job.hbl"), none);
            QVERIFY(found && found.value());
            found.value()->journal->saving(
                {pathOf("other.hbl"), io::contentHash(saved), isSaved ? 2 : 1});
        }

        const Ran ran = hobel(command);
        QVERIFY2(ran.exit == 0, ran.err.constData());
        QVERIFY2(ran.err.contains("other.hbl") && !ran.err.contains("job.hbl"),
                 ran.err.constData());
        QCOMPARE(bytesOf(file("job.hbl")), old);
        if (isSaved && command[1] == u"recover")
            QCOMPARE(bytesOf(file("other.hbl")), saved);
        QCOMPARE(ask(words({"unsaved"})), obj({{"projects", QJsonArray()}}));
        const auto again = opened("other.hbl");
        QVERIFY(again);
        QVERIFY(QJsonDocument(again->command("project.info")).toJson().contains("Ash"));
    }

    // Those that cannot be recovered now are named with the reason, and stay as they are.
    void namesWhatCannotBeRecovered() {
        qputenv("XDG_STATE_HOME", file("state").toUtf8());
        QVERIFY(QDir().mkdir(file("stick")));
        makeProject("stick/job.hbl");
        const QString path = QFileInfo(file("stick/job.hbl")).canonicalFilePath();
        const auto gui = opened("stick/job.hbl");
        QVERIFY(gui);
        QCOMPARE(doneAt(gui->command("layer.rename", obj({{"id", "l1"}, {"name", "Oak"}}))), 1);
        gui->process->kill();
        QVERIFY(gui->process->waitForFinished(kLong));
        const auto only = [&] {
            const QJsonArray all = ask(words({"unsaved"})).value(str("projects")).toArray();
            return all.size() == 1 ? all[0].toObject() : QJsonObject();
        };
        QCOMPARE(only().value(str("state")).toString(), str("unsaved"));
        QVERIFY(!only().contains(str("record")));

        QVERIFY(QDir().rename(file("stick"), file("away")));
        QJsonObject left = only();
        QCOMPARE(left.value(str("state")).toString(), str("no_folder"));
        QCOMPARE(left.value(str("path")).toString(), path);
        const QString record = left.value(str("record")).toString();
        const auto bytes = [&] {
            QFile opened(record);
            return opened.open(QIODevice::ReadOnly) ? opened.readAll() : QByteArray();
        };
        const QByteArray before = bytes();
        QVERIFY(before.size() > 100);
        const Ran shown = hobel(words({"unsaved"}));
        QVERIFY2(shown.exit == 0 && shown.out.contains("state=no_folder") &&
                     shown.out.contains(record.toUtf8()),
                 shown.out.constData());

        QVERIFY(QDir().rename(file("away"), file("stick")));
        QVERIFY(QFile::rename(path, file("mine.hbl")) && QFile::link(file("mine.hbl"), path));
        QCOMPARE(only().value(str("state")).toString(), str("other_file"));
        QCOMPARE(only().value(str("record")).toString(), record);
        QCOMPARE(bytes(), before);
        QVERIFY(QFile::remove(path) && QFile::rename(file("mine.hbl"), path));

        QByteArray wrong = before;
        wrong[30] = char(wrong[30] ^ 1);
        const auto put = [&](const QByteArray& all) {
            QFile opened(record);
            return opened.open(QIODevice::WriteOnly) && opened.write(all) == all.size();
        };
        QVERIFY(put(wrong));
        QCOMPARE(only().value(str("state")).toString(), str("unreadable"));
        QCOMPARE(only().value(str("path")).toString(), QString());
        QCOMPARE(bytes(), wrong);
        QVERIFY(put(before));
        const Ran ran = hobel(words({"project", "recover", "stick/job.hbl", "--json"}));
        QVERIFY2(ran.exit == 0, ran.err.constData());
        QCOMPARE(ask(words({"unsaved"})), obj({{"projects", QJsonArray()}}));

        const Ran help = hobel(words({"unsaved", "--help"}));
        QCOMPARE(help.exit, 0);
        for (const char* state :
             {"unsaved", "damaged", "other_version", "no_folder", "other_file", "unreadable"})
            QVERIFY2(help.out.contains(QByteArray("  ") + state), state);
    }

    // What becomes of them, by a command that says so. In JSON, the notes are lines of their own.
    void settlesWhatACrashLeft_data() {
        QTest::addColumn<QString>("file");
        QTest::addColumn<QStringList>("typed");
        QTest::addColumn<QString>("fails");
        QTest::addColumn<QString>("note");
        QTest::addColumn<QString>("inFile"); // the name of the layer there, empty if there is none
        QTest::addColumn<QString>("inOther");
        QTest::addColumn<int>("left");
        const auto row = [](const char* name, const char* file, const QStringList& typed,
                            const char* fails, const char* note, const char* inFile,
                            const char* inOther, int left) {
            QTest::newRow(name) << str(file) << typed << str(fails) << str(note) << str(inFile)
                                << str(inOther) << left;
        };
        const QStringList discard = words({"project", "close", "job.hbl", "--discard"});
        const QStringList save = words({"project", "save", "job.hbl"});
        const QStringList over = words({"project", "save", "job.hbl", "--overwrite"});
        const QStringList saveAs = words({"project", "save-as", "job.hbl", "--path", "other.hbl"});
        const QStringList recover = words({"project", "recover", "job.hbl"});
        row("give up", "same", discard, "", "given_up", "Pine", "", 0);
        row("save", "same", save, "", "recovered", "Oak", "", 0);
        row("save as", "same", saveAs, "", "recovered", "Pine", "Oak", 0);
        row("no word about them", "same", words({"project", "close", "job.hbl"}),
            "recovery_required", "", "Pine", "", 1);
        row("both words", "same", words({"project", "close", "job.hbl", "--discard", "--save"}),
            "recovery_required", "", "Pine", "", 1);
        row("replaced, recover", "replaced", recover, "file_changed", "still_unsaved", "Ash", "",
            1);
        row("replaced, save", "replaced", save, "file_changed", "still_unsaved", "Ash", "", 1);
        row("replaced, overwrite", "replaced", over, "", "recovered", "Oak", "", 0);
        row("replaced, save as", "replaced", saveAs, "", "recovered", "Ash", "Oak", 0);
        row("replaced, give up", "replaced", discard, "", "given_up", "Ash", "", 0);
        row("gone, recover", "gone", recover, "file_changed", "still_unsaved", "", "", 1);
        row("gone, overwrite", "gone", over, "", "recovered", "Oak", "", 0);
        row("gone, save as", "gone", saveAs, "", "recovered", "", "Oak", 0);
        row("gone, give up", "gone", discard, "", "given_up", "", "", 0);
        row("nowhere to save", "same",
            words({"project", "save-as", "job.hbl", "--path", "none/other.hbl"}), "not_found",
            "still_unsaved", "Pine", "", 1);
    }
    void settlesWhatACrashLeft() {
        QFETCH(const QString, file);
        QFETCH(const QStringList, typed);
        QFETCH(const QString, fails);
        QFETCH(const QString, note);
        QFETCH(const QString, inFile);
        QFETCH(const QString, inOther);
        QFETCH(const int, left);
        const auto named = [](const char* path, const char* name) {
            return words({"layer", "rename", path, "--id", "l1", "--name", name});
        };
        const QString own = this->file("job.hbl");
        qputenv("XDG_STATE_HOME", this->file("state").toUtf8());
        makeProject("job.hbl");
        QCOMPARE(hobel(named("job.hbl", "Pine")).exit, 0);
        const auto gui = opened("job.hbl");
        QVERIFY(gui);
        QCOMPARE(doneAt(gui->command("layer.rename", obj({{"id", "l1"}, {"name", "Oak"}}))), 1);
        gui->process->kill();
        QVERIFY(gui->process->waitForFinished(kLong));
        if (file != str("same"))
            QVERIFY(QFile::remove(own));
        if (file == str("replaced")) {
            makeProject("new.hbl");
            QCOMPARE(hobel(named("new.hbl", "Ash")).exit, 0);
            QVERIFY(QFile::rename(this->file("new.hbl"), own));
        }

        const Ran ran = hobel(typed + words({"--json"}));
        QVERIFY2(ran.exit == (fails.isEmpty() ? 0 : 1), ran.err.constData());
        if (!fails.isEmpty())
            QCOMPARE(ran.error().value(str("code")).toString(), fails);
        for (const char* code : {"given_up", "recovered", "still_unsaved"})
            QCOMPARE(ran.err.contains(QByteArray("\"code\":\"") + code + '"'), note == str(code));
        QTRY_COMPARE(int(ask(words({"unsaved"})).value(str("projects")).toArray().size()), left);

        const auto nameIn = [&](const char* path) {
            if (!QFileInfo::exists(this->file(path)))
                return QString();
            const QString copy = this->file("look.hbl");
            QFile::remove(copy);
            if (!QFile::copy(this->file(path), copy))
                return str("not copied");
            const QByteArray about = hobel(words({"project", "info", "look.hbl", "--json"})).out;
            for (const char* name : {"Oak", "Pine", "Ash"})
                if (about.contains(name))
                    return str(name);
            return str("none of them");
        };
        QCOMPARE(nameIn("job.hbl"), inFile);
        QCOMPARE(nameIn("other.hbl"), inOther);
    }
    // Review of M1-62: the changes to two projects. Whatever is said about the one, those to the
    // other are neither overwritten nor given up, also if it is reached through a link.
    void leavesTheOtherRecord() {
        qputenv("XDG_STATE_HOME", file("state").toUtf8());
        for (const char* name : {"a.hbl", "b.hbl"}) {
            makeProject(name);
            const auto gui = opened(name);
            QVERIFY(gui);
            QCOMPARE(doneAt(gui->command("layer.rename", obj({{"id", "l1"}, {"name", "Oak"}}))), 1);
            gui->process->kill();
            QVERIFY(gui->process->waitForFinished(kLong));
        }
        const auto records = [&] {
            std::map<QString, QByteArray> all;
            const QDir folder(file("state/hobelcam/recovery"));
            for (const QString& name : folder.entryList(QDir::Files)) {
                QFile record(folder.filePath(name));
                all[name] = record.open(QIODevice::ReadOnly) ? record.readAll() : "unreadable";
            }
            return all;
        };
        const auto both = records();
        QCOMPARE(both.size(), std::size_t(2));
        QVERIFY(QFile::link(m_dir->path(), file("link")));
        for (const char* other : {"b.hbl", "./b.hbl", "link/b.hbl"}) {
            for (const bool overwrite : {false, true}) {
                QStringList typed =
                    words({"project", "save-as", "a.hbl", "--path", other, "--json"});
                if (overwrite)
                    typed << str("--overwrite");
                const Ran ran = hobel(typed);
                QCOMPARE(ran.exit, 1);
                QCOMPARE(ran.error().value(str("code")).toString(), str("recovery_required"));
                QVERIFY(ran.err.contains("still_unsaved"));
                QVERIFY(records() == both);
                // Each of the two is named where it is meant.
                QVERIFY(ran.error().value(str("message")).toString().contains(str("/b.hbl")));
                const qsizetype note = ran.err.indexOf("still_unsaved");
                QVERIFY2(ran.err.indexOf("/a.hbl", note) > note, ran.err.constData());
            }
        }
        QCOMPARE(hobel(words({"project", "close", "link/b.hbl", "--discard"})).exit, 0);
        const auto left = records();
        QCOMPARE(left.size(), std::size_t(1));
        QVERIFY(both.at(left.begin()->first) == left.begin()->second);
        QCOMPARE(
            hobel(words({"project", "save-as", "a.hbl", "--path", "b.hbl", "--overwrite"})).exit,
            0);
        QVERIFY(records().empty());
    }

    // The host has left by then, so there is nobody to say goodbye to.
    void refusedOpeningIsQuick() {
        QFile bad(file("bad.hbl"));
        QVERIFY(bad.open(QIODevice::WriteOnly) && bad.write("no project") > 0);
        bad.close();
        qint64 quickest = kLong;
        for (int i = 0; i < 3; ++i) {
            QElapsedTimer clock;
            clock.start();
            QCOMPARE(hobel(words({"project", "open", "bad.hbl"})).exit, 1);
            quickest = std::min(quickest, clock.elapsed());
        }
        // It was the two seconds that a client waits for a host to hang up.
        QVERIFY2(quickest < (hobel::test::kIsSanitized ? 10 : 1) * 1900,
                 qPrintable(QString::number(quickest)));
    }

    void nothingToSettle() {
        qputenv("XDG_STATE_HOME", file("state").toUtf8());
        for (const char* command : {"recover", "save", "close"}) {
            QStringList typed = words({"project", command, "gone.hbl", "--json"});
            if (str(command) == str("close"))
                typed << str("--discard");
            const Ran ran = hobel(typed);
            QCOMPARE(ran.exit, 1);
            QCOMPARE(ran.error().value(str("code")).toString(), str("not_found"));
            QVERIFY2(ran.err.contains("gone.hbl"), ran.err.constData());
        }
        QVERIFY(!QFileInfo::exists(file("gone.hbl")));
        // As ever, if all is saved.
        makeProject("job.hbl");
        const Ran ran = hobel(words({"project", "close", "job.hbl", "--discard", "--json"}));
        QVERIFY2(ran.exit == 0 && ran.err.isEmpty(), ran.err.constData());
    }

    void openElsewhere() {
        makeProject("job.hbl");
        const auto gui = opened("job.hbl");
        QVERIFY(gui);
        const auto rename =
            words({"layer", "rename", "job.hbl", "--id", "l1", "--name", "Oak", "--json"});
        // The window goes on reading meanwhile.
        Ran ran;
        std::thread other([&] { ran = hobel(rename); });
        const bool isTold = gui->next("activity.ended", kLong).has_value();
        other.join();
        QVERIFY(isTold);
        QCOMPARE(ran.exit, 0);
        QVERIFY2(ran.err.contains("\"code\":\"not_saved\""), ran.err.constData());
        QCOMPARE(revisionOf(gui->command("project.info")),
                 ran.json().value(str("revision")).toInteger(-1));
        // It cannot be opened a second time.
        ran = hobel(words({"project", "open", "job.hbl", "--json"}));
        QCOMPARE(ran.exit, 1);
        QCOMPARE(ran.error().value(str("code")).toString(), str("already_open"));
        // The file is as it was until someone saves.
        ran = hobel(words({"project", "save", "job.hbl", "--json"}));
        QCOMPARE(ran.exit, 0);
        QCOMPARE(ran.err, QByteArray());
        QCOMPARE(ran.json().value(str("path")).toString(),
                 QFileInfo(file("job.hbl")).canonicalFilePath());
        QVERIFY(gui->isConnected());
    }

#ifdef Q_OS_LINUX
    // Each time that it happens, and never else.
    void rightsThatAreLost() {
        const QString program = test::sandboxed(str(HOBEL_PROGRAM), m_dir->path());
        if (program.isEmpty())
            QSKIP("This system allows no sandbox.");
        makeProject("job.hbl");
        if (!test::letStrangerWrite(file("job.hbl")))
            QSKIP("This disk has no access lists.");
        const QStringList adding = words({"layer", "add", "job.hbl", "--sheet", "s1"});
        Ran ran = hobel(adding, {}, program);
        QCOMPARE(ran.exit, 0);
        QVERIFY2(ran.err.contains("access rights"), ran.err.constData());
        ran = hobel(adding, {}, program);
        QCOMPARE(ran.exit, 0);
        QCOMPARE(ran.err, QByteArray());

        // Asked for by name, it is part of the result.
        const QStringList saving = words({"project", "save", "job.hbl"});
        QVERIFY(test::letStrangerWrite(file("job.hbl")));
        ran = hobel(saving, {}, program);
        QCOMPARE(ran.exit, 0);
        QVERIFY2((ran.out + ran.err).contains("access rights"), (ran.out + ran.err).constData());
        QVERIFY(test::letStrangerWrite(file("job.hbl")));
        ran = hobel(saving + words({"--json"}), {}, program);
        const QJsonArray notes = ran.json().value(str("notes")).toArray();
        QCOMPARE(notes.size(), 1);
        QCOMPARE(notes[0][str("code")].toString(), str("rights_not_kept"));
        QVERIFY(!hobel(saving + words({"--json"}), {}, program).json().contains(str("notes")));

        // Outside the sandbox they are kept.
        QVERIFY(test::letStrangerWrite(file("job.hbl")));
        QVERIFY(!ask(saving).contains(str("notes")));
    }

    // A terminal sends Ctrl+C to the program and to its host, but the converter is in a group of
    // its own and would go on for minutes.
    void converterEndsToo() {
        makeProject("job.hbl");
        QVERIFY(QDir(m_dir->path()).mkdir(str("bin")));
        QFile stub(file("bin/gs"));
        QVERIFY(stub.open(QIODevice::WriteOnly));
        stub.write("#!/bin/sh\necho $$ > \"" + QFile::encodeName(file("pid.new")) + "\"\nmv \"" +
                   QFile::encodeName(file("pid.new")) + "\" \"" + QFile::encodeName(file("pid")) +
                   "\"\nexec sleep 250\n");
        stub.close();
        QVERIFY(stub.setPermissions(kAll));
        QFile drawing(file("sign.eps"));
        QVERIFY(drawing.open(QIODevice::WriteOnly));
        drawing.write("%!PS-Adobe-3.0 EPSF-3.0\n");
        drawing.close();

        QProcess process;
        process.setWorkingDirectory(m_dir->path());
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert(str("HOBEL_CONVERTERS"), file("bin"));
        process.setProcessEnvironment(environment);
        process.setChildProcessModifier([] { (void)::setpgid(0, 0); });
        process.start(str(HOBEL_PROGRAM),
                      words({"import", "job.hbl", "sign.eps", "--sheet", "s1"}));
        const bool hasStarted = QTest::qWaitFor([&] { return QFile::exists(file("pid")); }, kLong);
        QFile number(file("pid"));
        const auto converter =
            number.open(QIODevice::ReadOnly) ? pid_t(number.readAll().trimmed().toInt()) : 0;
        (void)::kill(-pid_t(process.processId()), SIGINT);
        QVERIFY(process.waitForFinished(kLong));
        QVERIFY(hasStarted && converter > 0);
        const bool hasEnded = QTest::qWaitFor([&] { return ::kill(converter, 0) != 0; }, kLong);
        if (!hasEnded)
            (void)::kill(converter, SIGKILL);
        QVERIFY(hasEnded);
    }

    // The converter is a child of the project's host, not of the command. The host ends it when the
    // command is gone, as above, but not when somebody ends the host itself.
    void converterEndsWithItsHost_data() {
        QTest::addColumn<int>("signal");
        QTest::newRow("Ctrl+C") << SIGINT;
        QTest::newRow("killed") << SIGKILL;
    }
    void converterEndsWithItsHost() {
#ifndef Q_OS_LINUX
        QSKIP("Only Linux can do that");
#endif
        QFETCH(const int, signal);
        makeProject("job.hbl");
        QVERIFY(QDir(m_dir->path()).mkdir(str("bin")));
        QFile stub(file("bin/gs"));
        QVERIFY(stub.open(QIODevice::WriteOnly));
        const QByteArray pids = QFile::encodeName(file("pids"));
        stub.write("#!/bin/sh\necho $$ $PPID > \"" + pids + ".new\"\nmv \"" + pids + ".new\" \"" +
                   pids + "\"\nexec sleep 250\n");
        stub.close();
        QVERIFY(stub.setPermissions(kAll));
        QFile drawing(file("sign.eps"));
        QVERIFY(drawing.open(QIODevice::WriteOnly));
        drawing.write("%!PS-Adobe-3.0 EPSF-3.0\n");
        drawing.close();

        QProcess process;
        process.setWorkingDirectory(m_dir->path());
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert(str("HOBEL_CONVERTERS"), file("bin"));
        process.setProcessEnvironment(environment);
        process.start(str(HOBEL_PROGRAM),
                      words({"import", "job.hbl", "sign.eps", "--sheet", "s1"}));
        QVERIFY(QTest::qWaitFor([&] { return QFile::exists(file("pids")); }, kLong));
        QFile numbers(file("pids"));
        QVERIFY(numbers.open(QIODevice::ReadOnly));
        const QList<QByteArray> both = numbers.readAll().trimmed().split(' ');
        QCOMPARE(both.size(), 2);
        const auto converter = pid_t(both[0].toInt());
        const auto host = pid_t(both[1].toInt());
        QVERIFY(converter > 1 && host > 1);
        (void)::kill(host, signal);
        const bool hasEnded = QTest::qWaitFor([&] { return ::kill(converter, 0) != 0; }, kLong);
        if (!hasEnded)
            (void)::kill(converter, SIGKILL);
        QVERIFY(process.state() == QProcess::NotRunning || process.waitForFinished(kLong));
        QVERIFY(hasEnded);
    }
#endif

    void hostGivesUp_data() {
        QTest::addColumn<int>("signal");
        QTest::addColumn<QString>("code");
        QTest::newRow("silent") << SIGSTOP << str("host_silent");
        QTest::newRow("gone") << SIGKILL << str("host_lost");
    }
    void hostGivesUp() {
        QFETCH(int, signal);
        makeProject("job.hbl");
        const auto gui = opened("job.hbl", HOBEL_SLOW_HOST);
        QVERIFY(gui);
        // Only the slow host knows it.
        doc::Registry all = commands();
        doc::Command slow;
        slow.name = str("test.slow");
        slow.summary = str("For the tests.");
        slow.effect = doc::Command::Effect::Modifies;
        slow.arguments = {doc::Field::integer("ms", "How long it takes.").require()};
        slow.run = [](doc::CommandContext&, const doc::Arguments&) -> doc::Result<QJsonObject> {
            return QJsonObject{};
        };
        QVERIFY(all.add(slow));
        Setup setup{str(HOBEL_SLOW_HOST), noInput, {}};
        setup.times.ping = std::chrono::milliseconds(100);
        setup.times.silent = std::chrono::milliseconds(1000);
        Answer answer;
        std::thread other([&] {
            answer = runCommandLine(
                all, {str("test"), str("slow"), file("job.hbl"), str("--ms=50000"), str("--json")},
                setup);
        });
        const bool hasStarted = gui->next("activity.started", kLong).has_value();
        const auto pid = static_cast<pid_t>(gui->process->processId());
        const bool isHit = ::kill(pid, hasStarted ? signal : SIGKILL) == 0;
        other.join();
        ::kill(pid, SIGKILL);
        QVERIFY(hasStarted && isHit);
        QCOMPARE(int(answer.exit), 4);
        QCOMPARE(answer.output, QByteArray());
        QTEST((Ran{4, {}, answer.messages}.error().value(str("code")).toString()), "code");
    }
};

HOBEL_PARTS_TEST_MAIN(CommandLineTest)
#include "tst_command_line.moc"
