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

    // Ghostscript drops the closing of what is only filled, and with it the last side.
    void closedStaysClosed_data() {
        QTest::addColumn<QByteArray>("drawing");
        QTest::addColumn<bool>("isClosed");
        QTest::newRow("filled") << QByteArray("closepath fill") << true;
        QTest::newRow("filled the other way") << QByteArray("closepath eofill") << true;
        // An area has no open side, whether the file says so or not.
        QTest::newRow("filled without closing") << QByteArray("fill") << true;
        QTest::newRow("drawn") << QByteArray("closepath stroke") << true;
        QTest::newRow("drawn and open") << QByteArray("stroke") << false;
        QTest::newRow("ends meet") << QByteArray("10 10 lineto stroke") << false;
    }
    void closedStaysClosed() {
        if (!m_isThere)
            QSKIP("Ghostscript is not installed");
        QFETCH(const QByteArray, drawing);
        QFETCH(const bool, isClosed);
        Session session(m_registry, hobel::test::emptyProject());
        const QString path =
            write(u"in.eps"_s, eps("10 10 moveto 40 10 lineto 40 30 lineto " + drawing));
        const auto reply = session.run(u"project.import"_s,
                                       {{u"sheet"_s, u"s1"_s}, {u"file"_s, path}}, Author::Mcp);
        QVERIFY(reply);
        const auto contours = contoursIn(session.project());
        QCOMPARE(contours.size(), std::size_t(1));
        QCOMPARE(contours[0].closed(), isClosed);
        QCOMPARE(contours[0].segments().size(),
                 std::size_t(isClosed || drawing.startsWith("10") ? 3 : 2));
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
        // 106 m and 212 m.
        const auto large = import(eps("0 0 moveto 300000 0 lineto stroke"));
        QVERIFY(large);
        QCOMPARE(notesOf(large.value()), QStringList());
        const auto huge = import(eps("0 0 moveto 600000 0 lineto stroke"));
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
