// SPDX-License-Identifier: EUPL-1.2
// EPS and PostScript files on the way into project.import, through a real Ghostscript. Without
// one only the refusal is tested.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "hobel/file_reader.h"
#include "hobel/ghostscript.h"
#include "support/test_main.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <array>

using namespace hobel;
using namespace hobel::doc;
using namespace Qt::StringLiterals;

namespace {

constexpr double kPoint = 25.4 / 72.0;

struct Watch final : RunWatch {
    int stopsAt = 0; // the question that is answered with yes, or never
    mutable int asked = 0;
    bool isCancelled() const override { return ++asked >= stopsAt && stopsAt > 0; }
    void progress(std::optional<double>, const QString&) override {}
    std::optional<Error> admit(const Reply&, const Project*) override { return std::nullopt; }
};

QByteArray eps(const QByteArray& drawing, const char* box = "0 0 100 100") {
    return QByteArray("%!PS-Adobe-3.0 EPSF-3.0\n%%BoundingBox: ") + box + "\n%%EndComments\n" +
           drawing + "\n%%EOF\n";
}

} // namespace

class TestGhostscript : public QObject {
    Q_OBJECT

    Registry m_registry;
    QTemporaryDir m_dir;
    bool m_isThere = false;

    QString write(const QString& name, const QByteArray& bytes) const {
        QFile file(m_dir.filePath(name));
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
            qFatal("Cannot write into the temporary folder");
        return file.fileName();
    }
    Result<Reply> import(const QByteArray& bytes, QJsonObject args = {},
                         RunWatch* watch = nullptr) const {
        Session session(m_registry, hobel::test::emptyProject());
        args.insert(u"sheet"_s, u"s1"_s);
        args.insert(u"file"_s, write(u"in.eps"_s, bytes));
        return session.run(u"project.import"_s, args, Author::Mcp, 0, watch);
    }
    // In millimetres.
    static geom::Bounds boundsOf(const Reply& reply) {
        geom::Bounds bounds;
        for (const char* name : {"min", "max"}) {
            const QJsonValue p = reply.value.value(QLatin1String(name));
            bounds.include(geom::Vec2{p[0].toDouble(), p[1].toDouble()});
        }
        return bounds;
    }
    static QStringList notesOf(const Reply& reply) {
        QStringList codes;
        for (const QJsonValue& note : reply.value.value(u"notes"_s).toArray())
            codes << note[u"code"_s].toString();
        return codes;
    }
    static std::vector<geom::Contour> contoursIn(const Project& project) {
        std::vector<geom::Contour> all;
        for (const LayerPtr& layer : project.sheets.front()->layers)
            for (const ObjectPtr& object : layer->objects)
                if (const Path* const path = std::get_if<Path>(&object->content))
                    all.insert(all.end(), path->contours.begin(), path->contours.end());
        return all;
    }
    // Like "3 closed, 2 open", or the error.
    QString sidesIn(const QByteArray& drawing) const {
        Session session(m_registry, hobel::test::emptyProject());
        const QString path = write(u"in.eps"_s, eps(drawing));
        const auto reply = session.run(u"project.import"_s,
                                       {{u"sheet"_s, u"s1"_s}, {u"file"_s, path}}, Author::Mcp);
        if (!reply)
            return reply.error().code + u' ' + reply.error().message;
        QStringList all;
        for (const geom::Contour& contour : contoursIn(session.project()))
            all << u"%1 %2"_s.arg(contour.segments().size())
                       .arg(contour.closed() ? u"closed"_s : u"open"_s);
        return all.join(u", "_s);
    }
    // Whether the drawing has these corners, in points.
    static QString differs(const Result<Reply>& reply, geom::Bounds points, double within) {
        if (!reply)
            return reply.error().code + u' ' + reply.error().message;
        const geom::Bounds got = boundsOf(reply.value());
        for (const auto& [is, wanted] :
             {std::pair{got.min.x, points.min.x}, std::pair{got.min.y, points.min.y},
              std::pair{got.max.x, points.max.x}, std::pair{got.max.y, points.max.y}})
            if (std::abs(is - wanted * kPoint) > within)
                return u"%1 mm instead of %2"_s.arg(is, 0, 'f', 5).arg(wanted * kPoint, 0, 'f', 5);
        return {};
    }

private slots:
    void initTestCase() {
        QVERIFY(m_dir.isValid());
        QVERIFY(addImportCommand(m_registry, host::readDrawing));
        m_isThere = bool(QStandardPaths::findExecutable(u"gs"_s).size());
    }

    void isKnownByItsStart() {
        QVERIFY(host::looksLikePostScript("%!PS-Adobe-3.0"));
        QVERIFY(host::looksLikePostScript("\x04%!PS"));
        QVERIFY(host::looksLikePostScript("\xc5\xd0\xd3\xc6\x20"));
        QVERIFY(!host::looksLikePostScript("%PDF-1.4"));
        QVERIFY(!host::looksLikePostScript(" %!"));
        QVERIFY(!host::looksLikePostScript(""));
    }

    // It is also looked for in its usual places, so this needs a computer without it.
    void isMissing() {
        if (m_isThere)
            QSKIP("Ghostscript is installed");
        const auto reply = import(eps("0 0 moveto 10 0 lineto stroke"));
        QVERIFY(!reply);
        QCOMPARE(reply.error().code, u"missing_converter"_s);
        QCOMPARE(reply.error().argument, u"file"_s);
    }

