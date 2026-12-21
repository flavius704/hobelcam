// SPDX-License-Identifier: EUPL-1.2
#include "doc/command.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QJsonDocument>

#include <limits>

using namespace hobel::doc;

namespace {

QJsonObject json(const QByteArray& text) {
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(text, &error);
    if (error.error != QJsonParseError::NoError)
        qFatal("Bad JSON in the test: %s", text.constData());
    return document.object();
}

// Close to the real dogbone command, and uses most of what a declaration can say.
Command sample() {
    Command c;
    c.name = QStringLiteral("corner.dogbone");
    c.summary = QStringLiteral("Cut corners so a square part fits.");
    c.effect = Command::Effect::Modifies;
    c.arguments = {
        Field::of(ValueType::Selector, "select", "Contours to treat.").require(),
        Field::number("radius", "Cutter radius.").mm().above(0).upTo(100).require(),
        Field::number("angle_limit", "Largest corner angle.")
            .degrees()
            .from(1)
            .upTo(179)
            .orElse(135),
        Field::choice("side", "Side of the cut.",
                      {QStringLiteral("inside"), QStringLiteral("outside"), QStringLiteral("auto")})
            .orElse(QStringLiteral("auto")),
        Field::integer("limit", "Most corners to treat.").from(1),
        Field::of(ValueType::Point, "corners", "Only these corners.").mm().many(),
        Field::of(ValueType::Colour, "colour", "Colour of the result."),
        Field::of(ValueType::Id, "layer", "Layer for the result."),
        Field::of(ValueType::Size, "area", "Working area.").mm()};
    c.results = {Field::of(ValueType::Object, "skipped", "Corners left alone and why.").many()};
    c.run = [](CommandContext&, const Arguments&) -> Result<QJsonObject> { return QJsonObject{}; };
    return c;
}

} // namespace

class TestCommand : public QObject {
    Q_OBJECT

private slots:
    void acceptsAndFillsDefaults();
    void refuses_data();
    void refuses();
    void refusesNonFinite();
    void hintsAreUseful();
    void readingCommandHasNoDryRun();
    void textValues_data();
    void textValues();
    void schema();
    void resultSchemaHasCommonFields();
    void helpAndReference();
    void badDeclarations_data();
    void badDeclarations();
    void registry();
    void batchSteps();
    void batchRefuses_data();
    void batchRefuses();
    void filesOfACall();
};

void TestCommand::acceptsAndFillsDefaults() {
    const auto result = checkArguments(
        sample(), json(R"({"select":"layer=Holes closed","radius":3.5,"corners":[[1,2],[3,4.5]],
                           "area":[2500,1250],"layer":"l3","colour":"#Ff8000","if_revision":7})"));
    QVERIFY(result);
    const Arguments& a = result.value();
    QCOMPARE(a.number("radius"), 3.5);
    QCOMPARE(a.number("angle_limit"), 135.0);
    QCOMPARE(a.text("side"), QStringLiteral("auto"));
    QCOMPARE(a.pair("area"), (hobel::geom::Vec2{2500, 1250}));
    QCOMPARE(a.list("corners").size(), 2);
    QCOMPARE(a.integer("if_revision"), 7);
    QCOMPARE(a.boolean("dry_run"), false);
    QVERIFY(!a.has("limit"));
}

