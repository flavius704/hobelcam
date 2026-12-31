// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "support/rounding.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <cmath>
#include <functional>

using namespace hobel;
using namespace hobel::doc;
using geom::Contour;
using geom::Vec2;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

template <typename T> QString code(const Result<T>& result) {
    return result ? QStringLiteral("accepted") : result.error().code;
}

// Only the family "Fake" exists, and only until isGone. A letter is a box 0.5 em wide, one per
// 0.6 em; a space has none. Each line is lineSpacing * em below the one before.
bool isGone = false;
Result<std::vector<Contour>> letters(const TextShape& shape, const std::function<bool()>&) {
    if (isGone || shape.family != u"Fake")
        return Error{str("font_not_found"), str("No such font."), str("Fonts: none."),
                     str("family")};
    std::vector<Contour> contours;
    const QStringList lines = shape.text.split(u'\n');
    for (qsizetype line = 0; line < lines.size(); ++line)
        for (qsizetype i = 0; i < lines[line].size(); ++i)
            if (lines[line][i] != u' ')
                contours.push_back(
                    *geom::rectangleOutline({(0.6 + shape.letterSpacing) * shape.em * double(i),
                                             -shape.lineSpacing * shape.em * double(line)},
                                            0.5 * shape.em, 0.001 * shape.weight * shape.em, 0.0));
    return contours;
}

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        auto added = addStructureCommands(made);
        if (added)
            added = addDrawCommands(made);
        if (added)
            added = addShapeCommands(made);
        if (added)
            added = addTransformCommands(made);
        if (added)
            added = addArrangeCommands(made);
        if (added)
            added = addTextCommands(made, letters);
        if (!added)
            qFatal("The commands do not follow the registry rules: %s",
                   qPrintable(added.error().message));
        return made;
    }();
    return r;
}

// {"width":30} written as "width 30"; a word that is no number is a text.
QJsonObject args(const char* text) {
    QJsonObject made;
    const QStringList words = str(text).split(u' ', Qt::SkipEmptyParts);
    for (qsizetype i = 0; i + 1 < words.size(); i += 2) {
        bool isNumber = false;
        const double number = words[i + 1].toDouble(&isNumber);
        const QStringList pair = words[i + 1].split(u',');
        if (isNumber)
            made[words[i]] = number;
        else if (pair.size() == 2)
            made[words[i]] = QJsonArray{pair[0].toDouble(), pair[1].toDouble()};
        else if (words[i + 1] == u"true" || words[i + 1] == u"false")
            made[words[i]] = words[i + 1] == u"true";
        else
            made[words[i]] = words[i + 1];
    }
    return made;
}

struct Drawing {
    Session session{registry(), test::emptyProject()};
    std::optional<Error> error;

    QString run(const char* name, const QJsonObject& given) {
        const auto reply = session.run(str(name), given, Author::Mcp);
        error = reply ? std::nullopt : std::optional(reply.error());
        const QString unsound = problems(session.project()).join(u'\n');
        return !unsound.isEmpty() ? unsound : code(reply);
    }
    QString run(const char* name, const char* given) { return run(name, args(given)); }
    QString draw(const char* name, const char* given) {
        QJsonObject all = args(given);
        all[str("on")] = str("l1");
        return run(name, all);
    }
    QString change(const char* name, const char* given, const char* object = "v1") {
        QJsonObject all = args(given);
        all[str("object")] = str(object);
        return run(name, all);
    }
    const Path& path(const char* id = "v1") const {
        return std::get<Path>(findObject(session.project(), str(id))->object->content);
    }
    std::size_t versions() const { return session.history().versions.size(); }
};

// Where they differ, or nothing.
QString difference(const std::vector<Contour>& a, const std::vector<Contour>& b) {
    if (a.size() != b.size())
        return QStringLiteral("%1 and %2 contours").arg(a.size()).arg(b.size());
    for (std::size_t c = 0; c < a.size(); ++c) {
        const auto& one = a[c].segments();
        const auto& other = b[c].segments();
        if (one.size() != other.size() || a[c].closed() != b[c].closed())
            return QStringLiteral("%1 and %2 segments").arg(one.size()).arg(other.size());
        for (std::size_t s = 0; s < one.size(); ++s)
            for (const double t : {0.0, 0.3, 0.5, 1.0})
                if (geom::distance(one[s].pointAt(t), other[s].pointAt(t)) > 1e-6)
                    return QStringLiteral("segment %1 at %2").arg(s).arg(t);
    }
    return {};
}

} // namespace

