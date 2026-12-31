// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/compare.h"
#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "support/rounding.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <cmath>
#include <functional>

using namespace hobel;
using namespace hobel::doc;
using geom::Contour;
using geom::Transform;
using geom::Vec2;
using hobel::test::layer;
using hobel::test::sheet;
using hobel::test::square;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

template <typename T> QString code(const Result<T>& result) {
    return result ? QStringLiteral("accepted") : result.error().code;
}

// Stands in for the fonts. Only the family "Fake" exists, with the styles "",
// "Regular" and "Bold". Every letter is a box 0.5 em wide and 0.7 em high, one per
// 0.6 em along the line; a space has no box, and "?" is a letter the font lacks.
struct FakeFonts {
    int calls = 0;
    TextShape last;

    Result<std::vector<Contour>> operator()(const TextShape& shape,
                                            const std::function<bool()>& = {}) {
        ++calls;
        last = shape;
        if (shape.family != u"Fake")
            return Error{str("font_not_found"), str("No font Fake."), str("Fonts: Fake."),
                         str("family")};
        if (!(shape.style.isEmpty() || shape.style == u"Regular" || shape.style == u"Bold"))
            return Error{str("font_not_found"), str("No such style."), {}, str("style")};
        std::vector<Contour> contours;
        int line = 0;
        int column = 0;
        for (const QChar c : shape.text) {
            if (c == u'\n') {
                ++line;
                column = 0;
                continue;
            }
            if (c == u'?')
                return Error{str("letters_missing"), str("Fake has no ?."), {}, str("text")};
            if (c != u' ')
                contours.push_back(
                    *geom::rectangleOutline({0.6 * shape.em * column, -1.2 * shape.em * line},
                                            0.5 * shape.em, 0.7 * shape.em, 0.0));
            ++column;
        }
        return contours;
    }
};

FakeFonts& fonts() {
    static FakeFonts f;
    return f;
}

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        auto added = addStructureCommands(made);
        if (added)
            added = addDrawCommands(made);
        if (added)
            added = addTransformCommands(made);
        if (added)
            added = addArrangeCommands(made);
        if (added)
            added = addTextCommands(
                made, [](const TextShape& shape, const auto&) { return fonts()(shape); });
        if (added)
            added = addQueryCommands(made);
        if (!added)
            qFatal("The commands do not follow the registry rules: %s",
                   qPrintable(added.error().message));
        return made;
    }();
    return r;
}

// s1 with l1 holding v1 and l2 (locked); s2 with l3 holding v2.
Project sample() {
    Project p;
    p.name = str("Sample");
    p.defaultSize = {600.0, 400.0};
    p.next = {3, 4, 3};
    auto l2 = std::make_shared<Layer>(*layer(str("l2"), str("Locked"), {}));
    l2->locked = true;
    p.sheets.push_back(sheet(str("s1"), str("Front"),
                             {layer(str("l1"), str("Cut"), {square(str("v1"), 0, 0)}), l2}));
    p.sheets.push_back(
        sheet(str("s2"), str("Back"), {layer(str("l3"), str("Cut"), {square(str("v2"), 0, 0)})}));
    return p;
}

QJsonArray xy(double x, double y) {
    return QJsonArray{x, y};
}

struct Run {
    Session& session;
    Result<Reply> operator()(const char* name, const QJsonObject& args = {}) const {
        auto reply = session.run(str(name), args, Author::Mcp);
        if (reply) {
            const QString unsound = problems(session.project()).join(u'\n');
            QTest::qVerify(unsound.isEmpty(), "problems() is empty", qPrintable(unsound), __FILE__,
                           __LINE__);
        }
        return reply;
    }
};

const Path& pathOf(const Session& session, const char* id) {
    return std::get<Path>(findObject(session.project(), str(id))->object->content);
}

QStringList onLayer(const Session& session, const char* layerId) {
    QStringList ids;
    for (const ObjectPtr& o : findLayer(session.project(), str(layerId))->layer->objects)
        ids << o->id;
    return ids;
}

QStringList list(const char* text) {
    return str(text).split(u' ', Qt::SkipEmptyParts);
}

QJsonObject textArgs(const char* on, const QString& text, QJsonObject more = {}) {
    QJsonObject args{{str("on"), str(on)},
                     {str("text"), text},
                     {str("family"), str("Fake")},
                     {str("em"), 10},
                     {str("at"), xy(100, 50)}};
    for (auto it = more.begin(); it != more.end(); ++it)
        args.insert(it.key(), it.value());
    return args;
}

} // namespace

