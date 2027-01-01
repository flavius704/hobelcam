// SPDX-License-Identifier: EUPL-1.2
// The outlines of TrueType fonts, which have to be the same on every system. The tables are made by
// hand after the description of the format, and the places of the letters of DejaVu Sans 2.37 were
// worked out from its file with another program.
#include "support/test_main.h"
#include "text/glyf.h"
#include "text/outline.h"

#include <QFontDatabase>
#include <QGuiApplication>
#include <QtTest>

#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

using hobel::text::GlyfOutlines;
using hobel::text::GlyfTables;

namespace {

QByteArray numbers(std::initializer_list<int> values) {
    QByteArray bytes;
    for (const int value : values) {
        bytes += static_cast<char>((value >> 8) & 0xff);
        bytes += static_cast<char>(value & 0xff);
    }
    return bytes;
}

struct Point {
    int x = 0;
    int y = 0;
    bool isOnCurve = true;
};
using Contours = std::vector<std::vector<Point>>;

// With a program that says nothing, which has to be stepped over.
QByteArray simple(const Contours& contours, int left = 0) {
    QByteArray ends;
    QByteArray flags;
    QByteArray across;
    QByteArray up;
    int count = 0;
    Point before;
    for (const auto& contour : contours) {
        for (const Point& point : contour) {
            flags += static_cast<char>(point.isOnCurve ? 1 : 0);
            across += numbers({point.x - before.x});
            up += numbers({point.y - before.y});
            before = point;
        }
        count += static_cast<int>(contour.size());
        ends += numbers({count - 1});
    }
    QByteArray bytes = numbers({static_cast<int>(contours.size()), left, 0, 0, 0}) + ends +
                       numbers({3}) + "\x4f\x4f\x4f" + flags + across + up;
    if (bytes.size() % 2)
        bytes += '\0';
    return bytes;
}

// The parts of a joined glyph follow its head.
QByteArray joined(std::initializer_list<QByteArray> parts, int left = 0) {
    QByteArray bytes = numbers({-1, left, 0, 0, 0});
    for (const QByteArray& part : parts)
        bytes += part;
    return bytes;
}

// Each with its bearing. "isLong" writes the places with 32 bits.
GlyfTables tables(const std::vector<QByteArray>& glyphs, const std::vector<int>& bearings = {},
                  bool isLong = false) {
    GlyfTables made;
    made.head = QByteArray(50, '\0') + numbers({isLong ? 1 : 0, 0});
    made.hhea = QByteArray(34, '\0') + numbers({1});
    for (std::size_t i = 0; i <= glyphs.size(); ++i) {
        const auto at = static_cast<int>(made.glyf.size());
        made.loca += isLong ? numbers({at >> 16, at & 0xffff}) : numbers({at / 2});
        if (i == glyphs.size())
            break;
        made.glyf += glyphs[i];
        const int bearing = i < bearings.size() ? bearings[i] : 0;
        made.hmtx += i == 0 ? numbers({1000, bearing}) : numbers({bearing});
    }
    return made;
}

// "M" and "L" before a place, "C" before the three of a curve.
QString written(const std::optional<QPainterPath>& path) {
    if (!path)
        return QStringLiteral("nothing");
    QString text;
    for (int i = 0; i < path->elementCount(); ++i) {
        const QPainterPath::Element element = path->elementAt(i);
        if (element.type != QPainterPath::CurveToDataElement)
            text += QLatin1String(element.type == QPainterPath::MoveToElement   ? " M"
                                  : element.type == QPainterPath::LineToElement ? " L"
                                                                                : " C");
        text += QStringLiteral(" %1,%2").arg(element.x).arg(element.y);
    }
    return text.trimmed();
}

const Contours kTriangle = {{{0, 0}, {60, 0}, {0, 30}}};

} // namespace

