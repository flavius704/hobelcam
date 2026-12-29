// SPDX-License-Identifier: EUPL-1.2
// Attempts to break texts along a curve: damaged files and journals, matrices, scripts whose
// letters join, giving up at any moment, and the limits of a project.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "io/doc_bytes.h"
#include "io/hbl_read.h"
#include "io/hbl_write.h"
#include "support/test_parts.h"
#include "support/work_timer.h"
#include "text/outline.h"

#include <QElapsedTimer>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <random>
#include <vector>

using namespace hobel;
using namespace hobel::doc;
using geom::Contour;
using geom::ContourBuilder;
using geom::Transform;
using geom::Vec2;

namespace {

QString str(const char* text) { return QString::fromUtf8(text); }

const io::WriterInfo kWriter{QStringLiteral("HobelCAM"), QStringLiteral("0.1.0")};

const Registry& registry() {
    static const Registry made = [] {
        Registry r;
        const bool ok = addStructureCommands(r) && addDrawCommands(r) && addQueryCommands(r) &&
                        addTransformCommands(r) && addArrangeCommands(r) && addShapeCommands(r) &&
                        addTextCommands(r, text::outlineOf) &&
                        addCurveTextCommands(r, text::outlineAlong);
        if (!ok)
            qFatal("The commands do not follow the registry rules");
        return r;
    }();
    return made;
}

ObjectPtr path(const char* id, std::vector<Contour> contours) {
    Path made;
    made.contours = std::move(contours);
    return std::make_shared<const Object>(Object{str(id), std::move(made), {}});
}

Contour line(Vec2 from, Vec2 to) { return *ContourBuilder(from).lineTo(to).open(); }

// v1 a line of 200 mm, v2 a cubic, v3 a half circle, all on l1. l2 is locked, l3 hidden.
Project sample() {
    Project p = test::emptyProject();
    const auto one = [](const char* id, const char* name, std::vector<ObjectPtr> objects,
                        bool locked, bool visible) {
        Layer made = *test::layer(str(id), str(name), std::move(objects));
        made.locked = locked;
        made.visible = visible;
        return std::make_shared<const Layer>(made);
    };
    p.sheets = {test::sheet(
        str("s1"), str("Front"),
        {one("l1", "Cut",
             {path("v1", {line({0, 0}, {200, 0})}),
              path("v2", {*ContourBuilder({0, 50}).cubicTo({30, 120}, {90, -20}, {150, 60}).open()}),
              path("v3", {*ContourBuilder({0, 0}).arcTo({100, 0}, -1.0).open()})},
             false, true),
         one("l2", "Locked", {path("v4", {line({0, 9}, {90, 9})})}, true, true),
         one("l3", "Hidden", {path("v5", {line({0, 7}, {90, 7})})}, false, false)})};
    p.next = {2, 4, 6};
    return p;
}

struct Work {
    Session session;
    Error error{};
    QJsonObject value;

    explicit Work(Project project = sample()) : session(registry(), std::move(project)) {}