class TestShapeNumbers : public QObject {
    Q_OBJECT

private slots:
    void init() { isGone = false; }

    void declarations() {
        QStringList names;
        for (const Command* c : registry().all()) {
            if (!c->name.startsWith(str("shape.")))
                continue;
            names << c->name;
            QCOMPARE(declarationProblems(*c), QStringList());
            QVERIFY(canBeStep(*c));
            QCOMPARE(c->effect, Command::Effect::Modifies);
            QVERIFY(c->arguments.front().required);
            // Anything else left out has to stay as it is, so nothing may have a default.
            for (std::size_t i = 1; i < c->arguments.size(); ++i) {
                QVERIFY(!c->arguments[i].required);
                QVERIFY(c->arguments[i].defaultValue.isUndefined());
            }
        }
        QCOMPARE(names.join(u' '),
                 str("shape.ellipse shape.polygon shape.rectangle shape.star shape.text"));
    }

    // Drawing with the new numbers and moving that about gives the same as changing the numbers
    // of what was moved about.
    void sameAsDrawnSo_data() {
        QTest::addColumn<QString>("draw");
        QTest::addColumn<QString>("place");
        QTest::addColumn<QString>("before");
        QTest::addColumn<QString>("change");
        QTest::addColumn<QString>("given");
        QTest::addColumn<QString>("after");
        const auto row = [](const char* name, const char* draw, const char* place,
                            const char* before, const char* change, const char* given,
                            const char* after) {
            QTest::newRow(name) << str(draw) << str(place) << str(before) << str(change)
                                << str(given) << str(after);
        };
        const char* const corner = "corner 10,20";
        const char* const centre = "centre 10,20";
        row("width", "draw.rectangle", corner, "size 30,40 radius 5", "shape.rectangle", "width 55",
            "size 55,40 radius 5");
        row("height", "draw.rectangle", corner, "size 30,40 radius 5", "shape.rectangle",
            "height 11", "size 30,11 radius 5");
        row("corners", "draw.rectangle", corner, "size 30,40", "shape.rectangle", "radius 15",
            "size 30,40 radius 15");
        row("square corners", "draw.rectangle", corner, "size 30,40 radius 5", "shape.rectangle",
            "radius 0", "size 30,40");
        row("all of a rectangle", "draw.rectangle", corner, "size 30,40 radius 15",
            "shape.rectangle", "width 8 height 9 radius 4", "size 8,9 radius 4");
        row("rx", "draw.ellipse", centre, "radii 30,40", "shape.ellipse", "rx 10", "radii 10,40");
        row("ry", "draw.ellipse", centre, "radii 30,40", "shape.ellipse", "ry 10", "radii 30,10");
        row("circle", "draw.circle", centre, "radius 30", "shape.ellipse", "rx 12 ry 12",
            "radius 12");
        row("circle to ellipse", "draw.ellipse", centre, "radii 30,30", "shape.ellipse", "rx 12",
            "radii 12,30");
        row("polygon", "draw.polygon", centre, "radius 30 vertices 5 angle 90", "shape.polygon",
            "radius 20", "radius 20 vertices 5 angle 90");
        row("vertices", "draw.polygon", centre, "radius 30 vertices 5 angle 90", "shape.polygon",
            "vertices 8", "radius 30 vertices 8 angle 90");
        row("polygon's angle", "draw.polygon", centre, "radius 30 vertices 5 angle 90",
            "shape.polygon", "angle 0", "radius 30 vertices 5 angle 0");
        row("outer", "draw.star", centre, "outer 30 inner 12 tips 5 angle 90", "shape.star",
            "outer 40", "outer 40 inner 12 tips 5 angle 90");
        row("inner", "draw.star", centre, "outer 30 inner 12 tips 5 angle 90", "shape.star",
            "inner 29", "outer 30 inner 29 tips 5 angle 90");
        row("tips", "draw.star", centre, "outer 30 inner 12 tips 5 angle 90", "shape.star",
            "tips 3", "outer 30 inner 12 tips 3 angle 90");
        row("star's angle", "draw.star", centre, "outer 30 inner 12 tips 5 angle 90", "shape.star",
            "angle -45", "outer 30 inner 12 tips 5 angle -45");
        const char* const at = "family Fake at 10,20";
        row("text", "draw.text", at, "text AB em 10", "shape.text", "text XYZ", "text XYZ em 10");
        row("em", "draw.text", at, "text AB em 10", "shape.text", "em 25", "text AB em 25");
        row("weight", "draw.text", at, "text AB em 10", "shape.text", "weight 700",
            "text AB em 10 weight 700");
        row("spacing", "draw.text", at, "text AB em 10", "shape.text", "letter_spacing 0.5",
            "text AB em 10 letter_spacing 0.5");
        row("the rest of a text", "draw.text", at, "text AB em 10", "shape.text",
            "italic true align right line_spacing 2 style Bold",
            "text AB em 10 italic true align right line_spacing 2 style Bold");
    }
    void sameAsDrawnSo() {
        QFETCH(QString, draw);
        QFETCH(QString, place);
        QFETCH(QString, before);
        QFETCH(QString, change);
        QFETCH(QString, given);
        QFETCH(QString, after);
        using Step = std::pair<const char*, const char*>;
        const std::vector<std::vector<Step>> ways = {
            {},
            {{"transform.move", "by 100,-7"}},
            {{"transform.rotate", "angle 30 about 0,0"}},
            {{"transform.mirror", "angle 90 about 5,5"}},
            {{"transform.scale", "x 2 y 0.5 about 0,0"},
             {"transform.rotate", "angle 20 about 0,0"}},
            {{"transform.rotate", "angle 20 about 0,0"},
             {"transform.skew", "x 25 about 0,0"},
             {"transform.mirror", "angle 10 about 5,5"}},
        };
        for (const auto& way : ways) {
            const auto made = [&](Drawing& d, const QString& numbers) {
                QString said = d.draw(qPrintable(draw), qPrintable(place + u' ' + numbers));
                for (const auto& [name, how] : way) {
                    QJsonObject all = args(how);
                    all[str("objects")] = str("v1");
                    if (said == u"accepted")
                        said = d.run(name, all);
                }
                return said;
            };
            Drawing expected;
            QCOMPARE(made(expected, after), str("accepted"));
            Drawing changed;
            QCOMPARE(made(changed, before), str("accepted"));
            const geom::Transform matrix = changed.path().matrix;
            const std::size_t versions = changed.versions();
            const std::vector<Contour> outline = changed.path().contours;
            QCOMPARE(changed.change(qPrintable(change), qPrintable(given)), str("accepted"));

            QVERIFY(changed.path().live == expected.path().live);
            QCOMPARE(changed.path().matrix, matrix);
            QCOMPARE(difference(changed.path().contours, expected.path().contours), QString());
            QCOMPARE(changed.versions(), versions + 1);
            QVERIFY(changed.session.run(str("project.undo"), {}, Author::Mcp));
            QVERIFY(changed.path().contours == outline);
        }
    }