class TestDocText : public QObject {
    Q_OBJECT

private slots:
    void declarations() {
        const Command* text = registry().find(str("draw.text"));
        QVERIFY(text);
        QCOMPARE(text->effect, Command::Effect::Modifies);
        QCOMPARE(text->arguments.front().name, str("on"));
        QCOMPARE(text->results.front().name, str("id"));
        QVERIFY(!text->details.isEmpty());

        Registry plain;
        QVERIFY(addDrawCommands(plain));
        QVERIFY(!plain.find(str("draw.text")));
        QCOMPARE(code(addTextCommands(plain, {})), str("internal_error"));
        QVERIFY(!plain.find(str("draw.text")));
        QVERIFY(addTextCommands(plain, FakeFonts{}));
        QVERIFY(!addTextCommands(plain, FakeFonts{}));
    }

    void placesTheOutlineAtItsAnchor() {
        Session session(registry(), sample());
        const Run run{session};
        const auto reply = run(
            "draw.text",
            textArgs("l1", str("AB\nC D"),
                     {{str("style"), str("Bold")}, {str("weight"), 700}, {str("italic"), true}}));
        QVERIFY(reply);
        QCOMPARE(reply.value().value.value(str("id")).toString(), str("v3"));
        QCOMPARE(onLayer(session, "l1"), list("v1 v3"));

        const TextShape expected{str("AB\nC D"),  str("Fake"), str("Bold"), 700,   true, 10.0,
                                 TextAlign::Left, 0.0,         1.2,         100.0, 50.0};
        QCOMPARE(fonts().last, expected);
        const Path& path = pathOf(session, "v3");
        QVERIFY(std::get<TextShape>(path.live) == expected);
        QCOMPARE(path.matrix, Transform{});
        QVERIFY(path.unknownParams.empty());
        // The outline is the font's, moved so that its origin is on the anchor.
        const std::vector<Vec2> lowerLeft = {{100, 50}, {106, 50}, {100, 38}, {112, 38}};
        QCOMPARE(path.contours.size(), lowerLeft.size());
        for (std::size_t i = 0; i < lowerLeft.size(); ++i) {
            const geom::Bounds box = path.contours[i].bounds();
            QVERIFY(geom::isSame(box.min, lowerLeft[i]));
            QVERIFY(geom::isSame(box.max, lowerLeft[i] + Vec2{5, 7}));
        }
    }

    void defaultsAndSheets() {
        Session session(registry(), sample());
        const Run run{session};
        QVERIFY(run("draw.text", textArgs("s2", str("A"))));
        QCOMPARE(onLayer(session, "l3"), list("v2 v3"));
        const TextShape& shape = std::get<TextShape>(pathOf(session, "v3").live);
        QCOMPARE(shape.style, QString());
        QCOMPARE(shape.weight, 400);
        QCOMPARE(shape.italic, false);
        QCOMPARE(shape.align, TextAlign::Left);
        QCOMPARE(shape.letterSpacing, 0.0);
        QCOMPARE(shape.lineSpacing, 1.2);
    }

    void alignmentAndSpacing_data() {
        QTest::addColumn<QString>("align");
        QTest::addColumn<int>("stored");
        QTest::addColumn<double>("letters");
        QTest::addColumn<double>("lines");
        QTest::newRow("left") << str("left") << int(TextAlign::Left) << 0.25 << 1.5;
        QTest::newRow("center") << str("center") << int(TextAlign::Center) << -1.0 << 0.001;
        QTest::newRow("right") << str("right") << int(TextAlign::Right) << 10.0 << 10.0;
    }
    // The outliner gets them, the object keeps them and query.get shows them.
    void alignmentAndSpacing() {
        QFETCH(const QString, align);
        QFETCH(const int, stored);
        QFETCH(const double, letters);
        QFETCH(const double, lines);
        Session session(registry(), sample());
        const Run run{session};
        QVERIFY(run("draw.text", textArgs("l1", str("A\nB"),
                                          {{str("align"), align},
                                           {str("letter_spacing"), letters},
                                           {str("line_spacing"), lines}})));
        const auto& shape = std::get<TextShape>(pathOf(session, "v3").live);
        QCOMPARE(int(shape.align), stored);
        QCOMPARE(shape.letterSpacing, letters);
        QCOMPARE(shape.lineSpacing, lines);
        QCOMPARE(fonts().last, shape);
        QCOMPARE(shape.x, 100.0); // the anchor, whatever the alignment
        QCOMPARE(alignName(shape.align), align);
        QCOMPARE(alignNamed(align), shape.align);

        const auto shown = run("query.get", {{str("object"), str("v3")}});
        QVERIFY2(shown, shown ? "" : qPrintable(shown.error().message));
        const QJsonObject json =
            shown.value().value.value(str("object")).toObject().value(str("shape")).toObject();
        QCOMPARE(json.value(str("align")), QJsonValue(align));
        QCOMPARE(json.value(str("letter_spacing")), QJsonValue(letters));
        QCOMPARE(json.value(str("line_spacing")), QJsonValue(lines));
    }