class TestGlyf : public QObject {
    Q_OBJECT
private slots:
    void simpleOnes_data() {
        QTest::addColumn<QByteArray>("glyph");
        QTest::addColumn<int>("bearing");
        QTest::addColumn<QString>("expected");
        QTest::newRow("lines") << simple(kTriangle) << 0
                               << QStringLiteral("M 0,0 L 60,0 L 0,-30 L 0,0");
        // The letter begins where the font says, not where its points do.
        QTest::newRow("bearing") << simple(kTriangle, 5) << 12
                                 << QStringLiteral("M 7,0 L 67,0 L 7,-30 L 7,0");
        QTest::newRow("two") << simple({{{0, 0}, {6, 0}, {0, 3}}, {{9, 9}, {9, 6}, {6, 6}}}) << 0
                             << QStringLiteral("M 0,0 L 6,0 L 0,-3 L 0,0 "
                                               "M 9,-9 L 9,-6 L 6,-6 L 9,-9");
        QTest::newRow("curve") << simple({{{0, 0}, {30, 30, false}, {60, 0}}}) << 0
                               << QStringLiteral("M 0,0 C 20,-20 40,-20 60,0 L 0,0");
        QTest::newRow("curve at the end") << simple({{{0, 0}, {60, 0}, {30, 30, false}}}) << 0
                                          << QStringLiteral("M 0,0 L 60,0 C 40,-20 20,-20 0,0");
        QTest::newRow("begins beside the curve")
            << simple({{{30, 30, false}, {60, 0}, {0, 0}}}) << 0
            << QStringLiteral("M 0,0 C 20,-20 40,-20 60,0 L 0,0");
        QTest::newRow("none on the curve")
            << simple({{{0, 0, false}, {12, 0, false}, {12, 12, false}, {0, 12, false}}}) << 0
            << QStringLiteral("M 0,-6 C 0,-2 2,0 6,0 C 10,0 12,-2 12,-6 "
                              "C 12,-10 10,-12 6,-12 C 2,-12 0,-10 0,-6");
        // Marks that some fonts leave behind. The letter after them stays whole.
        QTest::newRow("a point alone") << simple({{{5, 5}}, kTriangle.front()}) << 0
                                       << QStringLiteral("M 0,0 L 60,0 L 0,-30 L 0,0");
        QTest::newRow("a point alone beside the curve")
            << simple({{{5, 5, false}}, kTriangle.front()}) << 0
            << QStringLiteral("M 0,0 L 60,0 L 0,-30 L 0,0");
        QTest::newRow("two points")
            << simple({{{0, 0}, {10, 0}}}) << 0 << QStringLiteral("M 0,0 L 10,0 L 0,0");
        QTest::newRow("blank") << QByteArray() << 7 << QString();
        // Steps of one byte forwards and back, a step of nothing, and a flag that is repeated.
        QTest::newRow("short steps")
            << numbers({1, 0, 0, 0, 0, 3, 0}) +
                   QByteArray::fromHex("31"   // nothing and nothing
                                       "3f01" // forwards, and one more like it
                                       "07"   // back
                                       "0a140c"
                                       "050603")
            << 0 << QStringLiteral("M 0,0 L 10,-5 L 30,-11 L 18,-8 L 0,0");
    }
    void simpleOnes() {
        QFETCH(QByteArray, glyph);
        QFETCH(int, bearing);
        QFETCH(QString, expected);
        for (const bool isLong : {false, true})
            QCOMPARE(written(GlyfOutlines(tables({glyph}, {bearing}, isLong)).path(0)), expected);
    }

