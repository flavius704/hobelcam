// SPDX-License-Identifier: EUPL-1.2
// Written by the reviewer of M1-22 from docs/hbl-format.md, "Text".
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>

using namespace hobel;
using namespace hobel::doc;
using geom::Contour;
using geom::Transform;
using geom::Vec2;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

int outlined = 0;

// Every letter is 0.6 em wide, and drawn as a box over all of its width. Places each
// line by the rules of the format, for an anchor at the origin.
Result<std::vector<Contour>> boxes(const TextShape& shape, const std::function<bool()>& = {}) {
    ++outlined;
    std::vector<Contour> all;
    const QStringList lines = shape.text.split(u'\n');
    for (qsizetype k = 0; k < lines.size(); ++k) {
        // Below -0.6 the letters run backwards, so the last one can be the leftmost.
        const double step = (0.6 + shape.letterSpacing) * shape.em;
        const double last = double(std::max<qsizetype>(lines[k].size() - 1, 0)) * step;
        const double from = std::min(0.0, last);
        const double to = std::max(0.0, last) + 0.6 * shape.em;
        const double left = shape.align == TextAlign::Left     ? -from
                            : shape.align == TextAlign::Center ? -(from + to) / 2
                                                               : -to;
        for (qsizetype i = 0; i < lines[k].size(); ++i)
            if (lines[k][i] != u' ')
                all.push_back(*geom::rectangleOutline(
                    {left + double(i) * step, -double(k) * shape.lineSpacing * shape.em},
                    0.6 * shape.em, 0.7 * shape.em, 0.0));
    }
    return all;
}

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        if (!addStructureCommands(made) || !addTransformCommands(made) ||
            !addArrangeCommands(made) || !addQueryCommands(made) || !addTextCommands(made, boxes))
            qFatal("The commands do not follow the registry rules");
        return made;
    }();
    return r;
}

const Command& drawText() {
    return *registry().find(str("draw.text"));
}

const Field& field(const char* name) {
    for (const Field& f : drawText().arguments)
        if (f.name == str(name))
            return f;
    qFatal("draw.text has no argument %s", name);
}

QJsonObject textArgs(const QJsonObject& more = {}) {
    QJsonObject args{{str("on"), str("l1")},
                     {str("text"), str("ABC\nD")},
                     {str("family"), str("Boxes")},
                     {str("em"), 10},
                     {str("at"), QJsonArray{100, 50}}};
    for (auto it = more.begin(); it != more.end(); ++it)
        args.insert(it.key(), it.value());
    return args;
}

Result<Reply> run(Session& session, const char* name, const QJsonObject& args = {}) {
    return session.run(str(name), args, Author::Mcp);
}

const Path& pathOf(const Session& session, const char* id) {
    return std::get<Path>(findObject(session.project(), str(id))->object->content);
}

const TextShape& textOf(const Session& session, const char* id) {
    return std::get<TextShape>(pathOf(session, id).live);
}

bool near(Vec2 a, Vec2 b) {
    return geom::distance(a, b) < 1e-9;
}

// The stored outline is the one its parameters give, under its matrix.
bool outlineFollowsParameters(const Path& path) {
    const TextShape& shape = std::get<TextShape>(path.live);
    const auto fresh = boxes(shape);
    const Transform toSheet = compose(path.matrix, Transform::translation({shape.x, shape.y}));
    if (fresh.value().size() != path.contours.size())
        return false;
    for (std::size_t i = 0; i < path.contours.size(); ++i) {
        const auto& expected = fresh.value()[i].segments();
        for (const geom::Segment& e : expected) {
            const auto& stored = path.contours[i].segments();
            // A mirrored contour may be stored the other way round, from another corner.
            if (std::ranges::none_of(stored, [&](const geom::Segment& s) {
                    return near(s.start(), toSheet(e.start()));
                }))
                return false;
        }
    }
    return true;
}

} // namespace