    // As in another program or with another version of a font.
    void nothingNewLeavesTheOutline() {
        Drawing d;
        QCOMPARE(d.draw("draw.rectangle", "corner 0,0 size 30,40"), str("accepted"));
        QCOMPARE(d.draw("draw.text", "family Fake at 0,0 text AB em 10"), str("accepted"));
        const auto revision = d.session.revision();
        const std::size_t versions = d.versions();
        QCOMPARE(d.change("shape.rectangle", "width 30 radius 0"), str("accepted"));
        isGone = true;
        QCOMPARE(d.change("shape.text", "em 10", "v2"), str("accepted"));
        QCOMPARE(d.session.revision(), revision);
        QCOMPARE(d.versions(), versions);
    }

    void placeInTheDrawing() {
        Drawing d;
        for (const char* corner :
             {"corner 0,0 size 3,4", "corner 9,0 size 3,4", "corner 20,0 size 3,4"})
            QCOMPARE(d.draw("draw.rectangle", corner), str("accepted"));
        QJsonObject two{{str("objects"), str("v1 v2")}};
        QCOMPARE(d.run("arrange.group", two), str("accepted"));
        const std::vector<Id> order = test::objectIds(d.session.project());
        QCOMPARE(d.change("shape.rectangle", "width 5"), str("accepted"));
        QCOMPARE(test::objectIds(d.session.project()), order);
        QCOMPARE(d.path().contours.front().bounds().max, (Vec2{5, 4}));
        QCOMPARE(d.path("v2").contours.front().bounds().max, (Vec2{12, 4}));
    }