    void joinedOnes_data() {
        QTest::addColumn<QByteArray>("glyph");
        QTest::addColumn<QString>("expected");
        // All are made of the glyph 1, the triangle.
        const QString plain = QStringLiteral("M 0,0 L 60,0 L 0,-30 L 0,0");
        const QString aside = QStringLiteral(" M 7,-9 L 67,-9 L 7,-39 L 7,-9");
        QTest::newRow("two places")
            << joined({numbers({0x23, 1, 0, 0}), numbers({0x03, 1, 7, 9})}) << plain + aside;
        QTest::newRow("places of a byte")
            << joined({numbers({0x22, 1, 0}), numbers({0x02, 1, 0x0709})}) << plain + aside;
        QTest::newRow("place back") << joined({numbers({0x02, 1, 0xfff7})})
                                    << QStringLiteral("M -1,9 L 59,9 L -1,-21 L -1,9");
        QTest::newRow("half") << joined({numbers({0x0b, 1, 8, 6, 0x2000})})
                              << QStringLiteral("M 8,-6 L 38,-6 L 8,-21 L 8,-6");
        QTest::newRow("half, the place too") << joined({numbers({0x80b, 1, 8, 6, 0x2000})})
                                             << QStringLiteral("M 4,-3 L 34,-3 L 4,-18 L 4,-3");
        QTest::newRow("half, the place not") << joined({numbers({0x180b, 1, 8, 6, 0x2000})})
                                             << QStringLiteral("M 8,-6 L 38,-6 L 8,-21 L 8,-6");
        QTest::newRow("narrower, and upside down")
            << joined({numbers({0x43, 1, 0, 0, 0x2000, 0xc000})})
            << QStringLiteral("M 0,0 L 30,0 L 0,30 L 0,0");
        // (1, 0) goes to (0, 1) and (0, 1) to (-1, 0).
        QTest::newRow("a quarter turn") << joined({numbers({0x83, 1, 0, 0, 0, 0x4000, 0xc000, 0})})
                                        << QStringLiteral("M 0,0 L 0,-60 L -30,0 L 0,0");
        // The first point of the second on the last of the first.
        QTest::newRow("point on point")
            << joined({numbers({0x23, 1, 0, 0}), numbers({0x01, 1, 2, 0})})
            << plain + QStringLiteral(" M 0,-30 L 60,-30 L 0,-60 L 0,-30");
        QTest::newRow("joined of joined")
            << joined({numbers({0x23, 2, 1, 1}), numbers({0x03, 1, 7, 9})})
            << QStringLiteral("M 1,-1 L 61,-1 L 1,-31 L 1,-1") + aside;
        // The points are counted over all parts before, and as they lie there.
        QTest::newRow("point on point, counted on")
            << joined(
                   {numbers({0x23, 1, 0, 0}), numbers({0x21, 3, 2, 4}), numbers({0x00, 1, 0x0800})})
            << plain + QStringLiteral(" M -67,-21 L -7,-21 L -67,-51 L -67,-21"
                                      " M -60,-30 L 0,-30 L -60,-60 L -60,-30"
                                      " M -60,-60 L 0,-60 L -60,-90 L -60,-60");
        QTest::newRow("point on point, half")
            << joined({numbers({0x23, 1, 0, 0}), numbers({0x09, 1, 1, 2, 0x2000})})
            << plain + QStringLiteral(" M 60,15 L 90,15 L 60,0 L 60,15");
        // The place across is as long as (1, 0) gets, and the one up as long as (0, 1).
        QTest::newRow("a quarter turn and narrower, the place too")
            << joined({numbers({0x883, 1, 8, 6, 0, 0x2000, 0xc000, 0})})
            << QStringLiteral("M 4,-6 L 4,-36 L -26,-6 L 4,-6");
    }
    void joinedOnes() {
        QFETCH(QByteArray, glyph);
        QFETCH(QString, expected);
        const QByteArray inner = joined({numbers({0x03, 1, 0, 0})});
        const QByteArray twice = joined({numbers({0x23, 1, 0, 0}), numbers({0x03, 1, 7, 9})});
        QCOMPARE(written(GlyfOutlines(tables({glyph, simple(kTriangle), inner, twice})).path(0)),
                 expected);
    }
    // The joined glyph has its own bearing, unless a part of it says that its bearing counts.
    void bearingsOfJoinedOnes() {
        const auto pathWith = [](int flags) {
            return written(
                GlyfOutlines(
                    tables({joined({numbers({flags, 1, 0, 0})}, 2), simple(kTriangle, 1)}, {5, 11}))
                    .path(0));
        };
        QCOMPARE(pathWith(0x03), QStringLiteral("M 3,0 L 63,0 L 3,-30 L 3,0"));
        QCOMPARE(pathWith(0x203), QStringLiteral("M 10,0 L 70,0 L 10,-30 L 10,0"));
    }