    void alignNames() {
        for (const char* other : {"", "Left", "centre", "justify"})
            QVERIFY(!alignNamed(str(other)));
    }

    void refusedCallsChangeNothing() {
        Session session(registry(), sample());
        const Run run{session};
        const Project before = session.project();
        const QString tooLong(10001, u'A');
        const QString loneSurrogate = QString(QChar(0xD800)) + u'A';
        const std::vector<std::pair<QJsonObject, const char*>> refused = {
            // A locked or missing layer comes first, before the font is asked.
            {textArgs("l2", str("?"), {{str("family"), str("Missing")}}), "locked@on"},
            {textArgs("l9", str("A")), "not_found@on"},
            {textArgs("l1", str("A"), {{str("family"), str("Missing")}}), "font_not_found@family"},
            {textArgs("l1", str("A"), {{str("style"), str("Light")}}), "font_not_found@style"},
            {textArgs("l1", str("A?")), "letters_missing@text"},
            {textArgs("l1", QString()), "degenerate@text"},
            {textArgs("l1", str("  \n ")), "degenerate@text"},
            {textArgs("l1", str("A\r\nB")), "invalid_format@text"},
            {textArgs("l1", str("A") + QChar(u'\0')), "invalid_format@text"},
            {textArgs("l1", loneSurrogate), "invalid_format@text"},
            {textArgs("l1", tooLong), "out_of_range@text"},
            {textArgs("l1", str("A"), {{str("family"), QString()}}), "invalid_format@family"},
            {textArgs("l1", str("A"), {{str("style"), QString(QChar(u'\0'))}}),
             "invalid_format@style"},
            {textArgs("l1", str("A"), {{str("at"), xy(2e9, 0)}}), "out_of_range@at"},
            {textArgs("l1", str("A"), {{str("at"), xy(1e9 - 1, 0)}}), "out_of_range@em"},
            {textArgs("l1", str("A"), {{str("em"), 0}}), "out_of_range@em"},
            {textArgs("l1", str("A"), {{str("weight"), 1001}}), "out_of_range@weight"},
            {textArgs("l1", str("A"), {{str("align"), str("justify")}}), "invalid_choice@align"},
            {textArgs("l1", str("A"), {{str("letter_spacing"), -1.01}}),
             "out_of_range@letter_spacing"},
            {textArgs("l1", str("A"), {{str("letter_spacing"), 10.01}}),
             "out_of_range@letter_spacing"},
            {textArgs("l1", str("A"), {{str("line_spacing"), 0}}), "out_of_range@line_spacing"},
            {textArgs("l1", str("A"), {{str("line_spacing"), 10.01}}), "out_of_range@line_spacing"},
        };
        for (const auto& [args, expected] : refused) {
            const auto reply = run("draw.text", args);
            const QString got = reply ? code(reply) : code(reply) + u'@' + reply.error().argument;
            QCOMPARE(got, str(expected));
            QVERIFY(sameContent(session.project(), before));
        }
        QJsonObject noFamily = textArgs("l1", str("A"));
        noFamily.remove(str("family"));
        QCOMPARE(code(run("draw.text", noFamily)), str("missing_argument"));
        QVERIFY(session.history().versions.size() == 1);

        // The font's own refusal reaches the caller unchanged.
        const auto missing =
            run("draw.text", textArgs("l1", str("A"), {{str("family"), str("Missing")}}));
        QCOMPARE(missing.error(), (Error{str("font_not_found"), str("No font Fake."),
                                         str("Fonts: Fake."), str("family")}));
        // No refusal used up an id.
        QCOMPARE(run("draw.text", textArgs("l1", str("A"))).value().value.value(str("id")),
                 QJsonValue(str("v3")));
    }