void TestCommand::refuses_data() {
    QTest::addColumn<QByteArray>("change"); // merged into a valid call. null removes
    QTest::addColumn<QString>("code");
    QTest::addColumn<QString>("argument");
    const auto row = [](const char* change, const char* code, const char* argument) {
        QTest::newRow(change) << QByteArray(change) << QString::fromLatin1(code)
                              << QString::fromLatin1(argument);
    };
    row(R"({"radius":null})", "missing_argument", "radius");
    row(R"({"radios":3})", "unknown_argument", "radios");
    row(R"({"radius":"3"})", "wrong_type", "radius");
    row(R"({"radius":[3]})", "wrong_type", "radius");
    row(R"({"radius":0})", "out_of_range", "radius");
    row(R"({"radius":100.001})", "out_of_range", "radius");
    row(R"({"angle_limit":0.5})", "out_of_range", "angle_limit");
    row(R"({"side":"Inside"})", "invalid_choice", "side");
    row(R"({"limit":1.5})", "wrong_type", "limit");
    row(R"({"limit":1e300})", "wrong_type", "limit");
    row(R"({"limit":0})", "out_of_range", "limit");
    row(R"({"corners":[1,2]})", "wrong_type", "corners");
    row(R"({"corners":[[1,2,3]]})", "wrong_type", "corners");
    row(R"({"corners":{"x":1}})", "wrong_type", "corners");
    row(R"({"area":[0,5]})", "out_of_range", "area");
    row(R"({"area":[-1,5]})", "out_of_range", "area");
    row(R"({"colour":"red"})", "invalid_format", "colour");
    row(R"({"colour":"#ff80001"})", "invalid_format", "colour");
    row(R"({"layer":"3"})", "invalid_format", "layer");
    row(R"({"layer":"l03"})", "invalid_format", "layer");
    row(R"({"layer":"l3\n"})", "invalid_format", "layer");
    row(R"({"select":"  "})", "invalid_format", "select");
    row(R"({"dry_run":1})", "wrong_type", "dry_run");
    row(R"({"if_revision":-1})", "out_of_range", "if_revision");
}

void TestCommand::refuses() {
    QFETCH(QByteArray, change);
    QJsonObject call = json(R"({"select":"v1","radius":3})");
    const QJsonObject changes = json(change);
    for (auto it = changes.begin(); it != changes.end(); ++it) {
        if (it.value().isNull())
            call.remove(it.key());
        else
            call[it.key()] = it.value();
    }
    const auto result = checkArguments(sample(), call);
    QVERIFY(!result);
    QTEST(result.error().code, "code");
    QTEST(result.error().argument, "argument");
    QVERIFY(!result.error().message.isEmpty());
    QVERIFY(!result.error().hint.isEmpty());
}

void TestCommand::refusesNonFinite() {
    for (double bad :
         {std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()}) {
        QJsonObject call = json(R"({"select":"v1"})");
        call[QStringLiteral("radius")] = bad;
        QVERIFY(!checkArguments(sample(), call));
    }
}

void TestCommand::hintsAreUseful() {
    const auto typo = checkArguments(sample(), json(R"({"select":"v1","raduis":3})"));
    QCOMPARE(typo.error().hint, QStringLiteral("Did you mean radius?"));
    const auto range = checkArguments(sample(), json(R"({"select":"v1","radius":-2.5})"));
    QCOMPARE(range.error().hint, QStringLiteral("Use a value above 0 and at most 100."));
    QVERIFY(range.error().message.contains(QStringLiteral("-2.5")));
}

void TestCommand::readingCommandHasNoDryRun() {
    Command c = sample();
    c.effect = Command::Effect::Reads;
    const auto result = checkArguments(c, json(R"({"select":"v1","radius":3,"dry_run":true})"));
    QCOMPARE(result.error().code, QStringLiteral("unknown_argument"));
}

void TestCommand::textValues_data() {
    QTest::addColumn<int>("type");
    QTest::addColumn<QString>("text");
    QTest::addColumn<QByteArray>("expected"); // JSON inside an array. Empty: refused
    const auto row = [](ValueType type, const char* text, const char* expected) {
        QTest::addRow("%d %s", int(type), text)
            << int(type) << QString::fromLatin1(text) << QByteArray(expected);
    };
    row(ValueType::Number, "1.5", "[1.5]");
    row(ValueType::Number, "1,5", "");
    row(ValueType::Number, "nan", "");
    row(ValueType::Integer, "12", "[12]");
    row(ValueType::Boolean, "true", "[true]");
    row(ValueType::Boolean, "yes", "");
    row(ValueType::Point, "10.5,-20", "[[10.5,-20]]");
    row(ValueType::Point, "10,5,20", "");
    row(ValueType::Point, "10", "");
    row(ValueType::Size, "2500x1250", "[[2500,1250]]");
    row(ValueType::Size, "2500,1250", "");
    row(ValueType::Text, "1.5", "[\"1.5\"]");
}

void TestCommand::textValues() {
    QFETCH(int, type);
    QFETCH(QString, text);
    QFETCH(QByteArray, expected);
    const auto result = valueFromText(Field::of(ValueType(type), "x", "X."), text);
    QCOMPARE(bool(result), !expected.isEmpty());
    if (result)
        QCOMPARE(QJsonArray{result.value()}, QJsonDocument::fromJson(expected).array());
    else
        QCOMPARE(result.error().code, QStringLiteral("invalid_format"));
}

void TestCommand::schema() {
    const QJsonObject schema = argumentSchema(sample());
    QCOMPARE(schema[QStringLiteral("type")], QStringLiteral("object"));
    QCOMPARE(schema[QStringLiteral("additionalProperties")], false);
    QCOMPARE(schema[QStringLiteral("required")].toArray(),
             (QJsonArray{QStringLiteral("select"), QStringLiteral("radius")}));
    const QJsonObject properties = schema[QStringLiteral("properties")].toObject();
    QCOMPARE(properties.size(), 11); // nine declared, dry_run and if_revision
    QCOMPARE(properties[QStringLiteral("radius")].toObject(),
             json(R"({"type":"number","exclusiveMinimum":0,"maximum":100,
                      "description":"Cutter radius. In mm."})"));
    QCOMPARE(properties[QStringLiteral("side")].toObject(),
             json(R"({"type":"string","enum":["inside","outside","auto"],"default":"auto",
                      "description":"Side of the cut."})"));
    // JSON numbers hold whole numbers exactly only up to 2^53 - 1.
    QCOMPARE(properties[QStringLiteral("if_revision")].toObject()[QStringLiteral("maximum")],
             9007199254740991.0);
    QCOMPARE(properties[QStringLiteral("limit")].toObject()[QStringLiteral("minimum")], 1);
    const QJsonObject corners = properties[QStringLiteral("corners")].toObject();
    QCOMPARE(corners[QStringLiteral("items")].toObject(),
             json(R"({"type":"array","items":{"type":"number"},"minItems":2,"maxItems":2})"));
}

void TestCommand::resultSchemaHasCommonFields() {
    const QJsonObject schema = resultSchema(sample());
    for (const char* name : {"skipped", "revision", "created", "changed", "deleted"})
        QVERIFY(schema[QStringLiteral("properties")].toObject().contains(QLatin1StringView(name)));
    QVERIFY(!schema.contains(QStringLiteral("additionalProperties")));
}

void TestCommand::helpAndReference() {
    const QString help = helpText(sample());
    QVERIFY(help.contains(QStringLiteral("hobel corner dogbone <project.hbl>")));
    QVERIFY(help.contains(QStringLiteral("--angle-limit <number>")));
    QVERIFY(help.contains(QStringLiteral("degrees, at least 1 and at most 179, default 135")));
    QVERIFY(help.contains(QStringLiteral("--dry-run")));
    const QString entry = referenceEntry(sample());
    QVERIFY(entry.contains(QStringLiteral("| `side` | inside\\|outside\\|auto |")));
}

void TestCommand::badDeclarations_data() {
    QTest::addColumn<Command>("command");
    const auto row = [](const char* title, auto change) {
        Command c = sample();
        change(c);
        QTest::newRow(title) << c;
    };
    const auto withField = [&row](const char* title, const Field& field) {
        row(title, [&field](Command& c) { c.arguments.push_back(field); });
    };
    row("no group", [](Command& c) { c.name = QStringLiteral("dogbone"); });
    row("upper case", [](Command& c) { c.name = QStringLiteral("corner.dogBone"); });
    row("no summary", [](Command& c) { c.summary.clear(); });
    row("no handler", [](Command& c) { c.run = nullptr; });
    withField("twice", Field::number("radius", "Again."));
    withField("clashes with common", Field::boolean("dry_run", "Mine."));
    withField("reserved", Field::text("project", "Mine."));
    withField("dash", Field::text("a-b", "X."));
    withField("default out of range", Field::number("x", "X.").from(1).orElse(0));
    withField("default of wrong type", Field::number("x", "X.").orElse(QStringLiteral("1")));
    withField("required with default", Field::number("x", "X.").require().orElse(1));
    withField("empty range", Field::number("x", "X.").from(2).upTo(1));
    withField("range on text", Field::text("x", "X.").from(2));
    withField("choice without choices", Field::choice("x", "X.", {}));
    // The first five were found by B in review.
    withField("size may be zero", Field::of(ValueType::Size, "x", "X.").from(0));
    withField("size may be negative", Field::of(ValueType::Size, "x", "X.").above(-1));
    withField("empty exclusive range", Field::number("x", "X.").above(1).upTo(1));
    withField("infinite limit",
              Field::number("x", "X.").upTo(std::numeric_limits<double>::infinity()));
    withField("limit is not a number",
              Field::number("x", "X.").from(std::numeric_limits<double>::quiet_NaN()));
    withField("no whole number in range", Field::integer("x", "X.").above(1).upTo(1));
    withField("broken limit on integer", Field::integer("x", "X.").from(1.5));
    withField("size without room", Field::of(ValueType::Size, "x", "X.").upTo(0));
    withField("impossible item count", Field::text("x", "X.").many(2, 1));
    withField("call with default",
              Field::of(ValueType::Call, "x", "X.").orElse(json(R"({"name":"a.b"})")));
    withField("no room below the largest integer",
              Field::integer("x", "X.").above(9007199254740991.0));
    row("control name on a reading command", [](Command& c) {
        c.effect = Command::Effect::Reads;
        c.arguments.push_back(Field::integer("if_revision", "Mine."));
    });
    row("result name of the protocol",
        [](Command& c) { c.results.push_back(Field::boolean("truncated", "Mine.")); });
    withField("object argument", Field::of(ValueType::Object, "x", "X."));
}

void TestCommand::badDeclarations() {
    QFETCH(Command, command);
    QCOMPARE(declarationProblems(command).size(), 1);
    Registry registry;
    QVERIFY(!registry.add(command));
    QVERIFY(registry.all().empty());
}

void TestCommand::registry() {
    Registry registry;
    QVERIFY(registry.add(sample()));
    QVERIFY(!registry.add(sample()));
    Command other = sample();
    other.name = QStringLiteral("check.duplicates");
    QVERIFY(registry.add(other));
    QCOMPARE(registry.all().size(), std::size_t(2));
    QCOMPARE(registry.all().front()->name, QStringLiteral("check.duplicates"));
    QVERIFY(registry.lookUp(QStringLiteral("corner.dogbone")));
    const auto typo = registry.lookUp(QStringLiteral("corner.dogbones"));
    QCOMPARE(typo.error().code, QStringLiteral("unknown_command"));
    QCOMPARE(typo.error().hint, QStringLiteral("Did you mean corner.dogbone?"));
    const QString page = referencePage(registry);
    QVERIFY(page.indexOf(QStringLiteral("## check")) < page.indexOf(QStringLiteral("## corner")));
}

namespace {

Command simple(const char* name, std::vector<Field> arguments) {
    Command c = sample();
    c.name = QString::fromLatin1(name);
    c.arguments = std::move(arguments);
    c.results.clear();
    return c;
}

Registry batchRegistry() {
    Registry registry;
    std::vector<Command> commands{
        sample(),
        simple("project.batch",
               {Field::of(ValueType::Call, "steps", "Commands to run.").many(1, 3).require()}),
        simple("import.file", {Field::of(ValueType::InputFile, "file", "Drawing.").require()}),
        simple("export.file", {Field::of(ValueType::OutputFile, "file", "Result.").require()}),
        simple("project.undo", {}),
        simple("project.new", {})};
    commands[4].allowedInBatch = false;
    commands[5].scope = Command::Scope::Program;
    for (const Command& command : commands) {
        if (!registry.add(command))
            qFatal("Bad command in the test");
    }
    return registry;
}

} // namespace

void TestCommand::batchSteps() {
    const Registry registry = batchRegistry();
    const Command& batch = *registry.find(QStringLiteral("project.batch"));
    const auto result = registry.check(batch, json(R"({"if_revision":4,"steps":[
        {"name":"corner.dogbone","args":{"select":"v1","radius":3}},
        {"name":"import.file","args":{"file":"a.dxf"}}]})"));
    QVERIFY(result);
    const QJsonArray steps = result.value().list("steps");
    QCOMPARE(steps.size(), 2);
    // Defaults are filled in, and the common arguments stay with the batch.
    QCOMPARE(steps[0].toObject()[QStringLiteral("args")].toObject(),
             json(R"({"select":"v1","radius":3,"angle_limit":135,"side":"auto"})"));
    QCOMPARE(result.value().integer("if_revision"), 4);

    const QJsonObject schema = argumentSchema(batch)[QStringLiteral("properties")]
                                   .toObject()[QStringLiteral("steps")]
                                   .toObject();
    QCOMPARE(schema[QStringLiteral("minItems")], 1);
    QCOMPARE(schema[QStringLiteral("maxItems")], 3);
    QCOMPARE(schema[QStringLiteral("items")].toObject(),
             json(R"({"type":"object","properties":{"name":{"type":"string"},
                      "args":{"type":"object"}},"required":["name"],
                      "additionalProperties":false})"));

    const auto line = valueFromText(batch.arguments.front(), QStringLiteral("{\"name\":\"a.b\"}"));
    QCOMPARE(line.value().toObject(), json(R"({"name":"a.b"})"));
    QVERIFY(!valueFromText(batch.arguments.front(), QStringLiteral("a.b")));
}