    // Then the system is asked.
    void damagedOnes() {
        const QByteArray whole = simple(kTriangle);
        const auto isRead = [](const GlyfTables& made, quint32 glyph = 0) {
            return GlyfOutlines(made).path(glyph).has_value();
        };
        QVERIFY(isRead(tables({whole})));
        QVERIFY(!isRead(tables({whole}), 1));
        QVERIFY(!isRead(tables({whole}), 0xffffffff));
        QVERIFY(!isRead({}));
        // Cut off at any place: the last byte may be one that only fills up.
        for (qsizetype size = 1; size < whole.size() - 1; ++size) {
            GlyfTables made = tables({whole});
            made.loca = numbers({0, 0, 0, static_cast<int>(size)});
            made.head = tables({whole}, {}, true).head;
            QVERIFY2(!isRead(made), qPrintable(QString::number(size)));
            made.loca = numbers({0, 0, 0, static_cast<int>(whole.size())});
            QVERIFY(isRead(made));
            made.glyf.truncate(size);
            QVERIFY(!isRead(made));
        }
        GlyfTables made = tables({whole});
        made.loca = numbers({4, 0});
        QVERIFY(!isRead(made));
        made = tables({whole});
        made.head.clear();
        QVERIFY(!isRead(made));
        // A part that is not there, a point that is not there, itself, and each other.
        QVERIFY(!isRead(tables({joined({numbers({0x03, 9, 0, 0})}), whole})));
        QVERIFY(!isRead(tables({joined({numbers({0x01, 1, 0, 0})}), whole})));
        QVERIFY(!isRead(tables({joined({numbers({0x03, 0, 0, 0})})})));
        const QByteArray toNext = joined({numbers({0x23, 1, 0, 0}), numbers({0x03, 1, 0, 0})});
        const QByteArray back = joined({numbers({0x23, 0, 0, 0}), numbers({0x03, 0, 0, 0})});
        QVERIFY(!isRead(tables({toNext, back})));
        // Twice as many with every step: more than anybody can wait for.
        std::vector<QByteArray> doubling;
        for (int i = 1; i <= 15; ++i)
            doubling.push_back(joined({numbers({0x23, i, 0, 0}), numbers({0x03, i, 0, 0})}));
        doubling.push_back(whole);
        QVERIFY(!isRead(tables(doubling)));
        QVERIFY(isRead(tables(doubling), 8));
    }
    // As many as a file can count, and not one more.
    void mostOfAll() {
        const auto isRead = [](const std::vector<QByteArray>& glyphs) {
            return GlyfOutlines(tables(glyphs, {}, true)).path(0).has_value();
        };
        const auto zigzag = [](int count) {
            std::vector<Point> points;
            for (int i = 0; i < count; ++i)
                points.push_back({i % 2, i % 3});
            return simple({points});
        };
        QVERIFY(isRead({zigzag(65535)}));
        QVERIFY(!isRead({zigzag(65536)}));
        const QByteArray both = joined({numbers({0x23, 1, 0, 0}), numbers({0x03, 2, 0, 0})});
        QVERIFY(isRead({both, zigzag(40000), zigzag(25535)}));
        QVERIFY(!isRead({both, zigzag(40000), zigzag(25536)}));

        // With itself the joined glyph is one of the 4096.
        const auto row = [](int count) {
            QByteArray bytes = joined({});
            for (int i = 1; i <= count; ++i)
                bytes += numbers({i < count ? 0x23 : 0x03, 1, 0, 0});
            return bytes;
        };
        QVERIFY(isRead({row(4095), simple(kTriangle)}));
        QVERIFY(!isRead({row(4096), simple(kTriangle)}));

        const auto chain = [](int count) {
            std::vector<QByteArray> glyphs;
            for (int i = 1; i <= count; ++i)
                glyphs.push_back(joined({numbers({0x03, i, 0, 0})}));
            glyphs.push_back(simple(kTriangle));
            return glyphs;
        };
        QVERIFY(isRead(chain(16)));
        QVERIFY(!isRead(chain(17)));
    }
    // Whatever is in the file, nothing is read outside of it. The run with memory checks sees it.
    void anyBytes() {
        const std::vector<QByteArray> glyphs = {
            joined({numbers({0x23, 1, 0, 0}), numbers({0x21, 2, 2, 0}),
                    numbers({0xab, 2, 8, 6, 0x2000}), numbers({0x03, 3, 7, 9})}),
            simple(kTriangle), simple({{{0, 0, false}, {12, 0, false}, {12, 12, false}}}),
            joined({numbers({0x83, 1, 0, 0, 0, 0x4000, 0xc000, 0})})};
        std::mt19937 random(1);
        int read = 0;
        for (int i = 0; i < 20000; ++i) {
            GlyfTables made = tables(glyphs, {}, i % 2 == 1);
            for (int k = 0; k <= i % 3; ++k) {
                QByteArray& table = random() % 4 == 0 ? made.loca : made.glyf;
                table[static_cast<qsizetype>(random() % static_cast<unsigned>(table.size()))] =
                    static_cast<char>(random() & 0xff);
            }
            const GlyfOutlines outlines(made);
            for (quint32 glyph = 0; glyph < 4; ++glyph)
                read += outlines.path(glyph).has_value();
        }
        QVERIFY(read > 0 && read < 80000);
    }