    // Everything counts from 0, 0 of the file, whatever it says about its size.
    void coordinatesStay_data() {
        QTest::addColumn<QByteArray>("drawing");
        QTest::addColumn<QByteArray>("box");
        QTest::addColumn<geom::Bounds>("points");
        QTest::addColumn<double>("within"); // mm
        QTest::addColumn<QStringList>("notes");
        const auto row = [](const char* name, const char* drawing, const char* box,
                            geom::Bounds points, double within = 0.0025,
                            const QStringList& notes = {}) {
            QTest::newRow(name) << QByteArray(drawing) << QByteArray(box) << points << within
                                << notes;
        };
        row("inside", "10.123 20.456 moveto 70.789 90.012 lineto stroke", "0 0 100 100",
            {{10.123, 20.456}, {70.789, 90.012}});
        row("wholly outside of the box", "200 300 moveto 250 350 lineto stroke", "0 0 100 100",
            {{200, 300}, {250, 350}});
        row("half outside, below zero", "-50 -60 moveto 50 60 lineto stroke", "0 0 100 100",
            {{-50, -60}, {50, 60}});
        row("box not at zero", "110 210 moveto 150 250 lineto stroke", "100 200 200 300",
            {{110, 210}, {150, 250}});
        // PostScript counts with 24 bits, so 176 m away nothing finer is possible.
        row("far away and small", "500000.5 -400000.5 moveto 500010.5 -400020.5 lineto stroke",
            "0 0 100 100", {{500000.5, -400020.5}, {500010.5, -400000.5}}, 0.02);
        row("another size of paper",
            "<</PageSize [50 50]>> setpagedevice "
            "10 10 moveto 400 500 lineto stroke",
            "0 0 50 50", {{10, 10}, {400, 500}});
        row("initgraphics", "initgraphics -10 -10 moveto 30 40 lineto stroke", "0 0 100 100",
            {{-10, -10}, {30, 40}});
        row("no thickness", "0 setlinewidth 5 5 moveto 25 35 lineto stroke", "0 0 100 100",
            {{5, 5}, {25, 35}});
        row("white", "1 setgray 5 5 moveto 25 35 lineto stroke", "0 0 100 100", {{5, 5}, {25, 35}});
        row("no showpage and no box", "5 5 moveto 25 35 lineto stroke", "(atend)",
            {{5, 5}, {25, 35}});
        // 3 m, 40 m and 1000 m
        row("a sheet", "0 0 moveto 8503.937 4251.969 lineto stroke", "0 0 1 1",
            {{0, 0}, {8503.937, 4251.969}}, 0.005);
        row("40 metres", "0 0 moveto 113386 100 lineto stroke", "0 0 1 1", {{0, 0}, {113386, 100}},
            0.05);
        row("a kilometre", "0 0 moveto 2834646 100 lineto stroke", "0 0 1 1",
            {{0, 0}, {2834646, 100}}, 0.5, {u"coarse"_s});
    }
    void coordinatesStay() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        QFETCH(const QByteArray, drawing);
        QFETCH(const QByteArray, box);
        QFETCH(const geom::Bounds, points);
        QFETCH(const double, within);
        QFETCH(const QStringList, notes);
        const auto reply = import(eps(drawing, box.constData()));
        QCOMPARE(differs(reply, points, within), QString());
        QCOMPARE(notesOf(reply.value()), notes);
    }

    // A file can be so small that its text has no size on the rough page.
    void tinyThingsAreNotForgotten() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        const auto dot = import(eps("0 0 moveto 10 0 lineto stroke "
                                    "/Helvetica findfont 2 scalefont setfont "
                                    "300 400 moveto (.) show"));
        QVERIFY2(dot, qPrintable(dot ? QString() : dot.error().message));
        const geom::Bounds bounds = boundsOf(dot.value());
        QVERIFY(bounds.max.x > 300 * kPoint && bounds.max.x < 301 * kPoint);
        QVERIFY(bounds.max.y > 400 * kPoint && bounds.max.y < 401 * kPoint);
    }

    void textBecomesOutlines() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        const auto reply = import(eps("/Helvetica findfont 72 scalefont setfont "
                                      "10 10 moveto (HI) show"));
        QVERIFY(reply);
        QCOMPARE(reply.value().value.value(u"total"_s).toInt(), 2);
        const geom::Bounds bounds = boundsOf(reply.value());
        const double tall = (bounds.max.y - bounds.min.y) / kPoint;
        QVERIFY2(tall > 48 && tall < 56, qPrintable(QString::number(tall)));
        QCOMPARE(notesOf(reply.value()), QStringList());
    }

    // The same line twice is what the file has, so that is what comes.
    void nothingIsJoinedOrDropped() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        const auto reply = import(eps("10 10 moveto 20 10 lineto stroke "
                                      "10 10 moveto 20 10 lineto stroke "
                                      "20 10 moveto 20 30 lineto stroke"));
        QVERIFY(reply);
        QCOMPARE(reply.value().value.value(u"total"_s).toInt(), 3);
    }

    void coloursStay() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        const auto reply = import(eps("1 0 0 setrgbcolor 0 0 moveto 9 9 lineto stroke "
                                      "0 0 1 setrgbcolor 5 0 moveto 9 5 lineto stroke"));
        QVERIFY(reply);
        QStringList names;
        for (const QJsonValue& layer : reply.value().value.value(u"layers"_s).toArray())
            names << layer[u"name"_s].toString();
        names.sort();
        QCOMPARE(names, (QStringList{u"#0000ff"_s, u"#ff0000"_s}));
    }

    // Ghostscript drops the closing of what is only filled, and with it the last side. No side may
    // be missing or be added.
    void closedAndOpenStayApart_data() {
        QTest::addColumn<QByteArray>("drawing");
        QTest::addColumn<QString>("expected"); // how many sides, for each contour
        const auto row = [](const char* name, const char* drawing, const QString& expected) {
            QTest::newRow(name) << QByteArray(drawing) << expected;
        };
        const QString closed = u"3 closed"_s;
        const QString open = u"2 open"_s;
        row("filled", "corner closepath fill", closed);
        row("filled the other way", "corner closepath eofill", closed);
        row("filled without closing", "corner fill", open);
        row("filled the other way without closing", "corner eofill", open);
        row("ends meet", "corner 10 10 lineto fill", closed);
        row("ends meet and closed", "corner 10 10 lineto closepath fill", closed);
        // By 0.007 mm.
        row("ends nearly meet", "corner 10.02 10 lineto fill", u"3 open"_s);
        row("ends nearly meet and closed", "corner 10.02 10 lineto closepath fill", u"4 closed"_s);
        row("ends of a curve meet", "10 10 moveto 40 10 40 30 10 10 curveto fill", u"1 closed"_s);
        row("ends of a curve do not meet", "10 10 moveto 40 10 40 30 10 30 curveto fill",
            u"1 open"_s);
        row("closed and open in one", "corner closepath small fill", closed + u", 2 open"_s);
        row("open and closed in one", "corner small closepath fill", u"2 open, 3 closed"_s);
        row("three in one",
            "corner closepath small 60 60 moveto 70 60 lineto 70 70 lineto "
            "closepath eofill",
            u"3 closed, 2 open, 3 closed"_s);
        row("a point after it", "corner closepath 70 70 moveto fill", closed);
        row("turned", "gsave 30 rotate 0.3 0.7 scale corner fill corner closepath fill grestore",
            open + u", 3 closed"_s);
        row("one after the other", "corner fill corner closepath fill corner fill",
            u"2 open, 3 closed, 2 open"_s);
        row("own names",
            "/f {fill} bind def /h {closepath} bind def /g /eofill load def "
            "corner f corner h f corner g corner h g",
            u"2 open, 3 closed, 2 open, 3 closed"_s);
        row("own names like those used here",
            "/x 1 def /open 2 def /looks 3 def /pdfmark {cleartomark} def corner fill "
            "x 1 ne open 2 ne or looks 3 ne or {nonsense} if corner closepath fill",
            open + u", 3 closed"_s);
        row("nothing stays behind",
            "corner fill corner closepath small fill count 0 ne {nonsense} "
            "if corner closepath fill",
            u"2 open, 3 closed, 2 open, 3 closed"_s);
        row("a box", "10 10 30 20 rectfill", u"4 closed"_s);
        // The value of the name is put into the procedure, not looked up when it runs.
        row("taken by value", "/f {corner //fill corner //eofill corner //stroke} def f",
            u"2 open, 2 open, 2 open"_s);
        row("loaded into an array",
            "/f [/corner cvx /closepath cvx /fill load /corner cvx /stroke load] cvx def f",
            u"3 closed, 2 open"_s);
        // Bound to the operator, whatever the name means later.
        row("bound", "/f {corner fill} bind def /fill {nonsense} def f", open);
        row("bound and used by its new meaning",
            "/f {{fill} exec} bind def /fill {f} bind def corner fill corner closepath fill",
            open + u", 3 closed"_s);
        row("bound in a packed one",
            "true setpacking /f {{fill} exec stroke} bind def /g {//f exec} bind def "
            "false setpacking /fill {f} def /stroke {} def corner fill corner closepath g",
            open + u", 3 closed"_s);
        row("bound after a new meaning",
            "/fill {eofill 1 pop} def /f {fill} bind def /eofill {nonsense} def "
            "/eofill {systemdict /newpath get exec} def corner f corner stroke",
            open);
        row("binding by a bound name",
            "/b {bind def} bind def /f {fill} b /bind {nonsense} def /g {fill} b "
            "/fill {nonsense} def corner f corner g",
            open + u", 2 open"_s);
        row("bound and containing itself",
            "/f {0 pop {corner fill} exec} def /f load 0 /f load put /f load 1 {pop} put "
            "/f load bind pop /g {{f} pop corner fill} bind def /fill {nonsense} def g f",
            open + u", 2 open"_s);
        row("bound very deep",
            "/f {corner fill} def 1 1 3000 {pop [/f load /exec cvx] cvx /f exch def} for "
            "/f load bind pop corner fill",
            open);
        const char* const form = "/F << /FormType 1 /BBox [0 0 100 100] /Matrix [1 0 0 1 5 5] "
                                 "/PaintProc {begin corner fill corner closepath fill end} "
                                 "/corner /corner load >> def ";
        row("form", (QByteArray(form) + "F execform").constData(), open + u", 3 closed"_s);
        row("form taken by value", (QByteArray(form) + "/f {F //execform} def f").constData(),
            open + u", 3 closed"_s);
        row("form in a form",
            (QByteArray(form) + "<< /FormType 1 /BBox [0 0 100 100] /Matrix [1 0 0 1 5 5] "
                                "/PaintProc {pop F execform corner stroke} >> execform")
                .constData(),
            open + u", 3 closed, 2 open"_s);
        row("user path", "{0 0 99 99 setbbox 10 10 moveto 40 10 lineto 40 30 lineto} ufill", open);
        row("user path closed",
            "{0 0 99 99 setbbox 10 10 moveto 40 10 lineto 40 30 lineto closepath} ueofill", closed);
        row("user path in the short form", "[[0 0 99 99 10 10 40 10 40 30] <00010303>] ufill",
            open);
        row("user path in the short form closed",
            "[<9520000A 0000 0000 0063 0063 000a 000a 0028 000a 0028 001e> <000103030A>] ueofill",
            closed);
        // Ghostscript paints these in other ways, or leaves out a part of them.
        row("a box without its last side",
            "10.0037 10.0063 moveto 40.0121 10.0063 lineto 40.0121 30.0042 lineto "
            "10.0037 30.0042 lineto fill",
            u"3 open"_s);
        row("a place without a length far away", "corner 90 90 moveto 90 90 lineto fill", open);
        row("a line there and back", "10 10 moveto 20 10 lineto fill", u"1 open"_s);
        row("clipped", "0 0 20 20 rectclip corner fill", open);
        row("on after a closing", "corner closepath 20 20 lineto 30 5 lineto fill",
            closed + u", 2 open"_s);
        row("in a letter that draws a form",
            (QByteArray(form) +
             "/T 8 dict def T begin /FontType 3 def /FontMatrix [1 0 0 1 0 0] def "
             "/FontBBox [0 0 0 0] def /Encoding 256 array def "
             "0 1 255 {Encoding exch /A put} for /BuildChar {pop pop 0 0 0 0 99 99 setcachedevice "
             "F execform corner fill} def end /T T definefont setfont 50 50 moveto (A) show")
                .constData(),
            open + u", 3 closed, 2 open"_s);
        // What goes past the marks is closed: a side too many is better than one that is lost.
        row("closed under the full names", "corner systemdict /closepath get exec fill", closed);
        row("filled under the full name", "corner closepath systemdict /fill get exec", closed);
        row("drawn", "corner closepath stroke", closed);
        row("drawn and open", "corner stroke", open);
        // So several programs write every closed contour.
        row("drawn and ends meet", "corner 10 10 lineto stroke", closed);
        row("drawn and ends nearly meet", "corner 10.02 10 lineto stroke", u"3 open"_s);
        row("drawn there and back",
            "10 10 moveto 40 10 lineto stroke 40 10 moveto 10 10 lineto "
            "stroke",
            u"1 open, 1 open"_s);
    }
    void closedAndOpenStayApart() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        QFETCH(const QByteArray, drawing);
        QFETCH(const QString, expected);
        const QByteArray shapes = "/corner {10 10 moveto 40 10 lineto 40 30 lineto} bind def "
                                  "/small {30 12 moveto 35 12 lineto 35 16 lineto} bind def ";
        QCOMPARE(sidesIn(shapes + drawing), expected);
    }

    // Ghostscript alone makes one line of those in the same direction, and is up to 0.0025 mm off.
    void nodesStay() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        const std::vector<geom::Vec2> given{{4000.123, 7000.456},  {4010.123, 7000.456},
                                            {4010.223, 7000.456},  {4090.5, 7000.456},
                                            {4090.501, 7000.789},  {4090.501, 7100.001},
                                            {4050.0625, 7050.001}, {4000.123, 7000.556}};
        QByteArray drawing;
        for (const geom::Vec2 p : given)
            drawing += QByteArray::number(p.x, 'f', 4) + ' ' + QByteArray::number(p.y, 'f', 4) +
                       (drawing.isEmpty() ? " moveto " : " lineto ");
        for (const char* const paint : {"stroke", "fill", "eofill"}) {
            Session session(m_registry, hobel::test::emptyProject());
            QVERIFY(session.run(
                u"project.import"_s,
                {{u"sheet"_s, u"s1"_s}, {u"file"_s, write(u"in.eps"_s, eps(drawing + paint))}},
                Author::Mcp));
            const auto contours = contoursIn(session.project());
            QCOMPARE(contours.size(), std::size_t(1));
            QVERIFY(!contours[0].closed());
            QCOMPARE(contours[0].segments().size(), given.size() - 1);
            double worst = geom::distance(contours[0].start(), given[0] * (25.4 / 72.0));
            for (std::size_t i = 1; i < given.size(); ++i)
                worst = std::max(worst, geom::distance(contours[0].segments()[i - 1].end(),
                                                       given[i] * (25.4 / 72.0)));
            // PostScript itself counts with seven digits.
            QVERIFY2(worst < 0.0004, qPrintable(QString::number(worst)));
        }
    }

    // Ghostscript writes some forms once and then only where they are used.
    void formsAreEverywhere() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        const QByteArray form = "/F << /FormType 1 /BBox [0 0 100 100] /Matrix [1 0 0 1 0 0] "
                                "/PaintProc { pop 0 0 moveto 72 0 lineto 0 72 lineto stroke } "
                                ">> def ";
        const QByteArray letter =
            "/F 8 dict def F begin /FontType 3 def /FontMatrix [1 0 0 1 0 0] def "
            "/FontBBox [0 0 0 0] def /Encoding 256 array def "
            "0 1 255 { Encoding exch /A put } for /BuildChar { pop pop 0 0 0 0 99 99 "
            "setcachedevice 0 0 moveto 72 0 lineto 0 72 lineto fill } def end "
            "/T F definefont pop /T findfont setfont ";
        for (const auto& [before, use] : {std::pair(form, QByteArray("F execform")),
                                          std::pair(letter, QByteArray("0 0 moveto (A) show"))}) {
            Session session(m_registry, hobel::test::emptyProject());
            QByteArray drawing = before;
            for (const char* const place : {"0 0", "144 0", "0 288", "0 0"})
                drawing += "gsave " + QByteArray(place) + " translate " + use + " grestore ";
            QVERIFY(
                session.run(u"project.import"_s,
                            {{u"sheet"_s, u"s1"_s}, {u"file"_s, write(u"in.eps"_s, eps(drawing))}},
                            Author::Mcp));
            const auto contours = contoursIn(session.project());
            QCOMPARE(contours.size(), std::size_t(4));
            const std::array<geom::Vec2, 4> places{{{0, 0}, {50.8, 0}, {0, 101.6}, {0, 0}}};
            for (std::size_t i = 0; i < places.size(); ++i)
                QVERIFY(geom::distance(contours[i].start(), places[i]) < 0.01);
        }
    }

    // With metres for a point, what is 0.1 mm there must neither be lost nor count as the same.
    void smallDrawingsAreExact() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        Session session(m_registry, hobel::test::emptyProject());
        const QByteArray drawing = "0.1 0.1 moveto 0.3 0.1 lineto 0.3001 0.1 lineto "
                                   "0.3001 0.3 lineto 0.1 0.1001 lineto stroke";
        QVERIFY(session.run(u"project.import"_s,
                            {{u"sheet"_s, u"s1"_s},
                             {u"file"_s, write(u"in.eps"_s, eps(drawing))},
                             {u"units"_s, u"m"_s}},
                            Author::Mcp));
        const auto contours = contoursIn(session.project());
        QCOMPARE(contours.size(), std::size_t(1));
        QVERIFY(!contours[0].closed());
        QCOMPARE(contours[0].segments().size(), std::size_t(4));
        // At the size it has in the file, Ghostscript would count in steps of 0.04 mm.
        const std::array<geom::Vec2, 5> places{
            {{100, 100}, {300, 100}, {300.1, 100}, {300.1, 300}, {100, 100.1}}};
        QVERIFY(geom::distance(contours[0].start(), places[0]) < 0.001);
        for (std::size_t i = 1; i < places.size(); ++i)
            QVERIFY(geom::distance(contours[0].segments()[i - 1].end(), places[i]) < 0.001);
    }

    // Such drawings are magnified for Ghostscript. With finer dots instead it leaves out letters.
    void smallLettersAreThere() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        Session session(m_registry, hobel::test::emptyProject());
        const QByteArray drawing = "/Helvetica findfont 0.4 scalefont setfont 0.1 0.1 moveto "
                                   "(Li) show 0.1 0.05 moveto 0.5 0.05 lineto stroke";
        QVERIFY(session.run(u"project.import"_s,
                            {{u"sheet"_s, u"s1"_s},
                             {u"file"_s, write(u"in.eps"_s, eps(drawing))},
                             {u"units"_s, u"m"_s}},
                            Author::Mcp));
        std::vector<std::size_t> sides;
        for (const geom::Contour& contour : contoursIn(session.project()))
            sides.push_back(contour.segments().size());
        QCOMPARE(sides, (std::vector<std::size_t>{6, 4, 4, 1}));
    }

    // What is small in points is smaller than a dot of the rough version, and is not in its bounds.
    // In a larger unit it is a part of the drawing like any other.
    void smallThingsOutsideOfTheRest_data() {
        QTest::addColumn<QByteArray>("drawing");
        QTest::addColumn<QString>("units");
        QTest::addColumn<int>("contours");
        const QByteArray line = "0 0 moveto 10 0 lineto stroke ";
        const QByteArray holes = "1 2 9 { 5 .06 0 360 arc fill } for";
        QTest::newRow("alone") << QByteArray("3 3 .05 0 360 arc fill") << u"inch"_s << 1;
        QTest::newRow("holes, inch") << line + holes << u"inch"_s << 6;
        QTest::newRow("holes, cm") << line + holes << u"cm"_s << 6;
        QTest::newRow("holes, m") << line + holes << u"m"_s << 6;
        QTest::newRow("letters")
            << QByteArray("0 0 moveto 3 0 lineto stroke /Helvetica findfont .05 scalefont setfont "
                          "1 2.5 moveto (Hello) show")
            << u"m"_s << 8;
        // So far from the middle of the rough version, one alone is less than its steps.
        QTest::newRow("moved in small steps")
            << QByteArray("0 0 moveto 1 0 lineto stroke 40 { .1 0 translate } repeat "
                          "0 0 moveto .1 0 lineto .1 .1 lineto stroke")
            << u"inch"_s << 2;
        // In points they are lost only if they are further out than the margin of the page.
        QTest::newRow("holes far away")
            << QByteArray("0 0 moveto 100 0 lineto stroke "
                          "0 1 4 { 20 mul 10 add 52 .1 0 360 arc fill } for")
            << QString() << 6;
        // Letters of a font are painted in ways of their own.
        const QByteArray font = "0 0 moveto 100 0 lineto stroke "
                                "/Helvetica findfont .05 scalefont setfont 300 400 moveto ";
        for (const auto& [name, shows] :
             {std::pair("show", "(ll) show"), std::pair("ashow", "300 200 (ll) ashow"),
              std::pair("widthshow", "300 200 108 (ll) widthshow"),
              std::pair("awidthshow", "100 0 108 200 200 (ll) awidthshow"),
              std::pair("kshow", "{ pop pop 300 200 rmoveto } (ll) kshow"),
              std::pair("xshow", "(ll) [300 0] xshow"), std::pair("yshow", "(ll) [300 0] yshow"),
              std::pair("xyshow", "(ll) [300 200 0 0] xyshow"),
              std::pair("glyphshow", "/l glyphshow 700 500 moveto /l glyphshow"),
              std::pair("in a procedure", "/S { show } bind def (ll) S"),
              std::pair("of a font that is only outlined",
                        "currentfont dup length dict begin { 1 index /FID ne { def } { pop pop } "
                        "ifelse } forall /PaintType 2 def /StrokeWidth 1 def currentdict end "
                        "/O exch definefont setfont (ll) show")})
            QTest::newRow(name) << font + shows << QString() << 3;
        // What follows finds the operands and the state as it would without the measuring.
        QTest::newRow("a procedure that uses what lies below")
            << font + "300 200 { pop pop 2 copy rmoveto } (ll) kshow rlineto stroke" << QString()
            << 4;
        // Both ends of these are where the rest is, one letter between them is not.
        const QByteArray back = font + "50 0 moveto ";
        QTest::newRow("xshow, there and back")
            << back + "(lll) [300 -300 0] xshow" << QString() << 4;
        QTest::newRow("yshow, there and back")
            << back + "(lll) [400 -400 0] yshow" << QString() << 4;
        QTest::newRow("xyshow, there and back")
            << back + "(lll) [300 400 -300 -400 0 0] xyshow" << QString() << 4;
        QTest::newRow("kshow, there and back")
            << back + "/n 1 def { pop pop 300 n mul 400 n mul rmoveto /n -1 def } (lll) kshow"
            << QString() << 4;
        QTest::newRow("show in the procedure of kshow")
            << font + "{ pop pop (l) show 300 200 rmoveto } (ll) kshow" << QString() << 4;
        // The place is no whole number of points: the box of the letter and its outline are
        // rounded in different ways.
        const QByteArray drawn =
            "0 0 moveto 100 0 lineto stroke /D << /FontType 3 /FontMatrix [.01 0 0 .01 0 0] "
            "/FontBBox [0 0 100 100] /Encoding 256 array 0 1 255 { 1 index exch /a put } for "
            "/BuildChar { pop pop 100 0 0 0 100 100 setcachedevice 0 0 moveto 90 0 lineto "
            "90 90 lineto fill } >> definefont .05 scalefont setfont ";
        QTest::newRow("a letter drawn by a procedure")
            << drawn + "300.3 400 moveto (a) show" << QString() << 2;
        QTest::newRow("letters drawn by a procedure")
            << drawn + "300 200 300 400 moveto (aaa) ashow" << QString() << 4;
        // One that is chosen by its number has no name that a code could stand for.
        const QByteArray numbered =
            "0 0 moveto 100 0 lineto stroke /K << /CIDFontType 1 /CIDFontName /K /CIDSystemInfo "
            "<< /Registry (Adobe) /Ordering (Identity) /Supplement 0 >> /FontMatrix "
            "[.01 0 0 .01 0 0] /FontBBox [0 0 100 100] /BuildGlyph { pop pop 100 0 0 0 100 100 "
            "setcachedevice 0 0 moveto 90 0 lineto 90 90 lineto fill } >> /CIDFont defineresource "
            ".05 scalefont setfont 300 400 moveto 768 glyphshow";
        QTest::newRow("a letter by its number") << numbered << QString() << 2;
        // The procedure of the letter may use any name.
        QByteArray named = drawn;
        named.replace("{ pop pop 100", "{ pop pop /w 5 def 100");
        named.replace(".05 scalefont setfont",
                      "pop /C << /FontType 0 /FontMatrix [1 0 0 1 0 0] /WMode 0 /FMapType 2 "
                      "/Encoding [0 0] /FDepVector [/D findfont] >> definefont .05 scalefont "
                      "setfont");
        QTest::newRow("names of the procedure of a letter")
            << named + "300 400 moveto <0061> show" << QString() << 2;
        QTest::newRow("names of the procedure of a letter, spread")
            << named + "300 200 300 400 moveto <006100610061> ashow" << QString() << 4;
        // What the procedure paints while its letter is measured lies nowhere in the drawing.
        QByteArray moved = named;
        moved.replace("/w 5 def 100 0 0 0 100 100 setcachedevice", "100 0 setcharwidth");
        moved.replace(".05 scalefont setfont", "[3 0 0 3 -900 -900] makefont setfont");
        QTest::newRow("a short line beside letters of a moved font")
            << moved + "600 700 moveto <0061> show 800 800 moveto 800.01 800 lineto stroke"
            << QString() << 3;
        // Its outline comes down to a single point, and still it is no blank.
        QTest::newRow("a dot") << font + "(.) show" << QString() << 2;
        QTest::newRow("a dot by its name") << font + "/period glyphshow" << QString() << 2;
        QTest::newRow("a dot far behind a letter")
            << font + "(l" + QByteArray(400, ' ') + ".) show" << QString() << 3;
        QTest::newRow("a dot beside large letters")
            << font + "/Helvetica findfont 9000 scalefont setfont (l) show /Helvetica findfont "
                      ".05 scalefont setfont -300 -400 moveto (.) show"
            << QString() << 3;
        // The numbers may stand in a procedure.
        QTest::newRow("xshow with a procedure for its numbers")
            << back + "(lll) {300 -300 0} xshow" << QString() << 4;
        // Both ends of the text are known, but not what is between them.
        const QByteArray widths =
            "0 0 moveto 100 0 lineto stroke /Helvetica findfont dup length dict begin "
            "{ 1 index /FID eq { pop pop } { def } ifelse } forall "
            "/Metrics << /l 6000000 /n -6000000 >> def currentdict end "
            "/Far exch definefont .05 scalefont setfont 50 0 moveto ";
        QTest::newRow("a font that goes far away and back")
            << widths + "(ln) show" << QString() << 3;
        // The matrix of only one of several fonts moves its letters away.
        const QByteArray several =
            "0 0 moveto 100 0 lineto stroke /Two << /FontType 0 /FontMatrix [1 0 0 1 0 0] /WMode 0 "
            "/FMapType 2 /Encoding [0 1] /FDepVector [/Helvetica findfont /Helvetica findfont "
            "[1 0 0 1 6000 8000] makefont] >> definefont .05 scalefont setfont 50 0 moveto ";
        QTest::newRow("one font of several that is moved away")
            << several + "<006C016C006C> show" << QString() << 4;
        // What Ghostscript clips the letter to, does not move with it.
        QByteArray boxed = drawn;
        boxed.replace(".05 scalefont setfont", "[3 0 0 3 300 400] makefont setfont");
        QTest::newRow("a letter drawn by a procedure in a font that is moved away")
            << boxed + "50 0 moveto (aa) show" << QString() << 3;
        QByteArray boxedTwice = boxed;
        boxedTwice.replace("100 100 setcachedevice", "100 100 0 -100 50 100 setcachedevice2");
        QTest::newRow("the same with a box for two ways of writing")
            << boxedTwice + "50 0 moveto (aa) show" << QString() << 3;
        QByteArray boundTwice = boxedTwice;
        boundTwice.replace("90 90 lineto fill }", "90 90 lineto fill } bind");
        QTest::newRow("the same in a bound procedure")
            << boundTwice + "50 0 moveto (aa) show" << QString() << 3;
        QByteArray boxedOne = named;
        boxedOne.replace("[/D findfont]", "[/D findfont [1 0 0 1 6000 8000] makefont]");
        QTest::newRow("the same as one of several fonts")
            << boxedOne + "50 0 moveto <00610061> show" << QString() << 3;
        QByteArray boxedNumber = numbered;
        boxedNumber.replace(".05 scalefont setfont 300 400",
                            "[3 0 0 3 300 400] makefont setfont 50 0");
        QTest::newRow("a letter by its number in a font that is moved away")
            << boxedNumber << QString() << 2;
        // The procedure of a letter closes a dictionary that is not its own, or leaves something.
        QByteArray ending = named;
        ending.replace("90 90 lineto fill }", "90 90 lineto fill end } bind");
        QTest::newRow("a letter with an end too many")
            << "5 dict begin " + ending + "300 200 300 400 moveto <0061> ashow" << QString() << 2;
        QByteArray leaving = named;
        leaving.replace("90 90 lineto fill }", "90 90 lineto fill mark } bind");
        QTest::newRow("a letter that leaves a mark")
            << leaving + "300 200 300 400 moveto <0061> ashow" << QString() << 2;
        // Measuring one letter of a text goes into measuring the text. Each has to close what it
        // opened, or the "end" of the file closes that, and names of the file stay hidden.
        const QByteArray hiding = "/x 60000 def 5 dict begin /x 3 def ";
        const QByteArray outside = " end x 700 moveto 10 10 rlineto stroke";
        for (const auto& [name, shows] :
             {std::pair("ashow", ".1 0 (l) ashow"), std::pair("widthshow", "1 0 108 (l) widthshow"),
              std::pair("awidthshow", "1 0 108 1 0 (l) awidthshow"),
              std::pair("kshow", "{ pop pop } (ll) kshow"), std::pair("xshow", "(l) [0] xshow"),
              std::pair("yshow", "(l) [0] yshow"), std::pair("xyshow", "(l) [0 0] xyshow")})
            QTest::newRow((QByteArray("the dictionary of the file ends after ") + name).constData())
                << font + hiding + shows + outside << QString()
                << (QByteArray(name) == "kshow" ? 4 : 3);
        QTest::newRow("the dictionary of the file ends after show with other widths")
            << widths + hiding + "(ln) show" + outside << QString() << 4;
        // Here it is not the matrix of the letter's own font that moves it.
        QByteArray boxedAll = named;
        boxedAll.replace(".05 scalefont setfont", "[3 0 0 3 300 400] makefont setfont");
        QTest::newRow("letters drawn by a procedure, all of the fonts moved away")
            << boxedAll + "50 0 moveto <00610061> show" << QString() << 3;
        QByteArray boxedSet = named;
        boxedSet.replace("/FontType 0 /FontMatrix [1 0 0 1 0 0]",
                         "/FontType 0 /FontMatrix [1 0 0 1 6000 8000]");
        QTest::newRow("letters drawn by a procedure, moved by the font of fonts")
            << boxedSet + "50 0 moveto <00610061> show" << QString() << 3;
        QByteArray boxedCodes = numbered;
        boxedCodes.replace(".05 scalefont setfont 300 400 moveto 768 glyphshow",
                           "pop /X /Identity-H [/K] composefont [3 0 0 3 300 400] makefont setfont "
                           "50 0 moveto <00610062> show");
        QTest::newRow("letters by their numbers in a font of fonts that is moved away")
            << boxedCodes << QString() << 3;
        // Such a procedure tells a letter's width, as Metrics do, and gets ten numbers and a name.
        QByteArray telling = widths;
        telling.replace("/Metrics << /l 6000000 /n -6000000 >> def",
                        "/CDevProc { /l eq { 6000000 } { -6000000 } ifelse "
                        "11 1 roll 10 -1 roll pop } def");
        QTest::newRow("a font with a procedure for its widths")
            << telling + "(ln) show" << QString() << 3;
        // Measuring that is broken off, many times, must not count for what comes after it.
        QByteArray stopping = named;
        stopping.replace("0 0 moveto 90 0 lineto", "stop 0 0 moveto 90 0 lineto");
        QTest::newRow("after letters that break off")
            << stopping +
                   "20 { { 300 200 300 400 moveto <00610061> ashow } stopped { clear } if } "
                   "repeat " +
                   font + hiding + ".1 0 (l) ashow" + outside
            << QString() << 4;
        // The procedure of a letter may take another font before it gives the box.
        QByteArray wrapping = boxed;
        wrapping.replace("{ pop pop 100", "{ pop pop /Helvetica findfont 9 scalefont setfont 100");
        QTest::newRow("a letter of a moved font that takes another font")
            << wrapping + "50 0 moveto (aa) show" << QString() << 3;
        // It fails, and what the file defines then must not land among the names used here.
        for (const char* show : {"show", "glyphshow"})
            QTest::newRow((QByteArray(show) + " without anything to show").constData())
                << font + "clear { " + show +
                       " } stopped { clear } if /pages 5 def /counts 6 def /l 7 def (l) show"
                << QString() << 2;
        QTest::newRow("a font that is moved away")
            << QByteArray("0 0 moveto 100 0 lineto stroke /Helvetica findfont "
                          "[.05 0 0 .05 300 400] makefont setfont 50 0 moveto (l) show")
            << QString() << 2;
    }
    void smallThingsOutsideOfTheRest() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        QFETCH(const QByteArray, drawing);
        QFETCH(const QString, units);
        QFETCH(const int, contours);
        Session session(m_registry, hobel::test::emptyProject());
        QJsonObject arguments{{u"sheet"_s, u"s1"_s}, {u"file"_s, write(u"in.eps"_s, eps(drawing))}};
        if (!units.isEmpty())
            arguments.insert(u"units"_s, units);
        const auto reply = session.run(u"project.import"_s, arguments, Author::Mcp);
        QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message));
        QCOMPARE(int(contoursIn(session.project()).size()), contours);
    }

    // Letters that a procedure draws, in a font of fonts. They are measured in a much larger size,
    // which must not count as the size of the drawing: its dots would be too coarse.
    void textDrawnByAProcedureIsExact() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        const auto reply = import(
            eps("10 10 moveto 20 30 lineto stroke /D << /FontType 3 /FontMatrix [.01 0 0 .01 0 0] "
                "/FontBBox [0 0 100 100] /Encoding 256 array 0 1 255 { 1 index exch /a put } for "
                "/BuildChar { pop pop 100 0 0 0 100 100 setcachedevice 0 0 moveto 90 0 lineto "
                "90 90 lineto fill } >> definefont pop /C << /FontType 0 /FontMatrix [1 0 0 1 0 0] "
                "/WMode 0 /FMapType 2 /Encoding [0 0] /FDepVector [/D findfont] >> definefont "
                "24 scalefont setfont 40 700 moveto <" +
                QByteArray("0061").repeated(50) + "> show"));
        QVERIFY(reply);
        QCOMPARE(notesOf(reply.value()), QStringList());
    }

    // The magnification has to be there once, whatever the file does to its page.
    void sizeStays_data() {
        QTest::addColumn<QByteArray>("before");
        QTest::addColumn<QString>("units");
        QTest::addColumn<double>("times");
        const QByteArray again = "currentpagedevice setpagedevice ";
        QTest::newRow("the same page again, cm") << again << u"cm"_s << 1.0;
        QTest::newRow("the same page again, inch") << again << u"inch"_s << 1.0;
        QTest::newRow("a changed copy")
            << QByteArray("currentpagedevice dup length dict copy dup /Install [ { 2 2 scale } "
                          "/exec load currentpagedevice /Install get /exec load ] cvx put "
                          "setpagedevice ")
            << u"cm"_s << 2.0;
        QTest::newRow("in systemdict")
            << QByteArray("systemdict begin << /Install { 2 2 scale } >> setpagedevice end ")
            << u"m"_s << 2.0;
        QTest::newRow("another page and back")
            << QByteArray("save << /Install { 2 2 scale } >> setpagedevice restore ") << u"m"_s
            << 1.0;
    }
    void sizeStays() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        QFETCH(const QByteArray, before);
        QFETCH(const QString, units);
        QFETCH(const double, times);
        const auto reply =
            import(eps(before + ".1 .1 moveto .4 .3 lineto stroke"), {{u"units"_s, units}});
        const double unit = units == u"m" ? 1000.0 : units == u"cm" ? 10.0 : 25.4;
        const double points = times * unit / kPoint;
        QCOMPARE(differs(reply, {{0.1 * points, 0.1 * points}, {0.4 * points, 0.3 * points}}, 0.02),
                 QString());
    }

    // Written downwards, a letter hangs from a place of its own and has a width of its own.
    void lettersBelowEachOther() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        const auto reply = import(eps(
            "/D << /FontType 3 /FontMatrix [.01 0 0 .01 0 0] /FontBBox [0 0 100 100] /Encoding 256 "
            "array 0 1 255 { 1 index exch /a put } for /BuildChar { pop pop 100 0 0 0 100 100 "
            "0 -100 50 100 setcachedevice2 0 0 moveto 90 0 lineto 90 90 lineto fill } >> "
            "definefont "
            "pop /C << /FontType 0 /FontMatrix [1 0 0 1 0 0] /WMode 1 /FMapType 2 /Encoding [0] "
            "/FDepVector [/D findfont [1 0 0 1 .2 .4] makefont] >> definefont 10 scalefont setfont "
            "50 60 moveto <00610061> show"));
        // The matrix of the font moves each by 2 and 4 points.
        QCOMPARE(differs(reply, {{47, 44}, {56, 63}}, 0.02), QString());
    }

    // Reckoned by hand: the place that a letter hangs from, turned as its fonts turn it, is where
    // the pen is, and the matrices of the fonts move the letter from there.
    void lettersOfTwoWaysOfWriting_data() {
        QTest::addColumn<QByteArray>("drawing");
        QTest::addColumn<geom::Bounds>("points");
        const QByteArray boxed = "100 0 0 0 100 100 0 -100 50 100 setcachedevice2 ";
        const auto letter = [](const QByteArray& before, const QByteArray& entry = {}) {
            return "/D << /FontType 3 /FontMatrix [.01 0 0 .01 0 0] /FontBBox [0 0 100 100] "
                   "/Encoding 256 array 0 1 255 { 1 index exch /a put } for " +
                   entry + " /BuildChar { pop pop " + before +
                   "0 0 moveto 90 0 lineto 90 90 lineto fill } >> definefont pop ";
        };
        const auto fonts = [](const char* name, int way, const QByteArray& font) {
            return QByteArray("/") + name + " << /FontType 0 /FontMatrix [1 0 0 1 0 0] /WMode " +
                   QByteArray::number(way) + " /FMapType 2 /Encoding [0] /FDepVector [" + font +
                   "] >> definefont ";
        };
        const QByteArray far = "/D findfont [1 0 0 1 60 80] makefont";
        const QByteArray show = "10 scalefont setfont 50 60 moveto <00610061> show";
        const geom::Bounds across{{650, 860}, {669, 869}};
        const geom::Bounds down{{645, 840}, {654, 859}};
        QTest::newRow("across") << letter(boxed) + fonts("C", 0, far) + show << across;
        QTest::newRow("downwards") << letter(boxed) + fonts("C", 1, far) + show << down;
        QTest::newRow("downwards, not moved") << letter(boxed) + fonts("C", 1, "/D findfont") + show
                                              << geom::Bounds{{45, 40}, {54, 59}};
        QTest::newRow("downwards, turned")
            << letter(boxed) + fonts("C", 1, "/D findfont [0 1 -1 0 60 80] makefont") + show
            << geom::Bounds{{651, 855}, {670, 864}};
        QTest::newRow("downwards, all mirrored")
            << letter(boxed) + fonts("C", 1, far) +
                   "[-10 0 0 10 0 0] makefont setfont 750 60 moveto <00610061> show"
            << geom::Bounds{{146, 840}, {155, 859}};
        QTest::newRow("downwards, a slanting way")
            << letter("100 0 0 0 100 100 -30 -200 -10 20 setcachedevice2 ") + fonts("C", 1, far) +
                   show
            << geom::Bounds{{648, 838}, {660, 867}};
        QTest::newRow("downwards, measured before")
            << letter(boxed) + fonts("C", 1, far) +
                   "10 scalefont setfont 50 60 moveto <00610061> stringwidth rmoveto "
                   "<00610061> show"
            << geom::Bounds{{645, 820}, {654, 839}};
        // The way of the outermost font counts.
        QTest::newRow("downwards in across")
            << letter(boxed) + fonts("I", 1, far) + "pop " + fonts("C", 0, "/I findfont") +
                   "10 scalefont setfont 50 60 moveto <000061000061> show"
            << across;
        QTest::newRow("across in downwards")
            << letter(boxed) + fonts("I", 0, far) + "pop " + fonts("C", 1, "/I findfont") +
                   "10 scalefont setfont 50 60 moveto <000061000061> show"
            << down;
        QTest::newRow("a box for one way, downwards")
            << letter("100 0 0 0 100 100 setcachedevice ") + fonts("C", 1, far) + show << across;
        QTest::newRow("a name of the file for it")
            << "/box /setcachedevice2 load def " + letter("100 0 0 0 100 100 0 -100 50 100 box ") +
                   fonts("C", 1, far) + show
            << down;
        const QByteArray alone = letter(boxed, "/WMode 1") + "/D findfont ";
        QTest::newRow("one font alone, downwards and moved")
            << alone + "[10 0 0 10 300 400] makefont setfont 50 60 moveto (aa) show"
            << geom::Bounds{{345, 440}, {354, 459}};
        QTest::newRow("one font alone, downwards")
            << alone + "10 scalefont setfont 50 60 moveto (aa) show"
            << geom::Bounds{{45, 40}, {54, 59}};
    }
    void lettersOfTwoWaysOfWriting() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        QFETCH(const QByteArray, drawing);
        QFETCH(const geom::Bounds, points);
        const auto reply = import(eps(drawing));
        // Ghostscript forgets the place that the letters hang from as well, and clips them away.
        QEXPECT_FAIL("one font alone, downwards", "The box is kept if the font is not moved",
                     Abort);
        QCOMPARE(differs(reply, points, 0.02), QString());
    }

    // What the clipping of the file hides is not missing. Rounded, the rough version shows some of
    // what lies just outside.
    void hiddenIsNotLeftOut_data() {
        QTest::addColumn<QByteArray>("drawing");
        QTest::newRow("beside the clip")
            << QByteArray(".3 .3 99.4 99.4 rectclip 99.9 10 5 5 rectfill "
                          "20 20 moveto 30 20 lineto 30 40 lineto fill");
        QTest::newRow("hatched box") << QByteArray(
            "20.3 20.3 30.4 30.4 rectclip 0 .7 100 { dup 0 moveto 100 lineto stroke } for");
        QTest::newRow("hatched circle")
            << QByteArray("50 50 20 0 360 arc clip newpath "
                          "0 .7 100 { dup 0 moveto 100 lineto stroke } for");
        // Many paths lie within a dot of the clip, none of them in it.
        QTest::newRow("lines that go on beside the clip")
            << QByteArray("0 0 100 100 rectclip 0 1 60 { /i exch def 100 i .05 mul add i moveto "
                          "0 .5 rlineto stroke } for 10 10 moveto 90 90 lineto stroke");
    }
    void hiddenIsNotLeftOut() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        QFETCH(const QByteArray, drawing);
        const auto reply = import(eps(drawing));
        QVERIFY(reply);
        QVERIFY(!notesOf(reply.value()).contains(u"left_out"_s));
    }

    // PostScript has 24 bits for a place, wherever the drawing begins. These are 0.4 mm off.
    void coarseIfItIsFarOut() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        const auto reply = import(eps("20001.0371 5000.5111 moveto 20004.0777 5000.5111 lineto "
                                      "20004.0777 5003.5333 lineto stroke"),
                                  {{u"units"_s, u"m"_s}});
        QVERIFY(reply);
        QVERIFY(notesOf(reply.value()).contains(u"coarse"_s));
    }

    // What the file does to its page itself counts, and the paths are still those of the file.
    void pageScaledByTheFile() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        for (const bool inMetres : {false, true}) {
            Session session(m_registry, hobel::test::emptyProject());
            const QByteArray drawing =
                "<< /Install { 2 3 scale } >> setpagedevice "
                "1 1 moveto 4 1 lineto 4 3 lineto fill 1 1 moveto 4 1 lineto 4 3 lineto stroke";
            QJsonObject arguments{{u"sheet"_s, u"s1"_s},
                                  {u"file"_s, write(u"in.eps"_s, eps(drawing))}};
            if (inMetres)
                arguments.insert(u"units"_s, u"m"_s);
            const auto reply = session.run(u"project.import"_s, arguments, Author::Mcp);
            QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message));
            const double unit = inMetres ? 1000.0 : kPoint;
            const auto contours = contoursIn(session.project());
            QCOMPARE(contours.size(), std::size_t(2));
            for (const geom::Contour& contour : contours) {
                QVERIFY(!contour.closed());
                QCOMPARE(contour.segments().size(), std::size_t(2));
                QVERIFY(geom::distance(contour.start(), geom::Vec2{2, 3} * unit) < 0.002);
                QVERIFY(geom::distance(contour.segments()[1].end(), geom::Vec2{8, 9} * unit) <
                        0.002);
            }
        }
    }

    // It would come in at a wrong place, or in part. These ways go around what keeps it.
    void movedPagesAreRefused_data() {
        QTest::addColumn<QByteArray>("before");
        QTest::addColumn<QByteArray>("after");
        QTest::addColumn<QByteArray>("afterNoMove");
        const QByteArray moves = "<< /PageOffset [300 300] >> systemdict /setpagedevice get exec ";
        QTest::newRow("to its end") << moves << QByteArray() << QByteArray();
        QTest::newRow("showpage") << moves << QByteArray(" showpage") << QByteArray(" showpage");
        QTest::newRow("quit") << moves << QByteArray(" quit") << QByteArray(" quit");
        QTest::newRow("showpage and quit")
            << moves << QByteArray(" showpage quit") << QByteArray(" showpage quit");
        QTest::newRow("an end of the page of its own")
            << "<< /EndPage { pop pop true } >> setpagedevice " + moves
            << QByteArray(" showpage quit") << QByteArray(" showpage quit");
        // At the end of the file all is in its place again.
        QTest::newRow("an end of its own, moved back")
            << "/was currentpagedevice /PageOffset get aload pop 2 array astore def "
               "<< /EndPage { pop pop true } >> setpagedevice " +
                   moves
            << QByteArray(" showpage << /PageOffset was >> systemdict /setpagedevice get exec")
            << QByteArray(" showpage");
    }
    void movedPagesAreRefused() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        QFETCH(const QByteArray, before);
        QFETCH(const QByteArray, after);
        QFETCH(const QByteArray, afterNoMove);
        const auto reply = import(eps(before + "10 10 moveto 20 30 lineto stroke" + after));
        QVERIFY(!reply);
        QCOMPARE(reply.error().code, u"converter_failed"_s);
        // The end of such a file is no reason by itself.
        QCOMPARE(differs(import(eps("<< /EndPage { exch pop 2 ne } >> setpagedevice "
                                    "10 10 moveto 20 30 lineto stroke" +
                                    afterNoMove)),
                         {{10, 10}, {20, 30}}, 0.0025),
                 QString());
    }

    // The final page is made to fit what is drawn, and has no dots for a box of 70 m then.
    void hugeBoxAroundLittle() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        QCOMPARE(differs(import(eps("{ -100000 -100000 100000 100000 setbbox 10 10 moveto "
                                    "20 30 lineto } ustroke")),
                         {{10, 10}, {20, 30}}, 0.0025),
                 QString());
    }

    // Their pen moves them far out of the final page.
    void flatOutlinedLetters() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        const QString sides =
            sidesIn("/Helvetica findfont dup length dict copy dup /FID undef dup /PaintType 2 put "
                    "dup /StrokeWidth 20 put /Thin exch definefont 40 scalefont setfont "
                    "[1 .3 3.1 .97 0 0] concat 10 10 moveto (Li) show");
        QCOMPARE(sides, u"6 closed, 4 closed, 4 closed"_s);
    }

    // The cell of a pattern and a letter that is only measured are painted, but not on the page.
    // Their places are other ones, and must not make the page large, as that rounds the drawing.
    void paintedElsewhere_data() {
        QTest::addColumn<QByteArray>("before");
        const QByteArray cell = "/PatternType 1 /TilingType 1 /BBox [0 0 10 10] /XStep 10 "
                                "/YStep 10 ";
        QTest::newRow("coloured pattern")
            << "<< " + cell +
                   "/PaintType 1 /PaintProc { pop 1 0 0 setrgbcolor 2 2 moveto 8 8 lineto "
                   "stroke } >> matrix makepattern setpattern";
        QTest::newRow("hatch without colour")
            << "<< " + cell +
                   "/PaintType 2 /PaintProc { pop 0 0 moveto 10 10 lineto stroke } >> matrix "
                   "makepattern [/Pattern /DeviceGray] setcolorspace 0 exch setcolor";
        const QByteArray font =
            "/Drawn << /FontType 3 /FontMatrix [.01 0 0 .01 0 0] /FontBBox [0 0 100 100] "
            "/Encoding 256 array 0 1 255 { 1 index exch /a put } for /BuildChar { pop pop "
            "100 0 0 0 100 100 setcachedevice 0 0 moveto 90 0 lineto 90 90 lineto fill } >> "
            "definefont 10 scalefont setfont ";
        QTest::newRow("measured letter") << font + "(abc) stringwidth pop pop";
    }
    void paintedElsewhere() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        QFETCH(const QByteArray, before);
        const auto reply = import(
            eps(before + " 10.123 10.377 moveto 60.123 10.377 lineto 60.123 60.611 lineto fill"));
        QCOMPARE(differs(reply, {{10.123, 10.377}, {60.123, 60.611}}, 0.002), QString());
        QVERIFY(!notesOf(reply.value()).contains(u"coarse"_s));
    }

    // Lines that are cut must not stand in for letters that are missing.
    void missingPathsBesideClippedOnes() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        const QByteArray clipped = "gsave 0 0 20 20 rectclip 0 1 4 { 2 mul 1 add dup 0 moveto "
                                   "50 lineto stroke } for grestore ";
        const QByteArray letters =
            "gsave /Helvetica findfont dup length dict copy dup /FID undef dup /PaintType 2 put "
            "dup /StrokeWidth 20 put /Thin exch definefont 40 scalefont setfont "
            "[1 .3 3.1 .97 0 0] concat 10 10 moveto (Li) show grestore";
        const auto count = [](const QString& sides) { return sides.split(u", "_s).size(); };
        const auto alone = count(sidesIn(letters));
        QCOMPARE(alone, 3);
        QCOMPARE(count(sidesIn(clipped + letters)), alone + 5);
    }

    // With units the drawing is magnified, which has to happen once and to end well.
    void ownInstallWithUnits_data() {
        QTest::addColumn<QByteArray>("drawing");
        QTest::newRow("taken back by restore")
            << QByteArray("save systemdict begin << /Install { 2 2 scale } >> setpagedevice end "
                          ".1 .1 moveto .4 .3 lineto stroke restore "
                          ".5 .5 moveto .8 .6 lineto stroke");
        QTest::newRow("ours twice")
            << QByteArray("<< /Install [ currentpagedevice /Install get /exec load "
                          "currentpagedevice /Install get /exec load ] cvx >> setpagedevice "
                          ".2 .2 moveto .8 .6 lineto stroke");
    }
    void ownInstallWithUnits() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        QFETCH(const QByteArray, drawing);
        const auto reply = import(eps(drawing), {{u"units"_s, u"cm"_s}});
        const double centimetre = 72.0 / 2.54;
        QCOMPARE(differs(reply,
                         {{.2 * centimetre, .2 * centimetre}, {.8 * centimetre, .6 * centimetre}},
                         0.002),
                 QString());
    }

    // With other dots less is drawn here, which stands for what Ghostscript leaves out.
    void missingPathsAreTold() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        const QByteArray lines = "10 10 moveto 20 30 lineto stroke "
                                 "currentpagedevice /HWResolution get 0 get 100 lt "
                                 "{ 5 { 10 10 moveto 20 30 lineto stroke } repeat } if";
        const auto reply = import(eps(lines));
        QVERIFY(reply);
        QCOMPARE(notesOf(reply.value()), QStringList{u"left_out"_s});
        QCOMPARE(reply.value().value.value(u"notes"_s)[0][u"count"_s].toInt(), 5);
        // Also where others lie just outside of a clip, and are not counted.
        const auto both =
            import(eps("gsave 0 0 100 100 rectclip 0 1 60 { .05 mul 100.05 add 10 moveto 0 .5 "
                       "rlineto stroke } for grestore " +
                       lines));
        QVERIFY(both);
        const qsizetype at = notesOf(both.value()).indexOf(u"left_out"_s);
        QVERIFY(at >= 0);
        QCOMPARE(both.value().value.value(u"notes"_s)[at][u"count"_s].toInt(), 5);
    }

    // Each holds the one before ten times, with so many others between that none is remembered. All
    // together they are a million, which "bind" itself does in seconds. What is put in front of it
    // here must give up in time.
    void proceduresInEachOther() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        const QByteArray drawing = "/p {10 10 moveto} def "
                                   "6 { 10 { 150 { 0 1 packedarray cvx } repeat /p load } repeat "
                                   "1510 packedarray cvx /p exch def } repeat "
                                   "/q {//p pop 10 10 moveto 20 30 lineto stroke} bind def q";
        QCOMPARE(differs(import(eps(drawing)), {{10, 10}, {20, 30}}, 0.0025), QString());
    }

    // Its bounds are the same after half a turn, and only its places tell that it is turned.
    void turnedForm() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        Session session(m_registry, hobel::test::emptyProject());
        const QByteArray drawing =
            "/F << /FormType 1 /BBox [-50 -50 100 100] /Matrix [1 0 0 1 0 0] /PaintProc { pop "
            "newpath 3 3 moveto 23 3 lineto 23 8 lineto 8 8 lineto 8 23 lineto 3 23 lineto stroke "
            "} >> def F execform gsave 26 26 translate 180 rotate F execform grestore "
            "2.5 2.5 moveto 60 60 lineto stroke";
        QVERIFY(session.run(u"project.import"_s,
                            {{u"sheet"_s, u"s1"_s}, {u"file"_s, write(u"in.eps"_s, eps(drawing))}},
                            Author::Mcp));
        const auto contours = contoursIn(session.project());
        QCOMPARE(contours.size(), std::size_t(3));
        QVERIFY(geom::distance(contours[0].start(), geom::Vec2{3, 3} * kPoint) < 0.001);
        QVERIFY(geom::distance(contours[1].start(), geom::Vec2{23, 23} * kPoint) < 0.001);
    }

    // What the first, rough version shows must be all that is drawn, and all of it in its size.
    void paintedInSteps_data() {
        QTest::addColumn<QByteArray>("drawing");
        QTest::addColumn<std::vector<geom::Vec2>>("starts"); // of the contours, in points
        // Each use is drawn at a place of its own. Such a form is not what the manual asks for, but
        // nothing of it may be lost without a word.
        QTest::newRow("a form that draws something else each time")
            << QByteArray("/n 0 def /F << /FormType 1 /BBox [0 0 999 999] /Matrix [1 0 0 1 0 0] "
                          "/PaintProc {pop /n n 100 add def n 0 translate corner stroke} >> def "
                          "F execform F execform F execform")
            << std::vector<geom::Vec2>{{110, 10}, {210, 10}, {310, 10}};
        // An operator that fails leaves the state of the graphics as it was.
        QTest::newRow("after a form that fails")
            << QByteArray("corner stroke 90 90 moveto 99 99 lineto stroke "
                          "/F << /FormType 1 /BBox [0 0 99 99] /Matrix [2 0 0 2 0 0] "
                          "/PaintProc {pop nonsense} >> def "
                          "{F execform} stopped {clear} if corner stroke")
            << std::vector<geom::Vec2>{{10, 10}, {90, 90}, {10, 10}};
        QTest::newRow("after a user path that fails")
            << QByteArray("gsave 2 2 scale {{0 0 99 99 setbbox 10 10 moveto (a) lineto} ufill} "
                          "stopped {clear} if grestore corner stroke")
            << std::vector<geom::Vec2>{{10, 10}};
        QTest::newRow("after a form that fails in a form")
            << QByteArray("/F << /FormType 1 /BBox [0 0 99 99] /Matrix [2 0 0 2 0 0] "
                          "/PaintProc {pop corner stroke nonsense} >> def "
                          "/G << /FormType 1 /BBox [0 0 999 999] /Matrix [1 0 0 1 5 5] "
                          "/PaintProc {pop {F execform} stopped {clear} if corner stroke} >> def "
                          "G execform corner stroke")
            << std::vector<geom::Vec2>{{25, 25}, {15, 15}, {10, 10}};
        // Then Ghostscript repeats the form instead of drawing it anew.
        QTest::newRow("a file that asks for forms to be kept")
            << QByteArray("/F << /FormType 1 /BBox [0 0 99 99] /Matrix [1 0 0 1 5 5] "
                          "/PaintProc {pop corner fill} >> def F execform "
                          "/UNROLLFORMS false def 50 0 translate F execform F execform")
            << std::vector<geom::Vec2>{{15, 15}, {65, 15}, {65, 15}};
        // Ghostscript writes such a line with a matrix of six digits, and on the large page of the
        // rough version that moves it by several points.
        QTest::newRow("a line under an uneven scale")
            << QByteArray("corner stroke 300 50 translate 1 0.5 scale "
                          "0 0 moveto 0 800 lineto stroke")
            << std::vector<geom::Vec2>{{10, 10}, {300, 50}};
        // The same for all that draws lines. The numbers are places before the uneven scale.
        const auto uneven = [](const char* name, const QByteArray& drawing) {
            QTest::newRow(name) << "corner stroke gsave 300 50 translate 1 0.5 scale " + drawing +
                                       " grestore corner stroke"
                                << std::vector<geom::Vec2>{{10, 10}, {300, 50}, {10, 10}};
        };
        uneven("a rectangle under an uneven scale", "0 0 7 800 rectstroke");
        uneven("rectangles in an array", "[0 0 7 800] rectstroke");
        uneven("a rectangle with a pen of its own", "0 0 7 800 [3 0 0 .1 0 0] rectstroke");
        uneven("a rectangle with a pen that has no size", "0 0 7 800 [0 0 0 0 0 0] rectstroke");
        uneven("a user path", "{0 0 7 800 setbbox 0 0 moveto 7 800 lineto} ustroke");
        uneven("a user path with a pen of its own",
               "{0 0 7 800 setbbox 0 0 moveto 7 800 lineto} [3 0 0 .1 0 0] ustroke");
        uneven("in a procedure that is bound",
               "/line {0 0 moveto 0 800 lineto stroke} bind def line");
        uneven("a line that leans", "1 0 3 1 0 0 6 array astore concat 0 0 moveto 9 800 lineto "
                                    "stroke");
        uneven("dashes", "[3 2] 0 setdash 0 0 moveto 0 800 lineto stroke");
        uneven("a line without a width", "0 setlinewidth 0 0 moveto 0 800 lineto stroke");
        uneven("a circle of a small unit", "100 100 scale 0 0 moveto 1 0 1 180 540 arc stroke");
        uneven("a path that is still there afterwards",
               "0 0 moveto 0 800 lineto gsave stroke grestore "
               "{currentpoint} stopped {(gone) print quit} if pop pop newpath");
        // After a line the path is gone and the scale is as before.
        QTest::newRow("two lines under one uneven scale")
            << QByteArray("300 50 translate 1 .5 scale 0 0 moveto 0 800 lineto stroke "
                          "10 20 moveto 0 800 lineto stroke")
            << std::vector<geom::Vec2>{{300, 50}, {310, 60}};
        // As many operands as without this are taken, whatever lies below them.
        QTest::newRow("operands below those of a rectangle")
            << QByteArray("[2 0 0 2 5 5] 20 30 40 50 rectstroke concat 0 0 moveto 9 9 lineto "
                          "stroke")
            << std::vector<geom::Vec2>{{20, 30}, {5, 5}};
        QTest::newRow("a rectangle that fails")
            << QByteArray("{(a) 20 30 40 rectstroke} stopped {clear} if corner stroke")
            << std::vector<geom::Vec2>{{10, 10}};
        QTest::newRow("a line where nothing has a size")
            << QByteArray("gsave 0 0 scale {0 0 moveto 5 5 lineto stroke} stopped {clear} if "
                          "grestore corner stroke")
            << std::vector<geom::Vec2>{{10, 10}};
        // What "bind" has settled stays, also behind numbers and other things that are no names.
        const auto bound = [](const char* name, const QByteArray& drawing, geom::Vec2 start) {
            QTest::newRow(name) << drawing << std::vector<geom::Vec2>{start};
        };
        bound("a bound rectangle, and then another meaning",
              "/r {20 30 40 50 rectstroke} bind def /rectstroke {pop pop pop pop} def r", {20, 30});
        bound("a bound user path, and then another meaning",
              "/r {1 setlinewidth {0 0 99 99 setbbox 10 10 moveto 40 10 lineto} ustroke} bind def "
              "/ustroke {pop} def r",
              {10, 10});
        bound("a bound line, and then another meaning",
              "/r {1 setlinewidth stroke} bind def /stroke {newpath} def corner r", {10, 10});
        bound("a bound filling, and then another meaning",
              "/r {.5 setgray fill} bind def /fill {newpath} def corner closepath r", {10, 10});
        bound("bound behind all kinds of things",
              "/r {true (a) 1.5 [null] pop pop pop pop {2 pop stroke} exec} bind def "
              "/stroke {newpath} def corner r",
              {10, 10});
        bound("bound and packed behind a number",
              "true setpacking /r {1 pop stroke} bind def false setpacking "
              "/stroke {newpath} def corner r",
              {10, 10});
        // Copied one by one that would be sixteen million.
        bound("bound and packed, each twice in the next",
              "/a {1 pop stroke} def 24 {/a true /a load dup /ifelse cvx 4 packedarray cvx def} "
              "repeat /r {a} bind def /a load bind /stroke {newpath} def corner exec",
              {10, 10});
        bound("a rectangle that calls the bound one",
              "/r {1 setlinewidth rectstroke} bind def /rectstroke {r 1 pop} def 20 30 40 50 "
              "rectstroke",
              {20, 30});
        // If one of these fails, its operands are still there, as many as before.
        bound("operands of a rectangle that failed",
              "7 (a) 20 30 40 {rectstroke} stopped {pop pop pop pop} if 7 eq {corner stroke} if",
              {10, 10});
        bound("operands of a user path that failed",
              "7 {0 0 99 99 setbbox 10 10 moveto (a) lineto} [1 0 0 1 0 0] {ustroke} stopped "
              "{pop pop} if 7 eq {corner stroke} if",
              {10, 10});
        bound("operands of a rectangle with an executable matrix that failed",
              "7 (a) 20 30 40 {1 0 0 1 0 0} {rectstroke} stopped "
              "{count 6 eq {clear corner stroke} if} if",
              {10, 10});
        // The path has been read already when its pattern fails.
        bound("operands of a user path whose pattern failed",
              "corner /P << /PatternType 1 /PaintType 1 /TilingType 1 /BBox [0 0 5 5] /XStep 5 "
              "/YStep 5 /PaintProc {pop stop} >> matrix makepattern def gsave P setpattern "
              "{0 0 99 99 setbbox 50 50 moveto 90 50 lineto} {ustroke} stopped grestore {pop} if "
              "stroke",
              {10, 10});
        // Without any operand it fails too, and then no dictionary of ours may stay open.
        for (const char* const name : {"rectstroke", "ustroke", "ufill", "ueofill"})
            bound(qPrintable(u"a dictionary after a failed "_s + QLatin1String(name)),
                  "5 dict begin /corner {20 20 moveto 60 20 lineto} def {" + QByteArray(name) +
                      "} stopped {clear} if end corner stroke",
                  {10, 10});
        // The copies of packed procedures are kept in the kind of memory that can hold them.
        bound("bound while global memory is in use",
              "true setpacking /p {1 pop {2 pop stroke} exec} def false setpacking "
              "true setglobal /p load bind false setglobal /q exch def /stroke {newpath} def "
              "corner q",
              {10, 10});
        // Nearly flat, so that the matrix of the pen has almost no inverse.
        uneven("a rectangle that is nearly flat",
               "[1 .6 3.0001 1.8002 0 0] concat 0 0 700 170 rectstroke");
        uneven("a rectangle that is flat", "[1 .6 3 1.8 0 0] concat 0 0 700 170 rectstroke");
        uneven("a line that is nearly flat",
               "[1 .6 3.0001 1.8002 0 0] concat 0 0 moveto 700 170 lineto stroke");
        uneven("a line under the full name of its operator",
               "0 0 moveto 0 800 lineto systemdict /stroke get exec");
        uneven("in a letter of the file",
               "/T 8 dict def T begin /FontType 3 def /FontMatrix [1 0 0 1 0 0] def "
               "/FontBBox [0 0 0 0] def /Encoding 256 array def 0 1 255 {Encoding exch /A put} for "
               "/BuildChar {pop pop 0 0 0 0 7 800 setcachedevice 0 0 moveto 7 800 lineto stroke} "
               "def end /T T definefont setfont 0 0 moveto (A) show");
        // A pen of 540 points. With the plain matrix of the page, it is one of 135800.
        QTest::newRow("a wide pen in small units")
            << QByteArray("gsave .004 dup scale 135800 setlinewidth 2500 2500 moveto 25000 10000 "
                          "lineto stroke grestore 20000 -30000 moveto 100 0 rlineto stroke")
            << std::vector<geom::Vec2>{{10, 10}, {20000, -30000}};
        QTest::newRow("a rectangle with a wide pen in small units")
            << QByteArray("gsave .004 dup scale 135800 setlinewidth 2500 2500 20000 9000 "
                          "rectstroke grestore 20000 -30000 moveto 100 0 rlineto stroke")
            << std::vector<geom::Vec2>{{10, 10}, {20000, -30000}};
        // By itself, as objects of one colour come together and not in the order of the file.
        bound("with a pattern under an uneven scale",
              "300 50 translate 1 .5 scale << /PatternType 1 /PaintType 1 /TilingType 1 /BBox [0 0 "
              "5 5] /XStep 5 /YStep 5 "
              "/PaintProc {pop 0 0 moveto 5 5 lineto stroke} >> matrix makepattern setpattern "
              "0 0 moveto 7 800 lineto stroke",
              {300, 50});
    }
    void paintedInSteps() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        QFETCH(const QByteArray, drawing);
        QFETCH(const std::vector<geom::Vec2>, starts);
        const QByteArray shapes = "/corner {10 10 moveto 40 10 lineto 40 30 lineto} bind def ";
        Session session(m_registry, hobel::test::emptyProject());
        QVERIFY(session.run(
            u"project.import"_s,
            {{u"sheet"_s, u"s1"_s}, {u"file"_s, write(u"in.eps"_s, eps(shapes + drawing))}},
            Author::Mcp));
        const auto contours = contoursIn(session.project());
        QCOMPARE(contours.size(), starts.size());
        for (std::size_t i = 0; i < starts.size(); ++i)
            QVERIFY2(geom::distance(contours[i].start(), starts[i] * kPoint) < 0.001,
                     qPrintable(QString::number(i)));
    }

    // Dashed lines come in as whole ones, and the user is told so.
    void dashesAreTold() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        for (const char* const drawing :
             {"10 10 moveto 40 10 lineto stroke", "20 30 40 50 rectstroke",
              "{0 0 99 99 setbbox 10 10 moveto 40 10 lineto} ustroke"}) {
            Session session(m_registry, hobel::test::emptyProject());
            const auto reply = session.run(
                u"project.import"_s,
                {{u"sheet"_s, u"s1"_s},
                 {u"file"_s, write(u"in.eps"_s, eps("[3 2] 0 setdash " + QByteArray(drawing)))}},
                Author::Mcp);
            QVERIFY(reply);
            QCOMPARE(notesOf(reply.value()), QStringList{u"dashed"_s});
        }
    }

    // The letters come from the font and not from the file, so they never pass the marks.
    void lettersAreClosed() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        for (const char* const drawing :
             {"(Li) show", "(Li) true charpath fill", "(Li) false charpath eofill"}) {
            const QString sides = sidesIn("/Helvetica findfont 40 scalefont setfont 10 10 moveto " +
                                          QByteArray(drawing));
            QCOMPARE(sides, u"6 closed, 4 closed, 4 closed"_s);
        }
    }

    void unitsCanBeGiven() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        const auto reply = import(eps("10 20 moveto 40 60 lineto stroke"), {{u"units"_s, u"mm"_s}});
        QVERIFY(reply);
        const geom::Bounds bounds = boundsOf(reply.value());
        QVERIFY(std::abs(bounds.min.x - 10) < 0.01 && std::abs(bounds.max.y - 60) < 0.01);
    }

    void pages() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        const QByteArray two = "%!PS-Adobe-3.0\n%%Pages: 2\n%%Page: 1 1\n"
                               "10 10 moveto 20 20 lineto stroke showpage\n%%Page: 2 2\n"
                               "-700 700 moveto 900 800 lineto stroke showpage\n%%EOF\n";
        const auto first = import(two);
        QCOMPARE(differs(first, {{10, 10}, {20, 20}}, 0.0025), QString());
        QCOMPARE(first.value().value.value(u"pages"_s).toInt(), 2);
        QCOMPARE(differs(import(two, {{u"page"_s, 2}}), {{-700, 700}, {900, 800}}, 0.0025),
                 QString());
        const auto third = import(two, {{u"page"_s, 3}});
        QVERIFY(!third);
        QCOMPARE(third.error().argument, u"page"_s);
        // The first page is larger, and "restore" must not bring back what is known about it. The
        // circle is smaller than a dot of the rough version, so it is found in no other way.
        const auto small = import("%!PS-Adobe-3.0\n%%Pages: 2\n0 0 moveto 1000 0 lineto "
                                  "1000 1000 lineto stroke showpage\nsave 10 10 moveto "
                                  "20 20 lineto stroke restore 500 500 .1 0 360 arc fill "
                                  "showpage\n%%EOF\n",
                                  {{u"page"_s, 2}});
        QCOMPARE(differs(small, {{10, 10}, {500.1, 500.1}}, 0.0025), QString());
        // The same where the file decides itself which pages come out, past what stands in for
        // "setpagedevice".
        const auto own = import("%!PS-Adobe-3.0\n%%Pages: 2\nsystemdict begin << /EndPage "
                                "{ exch pop 2 ne } >> setpagedevice end 0 0 moveto 1000 0 lineto "
                                "1000 1000 lineto stroke showpage\n10 10 moveto 20 20 lineto "
                                "stroke 500 500 .1 0 360 arc fill showpage\n%%EOF\n",
                                {{u"page"_s, 2}});
        QCOMPARE(differs(own, {{10, 10}, {500.1, 500.1}}, 0.0025), QString());
    }

    // A program that writes several pages keeps the real "showpage" with "bind", so that a drawing
    // placed on a page can then be kept from ending it.
    void pagesByABoundProcedure() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        const QByteArray two = "%!PS-Adobe-3.0\n%%Pages: 2\n/SP { showpage } bind def "
                               "/showpage { } def\n10 10 moveto 20 20 lineto stroke showpage SP\n"
                               "30 30 moveto 50 40 lineto stroke showpage SP\n%%EOF\n";
        const auto first = import(two);
        QCOMPARE(differs(first, {{10, 10}, {20, 20}}, 0.0025), QString());
        QCOMPARE(first.value().value.value(u"pages"_s).toInt(), 2);
        QCOMPARE(differs(import(two, {{u"page"_s, 2}}), {{30, 30}, {50, 40}}, 0.0025), QString());
    }

    // A small picture for Windows around it, as old programs wrote.
    void withPreview() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        const QByteArray inner = eps("10 10 moveto 20 30 lineto stroke");
        const auto number = [](qsizetype value) {
            QByteArray bytes;
            for (int i = 0; i < 4; ++i)
                bytes += char((value >> (8 * i)) & 0xff);
            return bytes;
        };
        const QByteArray picture(64, '\x07');
        const QByteArray file = "\xc5\xd0\xd3\xc6" + number(30) + number(inner.size()) + number(0) +
                                number(0) + number(30 + inner.size()) + number(picture.size()) +
                                "\xff\xff" + inner + picture;
        QCOMPARE(differs(import(file), {{10, 10}, {20, 30}}, 0.0025), QString());
    }

    void afterAnEndOfTransmission() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        QCOMPARE(differs(import("\x04" + eps("10 10 moveto 20 30 lineto stroke") + "\x04"),
                         {{10, 10}, {20, 30}}, 0.0025),
                 QString());
    }

    void nothingInIt() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        // As with the other formats, that is no error.
        const auto reply = import(eps(""));
        QVERIFY(reply);
        QCOMPARE(reply.value().value.value(u"total"_s).toInt(), 0);
        QCOMPARE(notesOf(reply.value()), QStringList{u"nothing_drawn"_s});
    }

    // The larger the drawing, the fewer dots fit into each millimetre of it.
    void coarseIfItIsHuge() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        // 35 m and 106 m. Each scale and turn in the file rounds the places once more, so with the
        // second one they can be 0.02 mm off.
        const auto large = import(eps("0 0 moveto 100000 0 lineto stroke"));
        QVERIFY(large);
        QCOMPARE(notesOf(large.value()), QStringList());
        const auto huge = import(eps("0 0 moveto 300000 0 lineto stroke"));
        QVERIFY(huge);
        QCOMPARE(notesOf(huge.value()), QStringList{u"coarse"_s});
    }

    void errors() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        const auto reply = import(eps("10 10 moveto 20 30 lineto stroke nonsense"));
        QVERIFY(!reply);
        QCOMPARE(reply.error().code, u"converter_failed"_s);
        QVERIFY2(reply.error().message.contains(u"/undefined in nonsense"_s),
                 qPrintable(reply.error().message));
    }

    // PostScript is a language that can open files, and these come from strangers.
    void otherFilesAreOutOfReach() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        const QString secret = write(u"secret.ps"_s, "10 10 moveto 20 30 lineto stroke");
        const QString victim = m_dir.filePath(u"victim"_s);
        for (const QByteArray& program :
             {"(" + QFile::encodeName(secret) + ") run",
              "(" + QFile::encodeName(victim) + ") (w) file dup (x) writestring closefile",
              "(%pipe%touch " + QFile::encodeName(victim) + ") (w) file closefile",
              "(" + QFile::encodeName(secret) + ") deletefile"}) {
            const auto reply = import(eps("0 0 moveto 9 9 lineto stroke " + program));
            QVERIFY2(!reply, program.constData());
            QCOMPARE(reply.error().code, u"converter_failed"_s);
        }
        QVERIFY(QFile::exists(secret));
        QVERIFY(!QFile::exists(victim));
    }

    void endlessOnesCanBeCancelled() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        Watch watch;
        watch.stopsAt = 20;
        const auto reply = import(eps("{} loop"), {}, &watch);
        QVERIFY(!reply);
        QCOMPARE(reply.error().code, u"cancelled"_s);
    }
};

HOBEL_TEST_MAIN(TestGhostscript)
#include "tst_ghostscript.moc"