class ReviewTextAlign : public QObject {
    Q_OBJECT

private slots:
    void declaredAsTheFormatSays() {
        const Field& align = field("align");
        QCOMPARE(align.type, ValueType::Choice);
        QCOMPARE(align.choices, (QStringList{str("left"), str("center"), str("right")}));
        const QJsonObject properties =
            argumentSchema(drawText()).value(str("properties")).toObject();
        const auto keyword = [&](const char* name, const char* key) {
            return properties.value(str(name)).toObject().value(str(key));
        };
        QCOMPARE(keyword("align", "default"), QJsonValue(str("left")));
        QCOMPARE(keyword("letter_spacing", "default"), QJsonValue(0));
        QCOMPARE(keyword("letter_spacing", "minimum"), QJsonValue(-1));
        QCOMPARE(keyword("letter_spacing", "maximum"), QJsonValue(10));
        QCOMPARE(keyword("line_spacing", "default"), QJsonValue(1.2));
        QCOMPARE(keyword("line_spacing", "exclusiveMinimum"), QJsonValue(0));
        QCOMPARE(keyword("line_spacing", "maximum"), QJsonValue(10));
        // They are multiples of em, so no unit may be claimed.
        QCOMPARE(field("letter_spacing").unit, Unit::None);
        QCOMPARE(field("line_spacing").unit, Unit::None);
        const QString help = helpText(drawText());
        for (const char* part :
             {"--align", "left|center|right", "--letter-spacing", "--line-spacing",
              "above 0 and at most 10", "at least -1 and at most 10", "1.2"})
            QVERIFY2(help.contains(str(part)), part);
    }