    QString run(const char* name, const QJsonObject& args) {
        const ProjectPtr before = session.version();
        const auto revision = session.revision();
        const auto reply = session.run(str(name), args, Author::Mcp);
        if (!reply) {
            error = reply.error();
            if (session.version() != before || session.revision() != revision)
                return str("refused, but changed something");
            return error.code + u'@' + error.argument;
        }
        value = reply.value().merged();
        const QStringList wrong = problems(session.project());
        return wrong.isEmpty() ? str("accepted") : wrong.join(u'\n');
    }
    QString draw(QJsonObject more = {}) {
        QJsonObject args{{str("on"), str("l1")},
                         {str("text"), str("Hobel")},
                         {str("family"), str("DejaVu Sans")},
                         {str("em"), 10},
                         {str("along"), str("v3")}};
        for (auto it = more.begin(); it != more.end(); ++it)
            args[it.key()] = it.value();
        return run("draw.curvetext", args);
    }
    const Path& of(const char* id) const {
        return std::get<Path>(findObject(session.project(), str(id))->object->content);
    }
};

using Entries = std::vector<io::ZipEntry>;
Entries entriesOf(const Project& p) {
    auto written = io::hblEntries(p, kWriter);
    if (written.error)
        qFatal("%s", qPrintable(written.error->message));
    return std::move(written.entries);
}
QByteArray& svgOf(Entries& entries) {
    for (io::ZipEntry& entry : entries)
        if (entry.name.endsWith(u"vectors.svg"))
            return entry.bytes;
    qFatal("no drawing");
}

// Whatever was in the file: refused, or sound, and the same again after saving. Empty if so.
QString survives(Entries entries, bool* accepted = nullptr) {
    const io::HblRead read = io::readHbl(std::move(entries), kWriter);
    if (accepted)
        *accepted = !read.error;
    if (read.error)
        return read.error->message.isEmpty() ? str("refused without a word") : QString();
    const QStringList wrong = problems(read.project);
    if (!wrong.isEmpty())
        return wrong.join(u'\n');
    if (read.readOnly)
        return {};
    const auto written = io::hblEntries(read.project, kWriter);
    if (written.error)
        return u"read, but not written: " + written.error->message;
    const io::HblRead again = io::readHbl(written.entries, kWriter);
    if (again.error)
        return u"written, but not read: " + again.error->message;
    for (const io::HblNote& note : again.notes)
        if (note.code == u"repaired_arcs")
            return str("repaired its own arcs");
    const auto third = io::hblEntries(again.project, kWriter);
    if (third.error)
        return third.error->message;
    for (std::size_t i = 0; i < written.entries.size(); ++i)
        if (written.entries[i].bytes != third.entries[i].bytes)
            return u"not the same again: " + written.entries[i].name;
    const auto kept = io::projectFrom(io::projectBytes(read.project));
    if (!kept || !sameContent(*kept, read.project))
        return str("the journal does not keep it");
    return {};
}

struct Bounded {
    double most = 1e-5;
    // The same contours in any order.
    QString unlike(const std::vector<Contour>& a, const std::vector<Contour>& b) const {
        if (a.size() != b.size())
            return QStringLiteral("%1 contours and %2").arg(a.size()).arg(b.size());
        for (const Contour& one : a) {
            const auto p = one.bounds();
            if (std::ranges::none_of(b, [&](const Contour& c) {
                    const auto q = c.bounds();
                    return geom::distance(p.min, q.min) < most &&
                           geom::distance(p.max, q.max) < most;
                }))
                return QStringLiteral("nothing at %1 %2").arg(p.min.x).arg(p.min.y);
        }
        return {};
    }
};

struct Clock final : RunWatch {
    bool isCancelled() const override { return asked >= last; }
    void progress(std::optional<double>, const QString&) override {
        ++asked;
        longest = std::max(longest, since.restart());
    }
    std::optional<Error> admit(const Reply&, const Project*) override { return {}; }
    QElapsedTimer since;
    qint64 longest = 0;
    int asked = 0;
    int last = std::numeric_limits<int>::max();
};

} // namespace