    // The same file has to give the same letters on every system. Those of Windows moved the
    // accents sideways, by 1.7 mm at this size, and those of Linux changed the last one.
    void sameOnEverySystem_data() {
        QTest::addColumn<QString>("letter");
        QTest::addColumn<QList<QList<double>>>("boxes");
        // Left, bottom, right and top in units of the font, of which 2048 are the size.
        QTest::newRow("s with caron")
            << QStringLiteral("\u0161")
            << QList<QList<double>>{{111, -29, 967, 1147}, {236, 1262, 874, 1638}};
        QTest::newRow("z with caron")
            << QStringLiteral("\u017e")
            << QList<QList<double>>{{88, 0, 987, 1120}, {220, 1262, 858, 1638}};
        QTest::newRow("e with dot")
            << QStringLiteral("\u0117")
            << QList<QList<double>>{
                   {113, -29, 1151, 1147}, {311, 659, 967, 991}, {568, 1323, 752, 1556}};
        QTest::newRow("small capital oe")
            << QStringLiteral("\u0276")
            << QList<QList<double>>{{113, 0, 1572, 1120}, {298, 125, 815, 990}};
    }
    void sameOnEverySystem() {
        QFETCH(QString, letter);
        QFETCH(QList<QList<double>>, boxes);
        const QString family = QStringLiteral("DejaVu Sans");
        if (!QFontDatabase::families().contains(family))
            QSKIP("DejaVu Sans is not installed");
        constexpr double kSize = 300.0;
        const auto outline = hobel::text::outline(letter, {family, kSize});
        QVERIFY(outline);
        QList<QList<double>> found;
        for (const auto& contour : outline.value().contours) {
            const auto box = contour.bounds();
            QList<double> sides;
            for (const double side : {box.min.x, box.min.y, box.max.x, box.max.y})
                sides += side * 2048.0 / kSize;
            found += sides;
        }
        std::ranges::sort(found);
        QCOMPARE(found.size(), boxes.size());
        for (qsizetype i = 0; i < found.size(); ++i)
            for (qsizetype k = 0; k < 4; ++k)
                QVERIFY2(std::abs(found[i][k] - boxes[i][k]) < 0.01,
                         qPrintable(
                             QStringLiteral("%1 instead of %2").arg(found[i][k]).arg(boxes[i][k])));
    }
};

// Fonts need a QGuiApplication, and the tests must run without a display.
int main(int argc, char** argv) {
#ifdef Q_OS_WIN
    qputenv("QT_QPA_PLATFORM", "windows"); // as hobel does, for the fonts
#else
    qputenv("QT_QPA_PLATFORM", "offscreen");
#endif
    QGuiApplication app(argc, argv);
    if (!hobel::test::applyTestLocale())
        return 1;
    TestGlyf test;
    return QTest::qExec(&test, hobel::test::withOutput(QCoreApplication::arguments()));
}

#include "tst_glyf.moc"