    void limits_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QJsonValue>("value");
        QTest::addColumn<QString>("expected"); // a code, or empty if accepted
        const double tiny = std::numeric_limits<double>::denorm_min();
        const double most = std::nextafter(10.0, 11.0);
        const auto row = [](const char* label, const char* name, const QJsonValue& value,
                            const char* expected) {
            QTest::newRow(label) << str(name) << value << str(expected);
        };
        row("letters -1", "letter_spacing", -1, "");
        row("letters below -1", "letter_spacing", std::nextafter(-1.0, -2.0), "out_of_range");
        row("letters 10", "letter_spacing", 10, "");
        row("letters above 10", "letter_spacing", most, "out_of_range");
        row("letters nan", "letter_spacing", std::nan(""), "wrong_type");
        row("letters inf", "letter_spacing", HUGE_VAL, "wrong_type");
        row("letters text", "letter_spacing", str("0.5"), "wrong_type");
        row("letters null", "letter_spacing", QJsonValue::Null, "wrong_type");
        row("lines least", "line_spacing", tiny, "");
        row("lines 0", "line_spacing", 0, "out_of_range");
        row("lines -0", "line_spacing", -0.0, "out_of_range");
        row("lines negative", "line_spacing", -tiny, "out_of_range");
        row("lines 10", "line_spacing", 10, "");
        row("lines above 10", "line_spacing", most, "out_of_range");
        row("lines nan", "line_spacing", std::nan(""), "wrong_type");
        row("lines -inf", "line_spacing", -HUGE_VAL, "wrong_type");
        row("lines bool", "line_spacing", true, "wrong_type");
        row("lines null", "line_spacing", QJsonValue::Null, "wrong_type");
        row("align capital", "align", str("Left"), "invalid_choice");
        row("align space", "align", str("left "), "invalid_choice");
        row("align British", "align", str("centre"), "invalid_choice");
        row("align empty", "align", str(""), "invalid_choice");
        row("align number", "align", 0, "wrong_type");
        row("align null", "align", QJsonValue::Null, "wrong_type");
        row("align list", "align", QJsonArray{str("left")}, "wrong_type");
        row("other spelling", "letterSpacing", 1, "unknown_argument");
    }
    void limits() {
        QFETCH(const QString, name);
        QFETCH(const QJsonValue, value);
        QFETCH(const QString, expected);
        Session session(registry(), test::emptyProject());
        const ProjectPtr before = session.version();
        const int asked = outlined;
        const auto reply = run(session, "draw.text", textArgs({{name, value}}));
        if (expected.isEmpty()) {
            QVERIFY(reply);
            return;
        }
        QVERIFY(!reply);
        QCOMPARE(reply.error().code, expected);
        QCOMPARE(reply.error().argument, name);
        QCOMPARE(session.version(), before);
        QCOMPARE(outlined, asked);
    }

    void anchorOfEveryLine_data() {
        QTest::addColumn<QString>("align");
        QTest::addColumn<double>("spacing");
        QTest::addColumn<double>("a"); // left ends of the letters A, C and D, each 6 wide
        QTest::addColumn<double>("c");
        QTest::addColumn<double>("d");
        // ABC covers 3 * 6 + 2 * 5 = 28.
        QTest::newRow("left") << str("left") << 0.5 << 100.0 << 122.0 << 100.0;
        QTest::newRow("center") << str("center") << 0.5 << 86.0 << 108.0 << 97.0;
        QTest::newRow("right") << str("right") << 0.5 << 72.0 << 94.0 << 94.0;
        // Each letter starts 4 before the one before it, and ABC covers 6 + 2 * 4 = 14.
        QTest::newRow("left, backwards") << str("left") << -1.0 << 108.0 << 100.0 << 100.0;
        QTest::newRow("center, backwards") << str("center") << -1.0 << 101.0 << 93.0 << 97.0;
        QTest::newRow("right, backwards") << str("right") << -1.0 << 94.0 << 86.0 << 94.0;
    }
    // draw.text moves the outline to `at` and by nothing else, whatever the alignment.
    void anchorOfEveryLine() {
        QFETCH(const QString, align);
        QFETCH(const double, spacing);
        QFETCH(const double, a);
        QFETCH(const double, c);
        QFETCH(const double, d);
        Session session(registry(), test::emptyProject());
        QVERIFY(run(session, "draw.text",
                    textArgs({{str("align"), align},
                              {str("letter_spacing"), spacing},
                              {str("line_spacing"), 2}})));
        const Path& path = pathOf(session, "v1");
        QCOMPARE(path.contours.size(), std::size_t{4});
        QVERIFY(near(path.contours[0].bounds().min, {a, 50}));
        QVERIFY(near(path.contours[2].bounds().min, {c, 50}));
        QVERIFY(near(path.contours[3].bounds().min, {d, 30}));
        QCOMPARE(path.matrix, Transform{});
        QCOMPARE(textOf(session, "v1").x, 100.0);
        QCOMPARE(textOf(session, "v1").y, 50.0);
    }

    void transformsKeepTheParameters_data() {
        QTest::addColumn<QString>("command");
        QTest::addColumn<QJsonObject>("args");
        const QJsonArray about{3, 4};
        const auto row = [](const char* label, const char* command, const QJsonObject& args) {
            QTest::newRow(label) << str(command) << args;
        };
        row("move", "transform.move", {{str("by"), QJsonArray{-7, 9}}});
        row("rotate", "transform.rotate", {{str("angle"), 33}, {str("about"), about}});
        row("scale", "transform.scale", {{str("x"), 2}, {str("about"), about}});
        row("stretch", "transform.scale", {{str("x"), 0.5}, {str("y"), 3}, {str("about"), about}});
        row("mirror", "transform.mirror", {{str("angle"), 90}, {str("about"), about}});
        row("skew", "transform.skew", {{str("x"), 20}, {str("about"), about}});
        row("copy", "arrange.copy", {{str("by"), QJsonArray{5, 5}}});
        row("array", "transform.array",
            {{str("kind"), str("grid")}, {str("columns"), 2}, {str("spacing"), QJsonArray{50, 0}}});
    }
    void transformsKeepTheParameters() {
        QFETCH(const QString, command);
        QFETCH(const QJsonObject, args);
        for (const char* align : {"left", "center", "right"}) {
            Session session(registry(), test::emptyProject());
            QVERIFY(run(session, "draw.text",
                        textArgs({{str("align"), str(align)},
                                  {str("letter_spacing"), -0.25},
                                  {str("line_spacing"), 0.8}})));
            const Project drawn = session.project();
            const TextShape shape = textOf(session, "v1");
            QCOMPARE(alignName(shape.align), str(align));
            QCOMPARE(shape.letterSpacing, -0.25);
            QCOMPARE(shape.lineSpacing, 0.8);
            QJsonObject all = args;
            all.insert(str("objects"), str("v1"));
            const auto reply = session.run(command, all, Author::Mcp);
            QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message));
            for (const Id& id : test::objectIds(session.project())) {
                const Path& path = pathOf(session, qPrintable(id));
                QCOMPARE(std::get<TextShape>(path.live), shape);
                QVERIFY(outlineFollowsParameters(path));
            }
            QVERIFY(run(session, "project.undo"));
            Project undone = session.project();
            QVERIFY(sameOwnData(*findObject(undone, str("v1"))->object,
                                *findObject(drawn, str("v1"))->object));
            QCOMPARE(test::objectIds(undone).size(), std::size_t{1});
        }
    }

    // Two texts that differ in one of the fields alone are different objects, or undo,
    // the view and the journal would miss the change.
    void eachFieldCounts() {
        const auto object = [](const TextShape& shape) {
            Object made = *test::square(str("v1"), 0, 0);
            std::get<Path>(made.content).live = shape;
            return made;
        };
        TextShape align, letters, lines;
        align.align = TextAlign::Right;
        letters.letterSpacing = 0.1;
        lines.lineSpacing = 1.3;
        QVERIFY(sameOwnData(object({}), object({})));
        for (const TextShape& changed : {align, letters, lines})
            QVERIFY(!sameOwnData(object({}), object(changed)));
    }

    void queriesShowTheFormatsMembers() {
        Session session(registry(), test::emptyProject());
        QVERIFY(run(session, "draw.text",
                    textArgs({{str("align"), str("center")},
                              {str("letter_spacing"), -0.0},
                              {str("line_spacing"), 1.25}})));
        const auto shown = [&] {
            const auto reply = run(session, "query.list", {{str("objects"), str("v1")}});
            return reply.value()
                .value.value(str("objects"))
                .toArray()
                .at(0)
                .toObject()
                .value(str("shape"))
                .toObject();
        };
        const QJsonObject shape = shown();
        QStringList members = shape.keys();
        members.sort();
        QCOMPARE(members, str("align em family italic letter_spacing line_spacing matrix style "
                              "text weight x y")
                              .split(u' '));
        const QByteArray json = QJsonDocument(shape).toJson(QJsonDocument::Compact);
        QVERIFY(json.contains("\"align\":\"center\""));
        QVERIFY(json.contains("\"letter_spacing\":0,")); // never -0
        QVERIFY(json.contains("\"line_spacing\":1.25,"));

        QVERIFY(run(session, "arrange.convert-to-path", {{str("objects"), str("v1")}}));
        QVERIFY(shown().isEmpty());
    }

    // As typed on the command line, in both locales.
    void typedNumbers() {
        const auto half = valueFromText(field("letter_spacing"), str("-0.5"));
        QVERIFY(half);
        QCOMPARE(half.value(), QJsonValue(-0.5));
        QVERIFY(!valueFromText(field("line_spacing"), str("1,2")));
        QVERIFY(!valueFromText(field("line_spacing"), str("nan")));
    }

    void dryRunBatchAndRefusedStep() {
        Session session(registry(), test::emptyProject());
        const ProjectPtr before = session.version();
        QVERIFY(run(session, "draw.text",
                    textArgs({{str("align"), str("right")}, {str("dry_run"), true}})));
        QCOMPARE(session.version(), before);
        const auto step = [](const QJsonObject& args) {
            return QJsonObject{{str("name"), str("draw.text")}, {str("args"), args}};
        };
        const auto refused =
            run(session, "project.batch",
                {{str("steps"),
                  QJsonArray{step(textArgs()), step(textArgs({{str("line_spacing"), 11}}))}}});
        QVERIFY(!refused);
        QCOMPARE(refused.error().code, str("out_of_range"));
        QCOMPARE(refused.error().argument, str("line_spacing"));
        QCOMPARE(refused.error().step, std::optional<int>(1));
        QCOMPARE(session.version(), before);
    }
};

HOBEL_TEST_MAIN(ReviewTextAlign)
#include "review_text_align.moc"