class ReviewCurveBreaks : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        if (!QFontDatabase::families().contains(str("DejaVu Sans")))
            QSKIP("DejaVu Sans is not installed");
    }

    // On a straight line the letters are those of plain text, in every script.
    void scripts_data() {
        QTest::addColumn<QString>("family");
        QTest::addColumn<QString>("text");
        QTest::addColumn<double>("spacing");
        const auto row = [](const char* name, const char* family, const char* text) {
            for (const double spacing : {0.0, 0.1})
                QTest::addRow("%s %g", name, spacing) << str(family) << str(text) << spacing;
        };
        row("ligature", "DejaVu Sans", "office fi ffl");
        row("Arabic", "Noto Sans Arabic", "مرحبا بالعالم");
        row("Arabic marks", "Noto Sans Arabic", "مُحَمَّد");
        row("Arabic, DejaVu", "DejaVu Sans", "سلام لا");
        row("Devanagari", "Noto Sans Devanagari", "नमस्ते क्षत्रिय");
        row("Thai", "Noto Sans Thai", "สวัสดีชาวโลก น้ำ");
        row("Tamil", "Noto Sans Tamil", "வணக்கம் கொ");
        row("mixed", "DejaVu Sans", "ab שלום 12 cd");
        row("nothing but marks", "DejaVu Sans", "x\u0301\u0302\u0323y");
        row("soft hyphen", "DejaVu Sans", "ab\u00ADcd");
        row("zero width", "DejaVu Sans", "a\u200Bb\u200Cc");
        row("beyond 16 bits", "DejaVu Sans", "a\U0001D49C\U0001D49Eb");
    }
    void scripts() {
        QFETCH(QString, family);
        QFETCH(QString, text);
        QFETCH(double, spacing);
        if (!QFontDatabase::families().contains(family))
            QSKIP("The font is not installed");
        TextShape plain;
        plain.text = text;
        plain.family = family;
        plain.em = 10;
        plain.letterSpacing = spacing;
        CurveTextShape curved{line({0, 0}, {500, 0})};
        curved.text = text;
        curved.family = family;
        curved.em = 10;
        curved.letterSpacing = spacing;
        const auto a = text::outlineOf(plain);
        const auto b = text::outlineAlong(curved);
        const auto said = [](const auto& made) {
            return made ? str("accepted") : made.error().code + u": " + made.error().message;
        };
        QCOMPARE(said(b), said(a));
        if (a)
            QCOMPARE(Bounded{}.unlike(a.value(), b.value()), QString());
    }

    // ---- Files

    void hostile_data() {
        QTest::addColumn<QByteArray>("from"); // in the parameters
        QTest::addColumn<QByteArray>("to");
        QTest::addColumn<int>("accepted"); // -1: either
        const auto row = [](const char* name, const char* from, const QByteArray& to, int accepted) {
            QTest::newRow(name) << QByteArray(from) << to << accepted;
        };
        row("as it is", "\"offset\":1", "\"offset\":1", 1);
        for (const char* number : {"NaN", "Infinity", "1e400", "1e10", "\"1\"", "null", "true", "01",
                                   "[1]", "{}", "1,5"}) {
            row(qPrintable(str("offset ") + str(number)), "\"offset\":1",
                QByteArray("\"offset\":") + number, 0);
            row(qPrintable(str("distance ") + str(number)), "\"distance\":2",
                QByteArray("\"distance\":") + number, 0);
        }
        row("tiny offset", "\"offset\":1", "\"offset\":1e-400", -1);
        row("em 0", "\"em\":10", "\"em\":0", 0);
        row("em below 0", "\"em\":10", "\"em\":-10", 0);
        row("weight 0", "\"weight\":400", "\"weight\":0", 0);
        row("weight 1.5", "\"weight\":400", "\"weight\":1.5", 0);
        row("spacing", "\"letter_spacing\":0", "\"letter_spacing\":11", 0);
        row("two lines", "Hobel", "Ho\\nbel", 0);
        row("no text", "Hobel", "", -1);
        row("half a letter", "Hobel", "\\ud800", 0);
        row("zero byte", "Hobel", "\\u0000", -1);
        for (const char* member :
             {"\"text\":\"Hobel\",", "\"family\":\"DejaVu Sans\",", "\"style\":\"\",",
              "\"weight\":400,", "\"italic\":false,", "\"em\":10,", "\"align\":\"left\",",
              "\"letter_spacing\":0,", "\"offset\":1,", "\"side\":\"left\",", "\"distance\":2,"})
            row(qPrintable(str("without ") + str(member)), member, "", 0);
        row("no matrix", ",\"matrix\":[1,0,0,1,0,0]", "", 0);
        row("flat matrix", "[1,0,0,1,0,0]", "[1,1,1,1,0,0]", 0);
        row("matrix of nothing", "[1,0,0,1,0,0]", "[0,0,0,0,0,0]", 0);
        row("mirrored matrix", "[1,0,0,1,0,0]", "[-1,0,0,1,0,0]", 1);
        row("offset twice", "\"offset\":1", "\"offset\":1,\"offset\":2", 0);
        row("line spacing", "\"offset\":1", "\"offset\":1,\"line_spacing\":1.2", 1);
        row("no side known", "\"side\":\"left\"", "\"side\":\"on\"", 1);
        row("side is a number", "\"side\":\"left\"", "\"side\":1", 0);
        row("curve is a list", "\"curve\":{", "\"curve\":[],\"was\":{", 0);
        row("curve is nothing", "\"curve\":{", "\"curve\":null,\"was\":{", 0);
        row("d twice", "\"d\":\"M", "\"d\":\"M 0 0 L 1 0\",\"d\":\"M", 0);
        row("bulges are a list", "\"bulges\":\"-1\"", "\"bulges\":[-1]", 0);
        row("bulges are null", "\"bulges\":\"-1\"", "\"bulges\":null", 0);
        row("bulge nan", "\"bulges\":\"-1\"", "\"bulges\":\"nan\"", 1);
        row("bulge huge", "\"bulges\":\"-1\"", "\"bulges\":\"-1e300\"", 1);
        row("bulge with a comma", "\"bulges\":\"-1\"", "\"bulges\":\"-1,0\"", 1);
        // Bulges that are wrong are left out, as point 5 of the format says. A wrong path is not.
        const char* const both = "100 0\",\"bulges\":\"-1\"},\"offset\":1,\"side\":\"left\"";
        row("wrong bulges, no side known", both,
            "100 0\",\"bulges\":\"-1,0\"},\"offset\":1,\"side\":\"on\"", 1);
        row("wrong path, no side known", both,
            "100\",\"bulges\":\"-1\"},\"offset\":1,\"side\":\"on\"", 0);
        const char* const d = "\"d\":\"M 0 0 A 50 50 0 0 0 100 0\",\"bulges\":\"-1\"";
        const auto curve = [&](const char* name, const QByteArray& path, int accepted) {
            row(name, d, "\"d\":\"" + path + '"', accepted);
        };
        curve("nan", "M 0 0 L nan 0", 0);
        curve("too large to read", "M 0 0 L 1e400 0", 0);
        curve("lower case", "m 0 0 l 100 0", 0);
        curve("no move", "L 100 0", 0);
        curve("only a move", "M 0 0", 0);
        curve("only closed", "M 0 0 Z", 0);
        curve("no length", "M 1 1 L 1 1 L 1 1 Z", 0);
        curve("no length, a cubic", "M 1 1 C 1 1 1 1 1 1", 0);
        curve("closed but not at its start", "M 0 0 L 90 0 L 90 90 Z", -1);
        curve("after its end", "M 0 0 L 90 0 L 0 0 Z L 5 5", 0);
        curve("tiny", "M 0 0 L 1e-300 0", -1);
        curve("a turn there and back", "M 0 0 L 90 0 L 0 0", 1);
        curve("other numbers", "M 0 0 L ٣ 0", 0);
        curve("half a number", "M 0 0 L 9", 0);
        curve("arc of no radius", "M 0 0 A 0 0 0 0 0 100 0", -1);
        curve("arc onto itself", "M 0 0 A 5 5 0 1 0 0 0", -1);
    }
    void hostile() {
        QFETCH(QByteArray, from);
        QFETCH(QByteArray, to);
        QFETCH(int, accepted);
        Work work;
        QCOMPARE(work.draw({{str("offset"), 1}, {str("distance"), 2}}), str("accepted"));
        Entries entries = entriesOf(work.session.project());
        const auto escaped = [](QByteArray text) {
            return text.replace('&', "&amp;").replace('"', "&quot;");
        };
        QByteArray& svg = svgOf(entries);
        QVERIFY2(svg.count(escaped(from)) == 1, svg.constData());
        svg.replace(escaped(from), escaped(to));
        bool was = false;
        QCOMPARE(survives(std::move(entries), &was), QString());
        if (accepted >= 0)
            QCOMPARE(int(was), accepted);
    }

    // Single bytes of the parameters changed, dropped or doubled.
    void damagedFiles_data() {
        QTest::addColumn<int>("seed");
        for (int seed = 1; seed <= 4; ++seed)
            QTest::addRow("%d", seed) << seed;
    }
    void damagedFiles() {
        QFETCH(int, seed);
        std::mt19937 random{static_cast<std::mt19937::result_type>(seed)};
        Work work;
        QCOMPARE(work.draw({{str("along"), str(seed % 2 ? "v2" : "v3")}, {str("em"), 5}}),
                 str("accepted"));
        const Entries whole = entriesOf(work.session.project());
        const QByteArray letters = "0123456789.-+eE ,:MLCAZz{}[]\"\\/abn;&\x01";
        int read = 0;
        const int rounds = test::kIsSanitized ? 300 : 3000;
        for (int round = 0; round < rounds; ++round) {
            Entries entries = whole;
            QByteArray& svg = svgOf(entries);
            const qsizetype from = svg.indexOf("h:params=\"") + 10;
            const qsizetype to = svg.indexOf("}\"", from);
            QVERIFY(from > 10 && to > from);
            for (int n = 1 + int(random() % 2); n > 0; --n) {
                const qsizetype at = from + qsizetype(random() % std::size_t(to - from));
                const char letter = letters[qsizetype(random() % std::size_t(letters.size()))];
                switch (random() % 3) {
                case 0: svg[at] = letter; break;
                case 1: svg.remove(at, 1); break;
                default: svg.insert(at, letter);
                }
            }
            const QByteArray had = svg.sliced(from, to - from);
            bool accepted = false;
            const QString wrong = survives(std::move(entries), &accepted);
            QVERIFY2(wrong.isEmpty(), (wrong.toUtf8() + "\n" + had).constData());
            read += accepted;
        }
        QVERIFY(read > rounds / 30); // or it only tests the first check
    }

    // A journal with any byte changed gives a sound project or none.
    void damagedJournal() {
        Work work;
        QCOMPARE(work.draw(), str("accepted"));
        const QByteArray whole = io::projectBytes(work.session.project());
        std::mt19937 random(5);
        int kept = 0;
        for (int round = 0; round < (test::kIsSanitized ? 2000 : 20000); ++round) {
            QByteArray bytes = whole;
            bytes[qsizetype(random() % std::size_t(bytes.size()))] = char(random() & 255);
            if (const auto made = io::projectFrom(bytes); made) {
                ++kept;
                // Nothing here may crash; soundness is judged by the caller with problems().
                static_cast<void>(problems(*made));
            }
        }
        QVERIFY(kept > 0);
    }

    // The outline in the file counts, not what this computer would make of the text.
    void storedOutlineCounts() {
        Work work;
        QCOMPARE(work.draw(), str("accepted"));
        Project p = work.session.project();
        Object other = *findObject(p, str("v6"))->object;
        const std::vector<Contour> foreign{*geom::rectangleOutline({3, 4}, 5, 6, 0.0)};
        std::get<Path>(other.content).contours = foreign;
        std::get<CurveTextShape>(std::get<Path>(other.content).live).family = str("Nobody Has It");
        QVERIFY(replaceObject(p, std::make_shared<const Object>(other)));
        const io::HblRead read = io::readHbl(entriesOf(p), kWriter);
        QVERIFY(!read.error && read.notes.empty() && !read.readOnly);
        Work later(read.project);
        QVERIFY(later.of("v6").contours == foreign);
        QCOMPARE(later.run("transform.move",
                           {{str("objects"), str("v6")}, {str("by"), QJsonArray{1, 0}}}),
                 str("accepted"));
        QCOMPARE(later.of("v6").contours.front().bounds().min, Vec2(4, 4));
        QVERIFY(std::holds_alternative<CurveTextShape>(later.of("v6").live));
        QCOMPARE(later.run("shape.curvetext", {{str("object"), str("v6")}, {str("em"), 9}}),
                 str("font_not_found@family"));
        QCOMPARE(later.run("shape.curvetext",
                           {{str("object"), str("v6")}, {str("family"), str("DejaVu Sans")}}),
                 str("accepted"));
        QVERIFY(later.of("v6").contours.size() > 4);
    }

    // ---- Commands

    // The letters stay on the curve on the sheet, whatever was done to the text before.
    void matrices_data() {
        QTest::addColumn<QByteArray>("command");
        QTest::addColumn<QJsonObject>("args");
        QTest::newRow("mirrored") << QByteArray("transform.mirror") << QJsonObject{};
        QTest::newRow("scaled") << QByteArray("transform.scale")
                                << QJsonObject{{str("x"), 2}, {str("y"), 0.5}};
        QTest::newRow("skewed") << QByteArray("transform.skew")
                                << QJsonObject{{str("x"), 40}, {str("y"), -20}};
        QTest::newRow("turned") << QByteArray("transform.rotate") << QJsonObject{{str("angle"), 33}};
    }
    void matrices() {
        QFETCH(QByteArray, command);
        QFETCH(QJsonObject, args);
        Work work;
        QCOMPARE(work.draw(), str("accepted"));
        args[str("objects")] = str("v6");
        const QString done = work.run(command.constData(), args);
        if (done != u"accepted")
            qWarning("%s", qPrintable(done + u' ' + work.error.message));
        QCOMPARE(done, str("accepted"));
        const Path before = work.of("v6");
        // The same again: the contours have to be the moved ones.
        QCOMPARE(work.run("shape.curvetext", {{str("object"), str("v6")}, {str("em"), 11}}),
                 str("accepted"));
        QCOMPARE(work.run("shape.curvetext", {{str("object"), str("v6")}, {str("em"), 10}}),
                 str("accepted"));
        QCOMPARE(work.of("v6").matrix, before.matrix);
        QCOMPARE((Bounded{1e-4}.unlike(before.contours, work.of("v6").contours)), QString());
        // And a new curve lies where it lies on the sheet.
        QCOMPARE(work.run("shape.curvetext", {{str("object"), str("v6")}, {str("along"), str("v1")},
                                              {str("em"), 3}}),
                 str("accepted"));
        const auto& shape = std::get<CurveTextShape>(work.of("v6").live);
        const Contour onSheet = shape.curve.transformed(work.of("v6").matrix);
        QVERIFY(geom::distance(onSheet.start(), {0, 0}) < 1e-6);
        QVERIFY(geom::distance(onSheet.end(), {200, 0}) < 1e-6);
        Entries entries = entriesOf(work.session.project());
        QCOMPARE(survives(std::move(entries)), QString());
    }

    void curvesToStandOn() {
        Work work;
        const auto on = [&](const QJsonValue& along) { return work.draw({{str("along"), along}}); };
        QCOMPARE(work.draw(), str("accepted")); // v6
        QCOMPARE(on(str("v4")), str("accepted"));
        QCOMPARE(on(str("v5")), str("accepted"));
        QVERIFY(on(str("v6")) == str("missing_argument@contour"));
        // On a letter of another text.
        QCOMPARE(work.draw({{str("along"), str("v6")}, {str("contour"), 0}, {str("em"), 1}}),
                 str("accepted"));
        for (const char* id : {"l1", "s1", "v99", "v0", "", "V6", "v06"})
            QVERIFY2(on(str(id)).endsWith(u"@along"), qPrintable(str(id) + u' ' + on(str(id))));
        QCOMPARE(work.draw({{str("contour"), 1}}), str("out_of_range@contour"));
        // Itself, before and after.
        QCOMPARE(work.run("shape.curvetext", {{str("object"), str("v6")}, {str("along"), str("v6")},
                                              {str("contour"), 0}, {str("em"), 1}}),
                 str("accepted"));
        for (int i = 0; i < 3; ++i)
            QCOMPARE(work.run("project.undo", {}), str("accepted"));
        for (int i = 0; i < 3; ++i)
            QCOMPARE(work.run("project.redo", {}), str("accepted"));
        QCOMPARE(survives(entriesOf(work.session.project())), QString());
    }

    // Every step sees the one before, and nothing stays of a batch that fails.
    void inABatch() {
        Work work;
        const auto step = [](const char* name, const QJsonObject& args) {
            return QJsonObject{{str("name"), str(name)}, {str("args"), args}};
        };
        const QJsonObject drawn{{str("on"), str("l1")},           {str("text"), str("Ab")},
                                {str("family"), str("DejaVu Sans")}, {str("em"), 5},
                                {str("along"), str("$1.ids.0")},   {str("contour"), 0}};
        QJsonArray steps{
            step("draw.rectangle", {{str("on"), str("l1")},
                                    {str("corner"), QJsonArray{0, 0}},
                                    {str("size"), QJsonArray{60, 40}}}),
            step("arrange.copy", {{str("objects"), str("$0.id")}, {str("by"), QJsonArray{5, 5}}}),
            step("draw.curvetext", drawn),
            step("shape.curvetext", {{str("object"), str("$2.id")}, {str("side"), str("right")}})};
        const QString done = work.run("project.batch", {{str("steps"), steps}});
        QVERIFY2(done == u"accepted", qPrintable(done + u' ' + work.error.message));
        QVERIFY(std::get<CurveTextShape>(work.of("v8").live).side == CurveSide::Right);
        steps.append(step("shape.curvetext", {{str("object"), str("$2.id")}, {str("em"), 500}}));
        QCOMPARE(work.run("project.batch", {{str("steps"), steps}}), str("text_too_long@em"));
        QCOMPARE(work.error.step.value_or(-1), 4);
    }

    // Written once, read everywhere: refusals of arguments name them.
    void refusals() {
        Work work;
        QCOMPARE(work.draw(), str("accepted"));
        const auto change = [&](QJsonObject args) {
            args[str("object")] = str("v6");
            return work.run("shape.curvetext", args);
        };
        QCOMPARE(change({{str("contour"), 0}}).section(u'@', 0, 0), str("missing_argument"));
        qInfo("contour alone: %s, argument %s", qPrintable(work.error.message),
              qPrintable(work.error.argument));
        QCOMPARE(change({{str("text"), str("A text that is much longer than the curve is")}})
                     .section(u'@', 0, 0),
                 str("text_too_long"));
        qInfo("a longer text: argument %s, %s | %s", qPrintable(work.error.argument),
              qPrintable(work.error.message), qPrintable(work.error.hint));
        QCOMPARE(change({{str("offset"), 1e9}}), str("text_too_long@offset"));
        // The letters would lie further out than coordinates go.
        QVERIFY(change({{str("distance"), 1e9}}) != u"accepted");
        qInfo("far away: %s, argument %s, %s | %s", qPrintable(work.error.code),
              qPrintable(work.error.argument), qPrintable(work.error.message),
              qPrintable(work.error.hint));
        QCOMPARE(change({{str("distance"), 1e5}}), str("accepted"));
        for (const double far : {1e6, 1e7, 1e8})
            qInfo("distance %g: %s", far, qPrintable(change({{str("distance"), far}})));
        QCOMPARE(change({{str("distance"), 1}}), str("accepted"));
        QCOMPARE(survives(entriesOf(work.session.project())), QString());
        QVERIFY(work.draw({{str("distance"), 1e9}, {str("along"), str("v2")}}) != u"internal_error");
        QCOMPARE(survives(entriesOf(work.session.project())), QString());
        QCOMPARE(work.draw({{str("text"), str("")}}).section(u'@', 1), str("text"));
        qInfo("no text: %s", qPrintable(work.error.message));
        QVERIFY(work.draw({{str("text"), str("   ")}}).endsWith(u"@text"));
        qInfo("spaces: %s %s", qPrintable(work.error.code), qPrintable(work.error.message));
        QVERIFY(work.draw({{str("text"), QString(20000, u'i')}}) != u"accepted");
        qInfo("20000 letters: %s %s", qPrintable(work.error.code), qPrintable(work.error.message));
        QVERIFY(work.draw({{str("em"), 1e-9}}) != u"internal_error");
        QVERIFY(work.draw({{str("em"), 1e9}}) == u"text_too_long@em");
    }

    // ---- Refusals that name the right thing (M4-39)

    // A soft hyphen anywhere but at the end changes nothing. At the end it shows, as in plain text.
    void softHyphens() {
        const QChar hyphen(0xAD);
        for (const char* word : {"HO VE", "fi ffl", "e\u0301x\u0323\u0301y", "\u05D0\u05D1 12 ab",
                                 "\u0633\u0644\u0627\u0645"})
            for (const double spacing : {0.0, 0.2, -0.3})
                for (const Contour& curve :
                     {line({0, 0}, {200, 0}),
                      *ContourBuilder({0, 0}).cubicTo({40, 90}, {90, -50}, {160, 20}).open(),
                      *geom::ellipseOutline({0, 0}, 30, 20)}) {
                    CurveTextShape shape{curve};
                    shape.family = str("DejaVu Sans");
                    shape.em = 10;
                    shape.letterSpacing = spacing;
                    shape.align = TextAlign::Center;
                    const QString bare = str(word);
                    shape.text = bare;
                    const auto plain = text::outlineAlong(shape);
                    QVERIFY2(plain, word);
                    for (qsizetype i = 0; i < bare.size(); ++i) {
                        shape.text = QString(bare).insert(i, hyphen);
                        const auto one = text::outlineAlong(shape);
                        QVERIFY2(one && one.value() == plain.value(), word);
                        shape.text = QString(bare).insert(i, QString(3, hyphen)).insert(0, hyphen);
                        const auto many = text::outlineAlong(shape);
                        QVERIFY2(many && many.value() == plain.value(), word);
                    }
                }
        for (const char* word : {"ab\u00AD", "a\u00ADb\u00AD", "ab\u00AD\u00AD", "\u00AD"}) {
            TextShape plain;
            CurveTextShape curved{line({0, 0}, {500, 0})};
            plain.text = curved.text = str(word);
            plain.family = curved.family = str("DejaVu Sans");
            plain.em = curved.em = 10;
            const auto a = text::outlineOf(plain);
            const auto b = text::outlineAlong(curved);
            QVERIFY2(a && b, word);
            QCOMPARE(Bounded{}.unlike(a.value(), b.value()), QString());
            plain.text = str("ab");
            QVERIFY2(a.value() != text::outlineOf(plain).value(), "the last one has to show");
        }
    }

    // Whatever is given together, the refusal names one of them.
    void namesWhatWasGiven() {
        Work work;
        QCOMPARE(work.draw(), str("accepted"));
        std::mt19937 dice(39);
        const std::vector<std::pair<const char*, std::vector<QJsonValue>>> all{
            {"text", {str("A"), str("A text much longer than its curve")}},
            {"family", {str("DejaVu Serif"), str("DejaVu Sans")}},
            {"weight", {400, 700}},
            {"italic", {true, false}},
            {"em", {2, 60}},
            {"align", {str("center"), str("right")}},
            {"letter_spacing", {0, 5}},
            {"along", {str("v1"), str("v2")}},
            {"offset", {-3, 300}},
            {"side", {str("right"), str("left")}},
            {"distance", {1, -2}}};
        const auto pick = [&](std::size_t of) { return std::size_t(dice()) % of; };
        std::vector<QString> named;
        int tooLong = 0;
        for (int i = 0; i < 600; ++i) {
            QJsonObject args{{str("object"), str("v6")}};
            const std::size_t count = 1 + pick(4);
            while (args.size() < qsizetype(count) + 1) {
                const auto& [name, values] = all[pick(all.size())];
                args[str(name)] = values[pick(values.size())];
            }
            const QString said = work.run("shape.curvetext", args);
            if (said == u"accepted") {
                if (work.session.lastCommit()) // not without a change
                    QCOMPARE(work.run("project.undo", {}), str("accepted"));
                continue;
            }
            if (!said.startsWith(u"text_too_long"))
                continue;
            ++tooLong;
            QVERIFY2(args.contains(work.error.argument), qPrintable(work.error.argument));
            named.push_back(work.error.argument);
        }
        std::ranges::sort(named);
        QString counts;
        for (auto it = named.begin(); it != named.end();) {
            const auto end = std::upper_bound(it, named.end(), *it);
            counts += *it + u' ' + QString::number(end - it) + u' ';
            it = end;
        }
        qInfo("%d too long, naming %s", tooLong, qPrintable(counts));
        QVERIFY(tooLong > 100);
    }

    // Far out the font is not to blame, whichever argument leads there.
    void farAway() {
        Work work;
        QCOMPARE(work.draw(), str("accepted"));
        const auto said = [&](const QString& answer) {
            return answer + (answer == u"accepted"
                                 ? QString()
                                 : u" | " + work.error.message + u" | " + work.error.hint);
        };
        for (const double far : {1.01e8, 3e8, 5e8, 7e8, 9e8, 1e9, -9.5e8, -1e9})
            for (const char* along : {"v1", "v2", "v3"}) {
                const QString answer =
                    work.draw({{str("distance"), far}, {str("along"), str(along)}});
                qInfo("%s at %g: %s", along, far, qPrintable(said(answer)));
                QVERIFY(answer == u"accepted" || answer == u"out_of_range@distance");
            }
        QCOMPARE(work.run("shape.curvetext", {{str("object"), str("v6")}, {str("distance"), -1e9}})
                     .section(u'@', 1),
                 str("distance"));
        for (const double em : {1e8, 5e8, 1e9})
            for (const char* word : {"A", "Hobel"}) {
                const QString answer = work.run("draw.text", {{str("on"), str("l1")},
                                                              {str("text"), str(word)},
                                                              {str("family"), str("DejaVu Sans")},
                                                              {str("em"), em},
                                                              {str("at"), QJsonArray{0, 0}}});
                qInfo("%s, em %g: %s", word, em, qPrintable(said(answer)));
                QVERIFY(!answer.endsWith(u"@family"));
            }
    }

    // Refused as too long after the places are found and before letters are united: so nearly
    // every question comes while they are being found.
    void placesCanBeGivenUp() {
        CurveTextShape shape{line({0, 0}, {10, 0})};
        shape.text = QString(1000, u'a');
        shape.family = str("DejaVu Sans");
        shape.em = 10;
        int asked = 0;
        const auto whole = text::outlineAlong(shape, [&] { return ++asked > 0; });
        QVERIFY(!whole && whole.error().code == u"text_too_long");
        QVERIFY2(asked >= 1000, qPrintable(QString::number(asked)));
        TextShape plain;
        plain.text = shape.text;
        plain.family = shape.family;
        plain.em = 10;
        plain.letterSpacing = 0.1;
        for (const int last : {0, 1, 500, 999}) {
            int now = 0;
            const auto a = text::outlineAlong(shape, [&] { return now++ < last; });
            QVERIFY(!a && a.error().code == u"cancelled" && now <= last + 3);
            now = 0;
            const auto b = text::outlineOf(plain, [&] { return now++ < last; });
            QVERIFY(!b && b.error().code == u"cancelled" && now <= last + 3);
        }
    }

    // ---- Giving up

    void stopsAnywhere() {
        CurveTextShape shape{*ContourBuilder({0, 0}).arcTo({100, 0}, -1.0).open()};
        shape.text = str("ROGROGROG%&@");
        shape.family = str("DejaVu Sans");
        shape.em = 10;
        shape.letterSpacing = -0.7;
        shape.align = TextAlign::Center;
        int all = 0;
        const auto whole = text::outlineAlong(shape, [&] { return ++all > 0; });
        QVERIFY(whole);
        for (int last = 0; last < all; last += std::max(1, all / 200)) {
            int now = 0;
            const auto made = text::outlineAlong(shape, [&] { return now++ < last; });
            QVERIFY(!made && made.error().code == u"cancelled");
            QVERIFY(now <= last + 4);
        }
        QVERIFY(text::outlineAlong(shape).value() == whole.value());
    }

    // As long as an owner may wait: how much time goes by without asking.
    void asksOften_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<double>("spacing");
        QString varied;
        for (int i = 0; i < 4096; ++i)
            varied += QChar(char16_t(u'!' + (i * 7) % 90));
        QTest::newRow("4096 letters") << varied << 0.0;
        QTest::newRow("4096 spaced letters") << varied << 0.1;
    }
    void asksOften() {
        QFETCH(QString, text);
        QFETCH(double, spacing);
        asksOftenWith(text, spacing);
    }
    // A function of its own, for parts share functions, not rows.
    void asksOftenOnTop() {
        QString varied;
        // The time grows with the square of the number.
        for (int i = 0; i < (test::kIsSanitized ? 500 : 2000); ++i)
            varied += QChar(char16_t(u'!' + (i * 7) % 90));
        asksOftenWith(varied, -0.55);
    }