void TestCommand::batchRefuses_data() {
    QTest::addColumn<QByteArray>("steps");
    QTest::addColumn<QString>("code");
    QTest::addColumn<QString>("argument");
    QTest::addColumn<int>("step"); // -1: the batch itself
    const auto row = [](const char* steps, const char* code, const char* argument, int step) {
        QTest::newRow(steps) << QByteArray(steps) << QString::fromLatin1(code)
                             << QString::fromLatin1(argument) << step;
    };
    const char* good = R"({"name":"import.file","args":{"file":"a"}})";
    row("[]", "out_of_range", "steps", -1);
    row(R"(["import.file"])", "wrong_type", "steps", -1);
    row(R"(["{\"name\":\"import.file\"}"])", "wrong_type", "steps", -1);
    row(R"([{"args":{}}])", "wrong_type", "steps", -1);
    row(R"([{"name":"import.file","args":[]}])", "wrong_type", "steps", -1);
    row(R"([{"name":"import.file","arg":{}}])", "wrong_type", "steps", -1);
    row(R"([{"name":"import.file"}])", "missing_argument", "file", 0);
    row(R"([{"name":"import.fil"}])", "unknown_command", "", 0);
    row(R"([{"name":"project.batch","args":{"steps":[]}}])", "not_in_batch", "steps", 0);
    row(R"([{"name":"export.file","args":{"file":"a"}}])", "not_in_batch", "steps", 0);
    row(R"([{"name":"project.undo"}])", "not_in_batch", "steps", 0);
    row(R"([{"name":"project.new"}])", "not_in_batch", "steps", 0);
    row(R"([{"name":"import.file","args":{"file":"a","dry_run":true}}])", "unknown_argument",
        "dry_run", 0);
    const QByteArray second =
        QByteArray("[") + good + R"(,{"name":"import.file","args":{"file":3}}])";
    row(second.constData(), "wrong_type", "file", 1);
    const QByteArray four = QByteArray("[") + good + ',' + good + ',' + good + ',' + good + ']';
    row(four.constData(), "out_of_range", "steps", -1);
}