    // From B's review: a valid outline that rounds to a single point at (2^29, 2^29).
    // Within the stored range doubles are finer than kSamePoint, so only an outline
    // that is a point by that tolerance anyway can round to one, and it is refused at
    // the origin too. The fake letters are 0.7 em high.
    // From B's re-review: only a collapse is refused, as for the other draw
    // commands. A text of em 2^-26 is intact at the origin, but at 2^29, where
    // doubles are 2^-23 apart, its pieces end where they start.
    void collapsedOutlineIsRefused() {
        if (!hobel::test::roundsToNearest())
            QSKIP("About what is lost by rounding to the nearest number.");
        Session session(registry(), sample());
        const Run run{session};
        const double far = std::ldexp(1.0, 29);
        const auto tiny = [&](double at, double em) {
            return run("draw.text",
                       textArgs("l1", str("A"), {{str("em"), em}, {str("at"), xy(at, at)}}));
        };
        const auto near = tiny(0.0, std::ldexp(1.0, -26));
        QVERIFY(near);
        QCOMPARE(near.value().value.value(str("id")), QJsonValue(str("v3")));
        const ProjectPtr before = session.version();
        const auto refused = tiny(far, std::ldexp(1.0, -26));
        QCOMPARE(code(refused), str("degenerate"));
        QCOMPARE(refused.error().argument, str("em"));
        QCOMPARE(session.version(), before);
        const auto small = tiny(far, 2e-6);
        QVERIFY(small);
        QCOMPARE(small.value().value.value(str("id")), QJsonValue(str("v4")));
        for (const char* id : {"v3", "v4"})
            for (const geom::Contour& contour : pathOf(session, id).contours)
                for (const geom::Segment& segment : contour.segments())
                    QVERIFY(segment.length() > 0.0);
    }

    // The limit counts characters, not UTF-16 units: a letter outside the BMP is one.
    void limitCountsCodePoints() {
        Session session(registry(), sample());
        const Run run{session};
        const char32_t face = 0x1F600;
        QString justEnough;
        for (int i = 0; i < 10000; ++i)
            justEnough += QString::fromUcs4(&face, 1);
        QCOMPARE(justEnough.size(), 20000);
        QVERIFY(run("draw.text", textArgs("l1", justEnough)));
        const auto tooMany = run("draw.text", textArgs("l1", justEnough + u'A'));
        QCOMPARE(code(tooMany), str("out_of_range"));
    }

    void fontIsNotAskedForRefusedArguments() {
        Session session(registry(), sample());
        const Run run{session};
        const int before = fonts().calls;
        QVERIFY(!run("draw.text", textArgs("l2", str("A"))));
        QVERIFY(!run("draw.text", textArgs("l1", str("A\rB"))));
        QVERIFY(!run("draw.text", textArgs("l1", str("A"), {{str("at"), xy(0, 2e9)}})));
        QCOMPARE(fonts().calls, before);
        QVERIFY(run("draw.text", textArgs("l1", str("A"))));
        QCOMPARE(fonts().calls, before + 1);
    }

    void dryRunUndoAndBatch() {
        Session session(registry(), sample());
        const Run run{session};
        const Project before = session.project();
        QJsonObject dry = textArgs("l1", str("A"));
        dry.insert(str("dry_run"), true);
        QVERIFY(run("draw.text", dry));
        QVERIFY(sameContent(session.project(), before));

        // Moving the text keeps its parameters and puts the move into its matrix.
        const auto batch =
            run("project.batch",
                {{str("steps"),
                  QJsonArray{QJsonObject{{str("name"), str("draw.text")},
                                         {str("args"), textArgs("l1", str("AB"))}},
                             QJsonObject{{str("name"), str("transform.move")},
                                         {str("args"), QJsonObject{{str("objects"), str("v3")},
                                                                   {str("by"), xy(-100, 0)}}}}}}});
        QVERIFY(batch);
        const Path& moved = pathOf(session, "v3");
        QCOMPARE(moved.matrix, Transform::translation({-100, 0}));
        QCOMPARE(std::get<TextShape>(moved.live).x, 100.0);
        QCOMPARE(moved.contours.front().bounds().min, (Vec2{0, 50}));
        QCOMPARE(session.history().versions.size(), std::size_t{2});
        const Project after = session.project();

        QVERIFY(run("project.undo"));
        Project restored = before;
        restored.next = session.project().next;
        QVERIFY(sameContent(session.project(), restored));
        QVERIFY(run("project.redo"));
        QVERIFY(sameContent(session.project(), after));

        QVERIFY(run("arrange.convert-to-path", {{str("objects"), str("v3")}}));
        QVERIFY(std::holds_alternative<std::monostate>(pathOf(session, "v3").live));
        QCOMPARE(pathOf(session, "v3").contours.size(), std::size_t{2});
    }
};

HOBEL_TEST_MAIN(TestDocText)
#include "tst_doc_text.moc"