private:
    static void asksOftenWith(const QString& text, double spacing) {
        ContourBuilder zigzag({0, 0});
        for (int i = 1; i <= 5000; ++i)
            zigzag.cubicTo({i * 30.0 - 20, 8}, {i * 30.0 - 10, -8}, {i * 30.0, 0});
        Project p = sample();
        QVERIFY(replaceObject(p, path("v1", {*zigzag.open()})));
        Session session(registry(), std::move(p));
        Clock clock;
        clock.since.start();
        QElapsedTimer whole;
        whole.start();
        const auto done = session.run(str("draw.curvetext"),
                                      {{str("on"), str("l1")},
                                       {str("text"), text},
                                       {str("family"), str("DejaVu Sans")},
                                       {str("em"), 5},
                                       {str("letter_spacing"), spacing},
                                       {str("along"), str("v1")}},
                                      Author::Gui, {}, &clock);
        clock.longest = std::max(clock.longest, clock.since.elapsed());
        qInfo("%s: %lld ms in all, asked %d times, at most %lld ms without",
              done ? "accepted" : qPrintable(done.error().code), whole.elapsed(), clock.asked,
              clock.longest);
        QVERIFY2(clock.longest < (test::kIsSanitized ? 10 : 1) * 5000,
                 "nobody waits that long after Escape");
    }
};

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    test::applyTestLocale();
    ReviewCurveBreaks tests;
    return QTest::qExec(
        &tests, hobel::test::withOutput(hobel::test::argumentsForPart(*tests.metaObject())));
}

#include "review_curve_breaks.moc"