void TestCommand::batchRefuses() {
    QFETCH(QByteArray, steps);
    QFETCH(int, step);
    const Registry registry = batchRegistry();
    const auto result = registry.check(*registry.find(QStringLiteral("project.batch")),
                                       json("{\"steps\":" + steps + "}"));
    QVERIFY(!result);
    QTEST(result.error().code, "code");
    QTEST(result.error().argument, "argument");
    QCOMPARE(result.error().step.value_or(-1), step);
}

void TestCommand::filesOfACall() {
    const Registry registry = batchRegistry();
    const Command& batch = *registry.find(QStringLiteral("project.batch"));
    const auto checked = registry.check(batch, json(R"({"steps":[
        {"name":"corner.dogbone","args":{"select":"v1","radius":3}},
        {"name":"import.file","args":{"file":"../a.dxf"}}]})"));
    const auto nested = registry.files(batch, checked.value());
    QCOMPARE(nested.size(), std::size_t(1));
    QCOMPARE(nested[0].path, QStringLiteral("../a.dxf"));
    QCOMPARE(nested[0].writes, false);
    QCOMPARE(nested[0].step.value(), 1);

    const Command& output = *registry.find(QStringLiteral("export.file"));
    const auto direct =
        registry.files(output, registry.check(output, json(R"({"file":"b.svg"})")).value());
    QCOMPARE(direct.size(), std::size_t(1));
    QCOMPARE(direct[0].writes, true);
    QVERIFY(!direct[0].step);
}

HOBEL_TEST_MAIN(TestCommand)
#include "tst_command.moc"