    void weightAndItalicEmptyTheStyle() {
        Drawing d;
        const auto shape = [&] { return std::get<TextShape>(d.path().live); };
        QCOMPARE(d.draw("draw.text", "family Fake at 0,0 text AB em 10 style Bold"),
                 str("accepted"));
        QCOMPARE(d.change("shape.text", "em 12"), str("accepted"));
        QCOMPARE(shape().style, str("Bold"));
        QCOMPARE(d.change("shape.text", "weight 300"), str("accepted"));
        QCOMPARE(shape().style, QString());
        QCOMPARE(shape().weight, 300);
        QCOMPARE(d.change("shape.text", "style Thin italic true"), str("accepted"));
        QCOMPARE(shape().style, str("Thin"));
        QCOMPARE(shape().italic, true);
        QCOMPARE(d.change("shape.text", "italic false"), str("accepted"));
        QCOMPARE(shape().style, QString());
    }

    void refused_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("object");
        QTest::addColumn<QString>("given");
        QTest::addColumn<QString>("expected");
        QTest::addColumn<QString>("argument");
        const auto row = [](const char* tag, const char* name, const char* object,
                            const char* given, const char* expected, const char* argument) {
            QTest::newRow(tag) << str(name) << str(object) << str(given) << str(expected)
                               << str(argument);
        };
        // v1 rectangle 30x40, v2 circle 5, v3 polygon, v4 star 30/12, v5 text, v6 line,
        // v8 group of v7, v9 far out
        row("nothing given", "shape.rectangle", "v1", "", "missing_argument", "width");
        row("nothing given, ellipse", "shape.ellipse", "v2", "", "missing_argument", "rx");
        row("nothing given, text", "shape.text", "v5", "", "missing_argument", "text");
        row("no such", "shape.rectangle", "v99", "width 3", "not_found", "object");
        row("group", "shape.rectangle", "v8", "width 3", "not_a_path", "object");
        row("other", "shape.rectangle", "v2", "width 3", "other_shape", "object");
        row("path", "shape.star", "v6", "outer 3", "other_shape", "object");
        row("text as star", "shape.star", "v5", "outer 3", "other_shape", "object");
        row("star as text", "shape.text", "v4", "em 3", "other_shape", "object");
        row("zero", "shape.rectangle", "v1", "width 0", "out_of_range", "width");
        row("corners", "shape.rectangle", "v1", "radius 15.1", "out_of_range", "radius");
        row("negative corners", "shape.rectangle", "v1", "radius -1", "out_of_range", "radius");
        row("size below corners", "shape.rectangle", "v9", "height 3", "out_of_range", "radius");
        row("ellipse", "shape.ellipse", "v2", "ry -1", "out_of_range", "ry");
        row("vertices", "shape.polygon", "v3", "vertices 2", "out_of_range", "vertices");
        row("most vertices", "shape.polygon", "v3", "vertices 10001", "out_of_range", "vertices");
        row("angle", "shape.polygon", "v3", "angle 361", "out_of_range", "angle");
        row("tips", "shape.star", "v4", "tips 2", "out_of_range", "tips");
        row("inner", "shape.star", "v4", "inner 30", "out_of_range", "inner");
        row("outer", "shape.star", "v4", "outer 12", "out_of_range", "inner");
        row("too far", "shape.rectangle", "v9", "width 1000", "out_of_range", "width");
        if (hobel::test::roundsToNearest())
            row("collapsed", "shape.rectangle", "v9", "width 1e-8 radius 0", "degenerate", "width");
        row("font", "shape.text", "v5", "family Other", "font_not_found", "family");
        row("em", "shape.text", "v5", "em 0", "out_of_range", "em");
        row("weight", "shape.text", "v5", "weight 1001", "out_of_range", "weight");
        row("align", "shape.text", "v5", "align middle", "invalid_choice", "align");
        row("letter spacing", "shape.text", "v5", "letter_spacing -2", "out_of_range",
            "letter_spacing");
        row("line spacing", "shape.text", "v5", "line_spacing 0", "out_of_range", "line_spacing");
    }
    void refused() {
        QFETCH(QString, name);
        QFETCH(QString, object);
        QFETCH(QString, given);
        QFETCH(QString, expected);
        QFETCH(QString, argument);
        Drawing d;
        QCOMPARE(d.draw("draw.rectangle", "corner 0,0 size 30,40"), str("accepted"));
        QCOMPARE(d.draw("draw.circle", "centre 0,0 radius 5"), str("accepted"));
        QCOMPARE(d.draw("draw.polygon", "centre 0,0 radius 5 vertices 5"), str("accepted"));
        QCOMPARE(d.draw("draw.star", "centre 0,0 outer 30 inner 12 tips 5"), str("accepted"));
        QCOMPARE(d.draw("draw.text", "family Fake at 0,0 text AB em 10"), str("accepted"));
        QCOMPARE(d.draw("draw.line", "from 0,0 to 5,5"), str("accepted"));
        QCOMPARE(d.draw("draw.rectangle", "corner 0,0 size 3,4"), str("accepted"));
        QCOMPARE(d.run("arrange.group", "objects v7"), str("accepted"));
        QCOMPARE(d.draw("draw.rectangle", "corner 999999900,0 size 40,40 radius 5"),
                 str("accepted"));
        const Project before = d.session.project();
        QCOMPARE(d.change(qPrintable(name), qPrintable(given), qPrintable(object)), expected);
        QCOMPARE(d.error->argument, argument);
        QVERIFY(sameContent(d.session.project(), before));
    }

    void whatTheRefusalsSay() {
        Drawing d;
        QCOMPARE(d.draw("draw.circle", "centre 0,0 radius 5"), str("accepted"));
        QCOMPARE(d.draw("draw.line", "from 0,0 to 5,5"), str("accepted"));
        QCOMPARE(d.change("shape.star", "tips 5"), str("other_shape"));
        QCOMPARE(d.error->message, str("Object v1 is of the kind \"circle\"."));
        QCOMPARE(d.error->hint, str("Use shape.ellipse."));
        QCOMPARE(d.change("shape.star", "tips 5", "v2"), str("other_shape"));
        QVERIFY(d.error->message.contains(str("ordinary path")));

        QJsonObject blank{{str("object"), str("v3")}, {str("text"), str("  ")}};
        QCOMPARE(d.draw("draw.text", "family Fake at 0,0 text AB em 10"), str("accepted"));
        QCOMPARE(d.run("shape.text", blank), str("degenerate"));
        blank[str("text")] = QString(10001, u'a');
        QCOMPARE(d.run("shape.text", blank), str("out_of_range"));
        blank[str("text")] = str("a\rb");
        QCOMPARE(d.run("shape.text", blank), str("invalid_format"));
        blank[str("text")] = str("a");
        blank[str("style")] = QString(QChar(0xD800));
        QCOMPARE(d.run("shape.text", blank), str("invalid_format"));
        isGone = true;
        QCOMPARE(d.change("shape.text", "em 12", "v3"), str("font_not_found"));
    }

    void lockedLayer() {
        Drawing d;
        QCOMPARE(d.draw("draw.circle", "centre 0,0 radius 5"), str("accepted"));
        QCOMPARE(d.run("layer.lock", "id l1 locked true"), str("accepted"));
        QCOMPARE(d.change("shape.ellipse", "rx 6"), str("locked"));
    }

    void ofANewerVersion() {
        Project project = test::emptyProject();
        const Contour outline = *geom::rectangleOutline({0, 0}, 3, 4, 0);
        const auto object = [&](const char* id, Live live, Members unknown) {
            return std::make_shared<const Object>(
                Object{str(id), Path{{outline}, std::move(live), {}, std::move(unknown)}, {}});
        };
        project.next.object = 3;
        project.sheets = {test::sheet(
            str("s1"), str("One"),
            {test::layer(str("l1"), str("Cut"),
                         {object("v1", RectangleShape{0, 0, 3, 4, 0}, {{str("bulge"), "1"}}),
                          object("v2", UnknownShape{str("gear"), {}, true}, {})})})};
        Session session(registry(), project);
        for (const char* id : {"v1", "v2"}) {
            const auto reply = session.run(
                str("shape.rectangle"), {{str("object"), str(id)}, {str("width"), 5}}, Author::Mcp);
            QCOMPARE(code(reply), str("unknown_kind"));
            QVERIFY(reply.error().hint.contains(str("arrange.convert-to-path")));
        }
    }

    void whatItCarriesStays() {
        Project project = test::emptyProject();
        const Attributes mark{{str("urn:x"), str("mark"), str("1"), str("x")}};
        project.next.object = 2;
        project.sheets = {
            test::sheet(str("s1"), str("One"),
                        {test::layer(str("l1"), str("Cut"),
                                     {std::make_shared<const Object>(
                                         Object{str("v1"),
                                                Path{{*geom::rectangleOutline({0, 0}, 3, 4, 0)},
                                                     RectangleShape{0, 0, 3, 4, 0},
                                                     {},
                                                     {}},
                                                mark})})})};
        Session session(registry(), project);
        QVERIFY(session.run(str("shape.rectangle"), {{str("object"), str("v1")}, {str("width"), 5}},
                            Author::Mcp));
        QVERIFY(findObject(session.project(), str("v1"))->object->unknown == mark);
    }

    // ---- The review

    // Nothing of a batch stays if one step is refused, and a good one is one step to undo.
    void inABatch() {
        Drawing d;
        QCOMPARE(d.draw("draw.rectangle", "corner 0,0 size 30,40 radius 5"), str("accepted"));
        QCOMPARE(d.draw("draw.circle", "centre 0,0 radius 5"), str("accepted"));
        const auto step = [](const char* name, const char* object, const char* given) {
            QJsonObject all = args(given);
            all[str("object")] = str(object);
            return QJsonObject{{str("name"), str(name)}, {str("args"), all}};
        };
        const Project before = d.session.project();
        const std::size_t versions = d.versions();
        QJsonArray steps{step("shape.rectangle", "v1", "width 50"),
                         step("shape.ellipse", "v2", "rx 7"),
                         step("shape.rectangle", "v1", "height 9")};
        // The corners no longer fit after the third.
        QVERIFY(d.run("project.batch", {{str("steps"), steps}}) != u"accepted");
        QVERIFY(sameContent(d.session.project(), before));
        QCOMPARE(d.versions(), versions);
        // By themselves the first two would be refused in another order: each sees the one before.
        steps = {step("shape.rectangle", "v1", "radius 2"),
                 step("shape.rectangle", "v1", "height 9"), step("shape.ellipse", "v2", "rx 7"),
                 step("shape.ellipse", "v2", "ry 7")};
        QCOMPARE(d.run("project.batch", {{str("steps"), steps}}), str("accepted"));
        QCOMPARE(d.versions(), versions + 1);
        QVERIFY(d.path().live == Live(RectangleShape{0, 0, 30, 9, 2}));
        QVERIFY(d.path("v2").live == Live(EllipseShape{0, 0, 7, 7}));
        const Project after = d.session.project();
        QCOMPARE(d.run("project.undo", QJsonObject{}), str("accepted"));
        QVERIFY(sameContent(d.session.project(), before));
        QCOMPARE(d.run("project.redo", QJsonObject{}), str("accepted"));
        QVERIFY(sameContent(d.session.project(), after));
        // A batch in which nothing is new is no step either.
        steps = {step("shape.rectangle", "v1", "height 9"), step("shape.ellipse", "v2", "rx 7")};
        QCOMPARE(d.run("project.batch", {{str("steps"), steps}}), str("accepted"));
        QCOMPARE(d.versions(), versions + 1);
    }

    // An arc is an ordinary path, and so is a shape once its nodes were asked for.
    void pathsHaveNoNumbers() {
        Drawing d;
        QCOMPARE(d.draw("draw.arc", "centre 0,0 radius 5 sweep 90"), str("accepted"));
        QCOMPARE(d.draw("draw.circle", "centre 0,0 radius 5"), str("accepted"));
        QCOMPARE(d.run("arrange.convert-to-path", "objects v2"), str("accepted"));
        for (const char* id : {"v1", "v2"})
            for (const char* name : {"shape.ellipse", "shape.rectangle"}) {
                QCOMPARE(d.change(name, str(name) == u"shape.ellipse" ? "rx 6" : "width 6", id),
                         str("other_shape"));
                QVERIFY(d.error->message.contains(str("ordinary path")));
            }
    }

    // Many changes and moves about in any order leave what one drawing with the last numbers and
    // the same moves gives: nothing adds up in the numbers.
    void manyInAnyOrder() {
        quint32 seed = 525;
        const auto next = [&seed](int below) {
            seed = seed * 1664525U + 1013904223U;
            return static_cast<int>((seed >> 8) % static_cast<quint32>(below));
        };
        for (int round = 0; round < 40; ++round) {
            Drawing d;
            Drawing moves; // only the moves, and the numbers at the end
            double width = 30, height = 40, radius = 5;
            for (Drawing* one : {&d, &moves})
                QCOMPARE(one->draw("draw.rectangle", "corner 10,20 size 30,40 radius 5"),
                         str("accepted"));
            for (int i = 0; i < 30; ++i) {
                if (next(2)) {
                    width = 11 + next(1000) / 7.0;
                    height = 11 + next(1000) / 7.0;
                    radius = next(55) / 10.0;
                    const QJsonObject all{{str("object"), str("v1")},
                                          {str("width"), width},
                                          {str("height"), height},
                                          {str("radius"), radius}};
                    QCOMPARE(d.run("shape.rectangle", all), str("accepted"));
                    continue;
                }
                const std::vector<std::pair<const char*, const char*>> kinds = {
                    {"transform.rotate", "angle 33 about 1,2"},
                    {"transform.mirror", "angle 20 about 1,2"},
                    {"transform.scale", "x 1.5 y 0.8 about 1,2"},
                    {"transform.scale", "x 0.7 y 1.2 about 1,2"},
                    {"transform.skew", "x 10 about 1,2"},
                    {"transform.move", "by 3,-4"}};
                const auto& [name, how] = kinds[std::size_t(next(int(kinds.size())))];
                QJsonObject all = args(how);
                all[str("objects")] = str("v1");
                QCOMPARE(d.run(name, all), str("accepted"));
                QCOMPARE(moves.run(name, all), str("accepted"));
            }
            QCOMPARE(moves.run("shape.rectangle", {{str("object"), str("v1")},
                                                   {str("width"), width},
                                                   {str("height"), height},
                                                   {str("radius"), radius}}),
                     str("accepted"));
            QVERIFY(d.path().live == moves.path().live);
            QCOMPARE(d.path().matrix, moves.path().matrix);
            QCOMPARE(difference(d.path().contours, moves.path().contours), QString());
        }
    }

    // Whatever is accepted is sound and can be drawn that way as well, and the reverse.
    void limitsAsWhenDrawn() {
        for (const char* numbers :
             {"radius 1e-7", "radius 1e-6", "radius 2e-6", "radius 1e9", "radius 1e10",
              "radius 1e308", "radius -5", "vertices 3", "vertices 1000", "vertices 10000",
              "angle 360", "angle -360", "angle 360.0001"}) {
            QJsonObject all = args("centre 0,0 radius 5 vertices 5 angle 90 on l1");
            const QJsonObject given = args(numbers);
            for (const QString& key : given.keys())
                all[key] = given[key];
            Drawing drawn;
            Drawing changed;
            QCOMPARE(changed.draw("draw.polygon", "centre 0,0 radius 5 vertices 5 angle 90"),
                     str("accepted"));
            const QString first = drawn.run("draw.polygon", all);
            const QString second = changed.change("shape.polygon", numbers);
            QVERIFY2(first == second, qPrintable(str(numbers) + u' ' + first + u' ' + second));
            if (drawn.error && changed.error)
                QCOMPARE(changed.error->message, drawn.error->message);
        }
    }
};

HOBEL_TEST_MAIN(TestShapeNumbers)
#include "tst_shape_numbers.moc"
