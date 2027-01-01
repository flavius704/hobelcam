// SPDX-License-Identifier: EUPL-1.2
// Accents of a font by its anchors, against places that hb-shape gives, and tables that are odd or
// damaged.
#include "geom/contour.h"
#include "support/test_main.h"
#include "support/work_timer.h"
#include "text/anchors.h"
#include "text/outline.h"

#include <QFontDatabase>
#include <QGuiApplication>
#include <QRawFont>
#include <QtTest>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <vector>

using namespace hobel;
using hobel::text::Anchors;

namespace {

const QString kDejaVu = QStringLiteral("DejaVu Sans");

QByteArray numbers(std::initializer_list<int> values) {
    QByteArray bytes;
    for (const int value : values) {
        bytes += static_cast<char>((value >> 8) & 0xff);
        bytes += static_cast<char>(value & 0xff);
    }
    return bytes;
}

void put(QByteArray& table, qsizetype at, int value) {
    table.replace(at, 2, numbers({value}));
}

constexpr quint32 kLetter = 10;
constexpr quint32 kAccent = 20;

// The accent on the letter, by anchors that are given whole.
QByteArray onLetter(const QByteArray& ofAccent, const QByteArray& ofLetter) {
    const int size = static_cast<int>(ofAccent.size());
    return numbers({1, 12, 18, 1, 24, 30 + size}) + numbers({1, 1, int(kAccent)}) +
           numbers({1, 1, int(kLetter)}) + numbers({1, 0, 6}) + ofAccent + numbers({1, 4}) +
           ofLetter;
}

// Each subtable in a lookup of its own.
QByteArray gpos(const QList<QByteArray>& subtables, int kind = 4) {
    const int count = static_cast<int>(subtables.size());
    QByteArray offsets;
    QByteArray lookups;
    for (const QByteArray& subtable : subtables) {
        offsets += numbers({2 + 2 * count + static_cast<int>(lookups.size())});
        lookups += numbers({kind, 0, 1, 8}) + subtable;
    }
    return numbers({1, 0, 0, 0, 10, count}) + offsets + lookups;
}

struct Heights {
    double low = std::numeric_limits<double>::infinity();
    double high = -std::numeric_limits<double>::infinity();
};

template <typename Made> Heights heightsOf(const Made& made) {
    Heights all;
    if (made)
        for (const geom::Contour& contour : made.value()) {
            all.low = std::min(all.low, contour.bounds().min.y);
            all.high = std::max(all.high, contour.bounds().max.y);
        }
    return all;
}

} // namespace

class ReviewAnchors : public QObject {
    Q_OBJECT
private slots:
    void likeAnotherShaper_data();
    void likeAnotherShaper();
    void rightByAnotherLookup_data();
    void rightByAnotherLookup();
    void onAccentThatGoesNowhere();
    void nearestOfSeveralLetters();
    void signBeforeAccent_data();
    void signBeforeAccent();
    void readFromTheRight_data();
    void readFromTheRight();
    void signBehindTurnedAccent();
    void signBehindWideAccent_data();
    void signBehindWideAccent();
    void copiesOnOnePlace();
    void veryLongText();
    void damagedLists();
    void damagedJoinedLetter();
    void damagedForManyAccents_data();
    void damagedForManyAccents();
};

// The lowest and the highest place of the text in units of the font, from "hb-shape --show-extents"
// 12.3.2 with DejaVu Sans 2.37.
void ReviewAnchors::likeAnotherShaper_data() {
    QTest::addColumn<QString>("text");
    QTest::addColumn<int>("low");
    QTest::addColumn<int>("high");
    // Qt 6.11 alone sets the first two too high, and the next two too low.
    QTest::newRow("x, acute") << QStringLiteral("x\u0301") << 0 << 1638;
    QTest::newRow("x, a sign that nobody sees, acute")
        << QStringLiteral("x\u034f\u0301") << 0 << 1638;
    // Unlike the one before, these begin a letter of their own.
    QTest::newRow("x, a sign against joining, acute")
        << QStringLiteral("x\u200c\u0301") << 0 << 1638;
    QTest::newRow("x, two signs that nobody sees, acute")
        << QStringLiteral("x\u200b\u2060\u0301") << 0 << 1638;
    QTest::newRow("x, acute, a sign, x, a sign, acute")
        << QStringLiteral("x\u0301\u200bx\u200b\u0301") << 0 << 1638;
    QTest::newRow("x, space, a sign, acute") << QStringLiteral("x \u200b\u0301") << 0 << 1638;
    QTest::newRow("x, dot below, acute, each behind a sign")
        << QStringLiteral("x\u200b\u0323\u200c\u0301") << -375 << 1638;
    QTest::newRow("q, dot below, acute") << QStringLiteral("q\u0323\u0301") << -804 << 1638;
    QTest::newRow("a with ogonek, macron") << QStringLiteral("\u0105\u0304") << -395 << 1526;
    QTest::newRow("c, macron, acute") << QStringLiteral("c\u0304\u0301") << -29 << 1638;
    // Qt lists the accent before the letter here, but behind it in Hebrew.
    QTest::newRow("x, acute, turned round") << QStringLiteral("\u202Ex\u0301\u202C") << 0 << 1638;
    // By a point on both sides, at the same height.
    QTest::newRow("a with ogonek, acute") << QStringLiteral("\u0105\u0301") << -395 << 1638;
}

void ReviewAnchors::likeAnotherShaper() {
    if (!QFontDatabase::families().contains(kDejaVu))
        QSKIP("DejaVu Sans is not installed");
    QFETCH(const QString, text);
    QFETCH(const int, low);
    QFETCH(const int, high);
    constexpr double kEm = 2048.0;
    const auto isRight = [&](const Heights& found) {
        return std::abs(found.low - low) < 1.5 && std::abs(found.high - high) < 1.5;
    };
    for (const double spacing : {0.0, 0.3, -0.05}) {
        doc::TextShape straight;
        straight.text = text + text;
        straight.family = kDejaVu;
        straight.em = kEm;
        straight.letterSpacing = spacing;
        const Heights one = heightsOf(text::outlineOf(straight));
        QVERIFY2(isRight(one), qPrintable(QStringLiteral("%1 to %2").arg(one.low).arg(one.high)));

        doc::CurveTextShape along{.curve = *geom::ContourBuilder({0, 0}).lineTo({20000, 0}).open(),
                                  .text = text + text,
                                  .family = kDejaVu};
        along.em = kEm;
        along.letterSpacing = spacing;
        const Heights other = heightsOf(text::outlineAlong(along));
        QVERIFY2(isRight(other),
                 qPrintable(QStringLiteral("%1 to %2").arg(other.low).arg(other.high)));
    }
}

// Two lookups for the same pair, as fonts have them for two languages. The accent is where one of
// them wants it, which happens to be where Qt would put it wrongly by the other.
void ReviewAnchors::rightByAnotherLookup_data() {
    QTest::addColumn<bool>("isLast");
    QTest::newRow("the right one first") << false;
    QTest::newRow("the right one last") << true;
}

void ReviewAnchors::rightByAnotherLookup() {
    QFETCH(const bool, isLast);
    const QByteArray accent = numbers({1, 100, 600});
    const QByteArray right = onLetter(accent, numbers({1, 300, 700}));
    const QByteArray other = onLetter(accent, numbers({2, 300, -700, 7}));
    Anchors anchors(gpos(isLast ? QList{other, right} : QList{right, other}));
    const QList<QPointF> places{{0, 0}, {200, -100}};
    QCOMPARE(anchors.setRight({kLetter, kAccent}, {0, 0}, places), places);
}

// Accents can stand on one that no lookup puts anywhere itself, like the double inverted breve
// (U+0361) of DejaVu Sans, which only the lookups for accents on accents know.
void ReviewAnchors::onAccentThatGoesNowhere() {
    constexpr int kOnAccents = 6;
    Anchors anchors(
        gpos({onLetter(numbers({1, 100, 600}), numbers({2, 300, 700, 7}))}, kOnAccents));
    const QList<QPointF> low{{0, 0}, {200, 700 + 600}};
    const QList<QPointF> right{{0, 0}, {200, -100}};
    QCOMPARE(anchors.setRight({kLetter, kAccent}, {0, 0}, low), right);
    QCOMPARE(anchors.setRight({kLetter, kAccent}, {0, 0}, right), right);
}

// With letters that belong together, each accent goes by its own one.
void ReviewAnchors::nearestOfSeveralLetters() {
    Anchors anchors(gpos({onLetter(numbers({1, 100, 600}), numbers({2, 300, 700, 7}))}));
    const QList<quint32> glyphs{kLetter, kAccent, kLetter, kAccent};
    const QList<QPointF> low{{0, 0}, {200, 1300}, {900, 40}, {1100, 1340}};
    const QList<QPointF> right{{0, 0}, {200, -100}, {900, 40}, {1100, -60}};
    QCOMPARE(anchors.setRight(glyphs, {0, 0, 0, 0}, low), right);
    QCOMPARE(anchors.setRight(glyphs, {0, 0, 0, 0}, right), right);
}

// How far any side of a contour is from that of the other text.
template <typename Made> static double farthest(const Made& one, const Made& other) {
    if (!one || !other || one.value().size() != other.value().size())
        return std::numeric_limits<double>::infinity();
    double most = 0.0;
    for (std::size_t i = 0; i < one.value().size(); ++i) {
        const geom::Bounds a = one.value()[i].bounds();
        const geom::Bounds b = other.value()[i].bounds();
        most = std::max({most, std::abs(a.min.x - b.min.x), std::abs(a.min.y - b.min.y),
                         std::abs(a.max.x - b.max.x), std::abs(a.max.y - b.max.y)});
    }
    return most;
}

static doc::TextShape onLine(const QString& text, double spacing) {
    doc::TextShape shape;
    shape.text = text;
    shape.family = kDejaVu;
    shape.em = 100.0;
    shape.letterSpacing = spacing;
    return shape;
}

static doc::CurveTextShape onArc(const QString& text) {
    constexpr int kParts = 60;
    constexpr double kRadius = 100.0;
    geom::ContourBuilder arc({0, 0});
    for (int i = 1; i <= kParts; ++i) {
        const double turn = 3.0 * i / kParts;
        arc.lineTo({kRadius * std::sin(turn), kRadius - kRadius * std::cos(turn)});
    }
    doc::CurveTextShape shape{.curve = *arc.open(), .text = text, .family = kDejaVu};
    shape.em = 60.0;
    return shape;
}

// A sign that nobody sees between a letter and its accent changes nothing that can be seen.
void ReviewAnchors::signBeforeAccent_data() {
    QTest::addColumn<double>("spacing");
    QTest::addColumn<bool>("isRound");
    QTest::newRow("on a line") << 0.0 << false;
    QTest::newRow("on a line, spaced") << 0.1 << false;
    QTest::newRow("on an arc") << 0.0 << true;
}

void ReviewAnchors::signBeforeAccent() {
    if (!QFontDatabase::families().contains(kDejaVu))
        QSKIP("DejaVu Sans is not installed");
    QFETCH(const double, spacing);
    QFETCH(const bool, isRound);
    const QString plain = QStringLiteral("x\u0301x");
    const QString parted = QStringLiteral("x\u200c\u0301x");
    const double off =
        isRound ? farthest(text::outlineAlong(onArc(plain)), text::outlineAlong(onArc(parted)))
                : farthest(text::outlineOf(onLine(plain, spacing)),
                           text::outlineOf(onLine(parted, spacing)));
    QVERIFY2(off < 0.01, qPrintable(QString::number(off)));
}

// As likeAnotherShaper(), with the bold font. In it the points of Hebrew name points of the
// outline, so that Qt 6.11 sets them too high.
void ReviewAnchors::readFromTheRight_data() {
    QTest::addColumn<QString>("text");
    QTest::addColumn<int>("low");
    QTest::addColumn<int>("high");
    QTest::newRow("alef, dagesh") << QStringLiteral("\u05D0\u05BC") << 0 << 1120;
    QTest::newRow("bet, holam") << QStringLiteral("\u05D1\u05B9") << 0 << 1478;
    QTest::newRow("alef, dagesh, patah") << QStringLiteral("\u05D0\u05BC\u05B7") << -350 << 1120;
    QTest::newRow("alef, a sign that nobody sees, dagesh")
        << QStringLiteral("\u05D0\u200C\u05BC") << 0 << 1120;
    // Forced to be read from the left. The sign stands at one end, as the letter would.
    QTest::newRow("bet, dagesh, from the left, a sign")
        << QStringLiteral("\u202D\u05D1\u05BC\u034F\u202C") << 0 << 1120;
}

void ReviewAnchors::readFromTheRight() {
    if (!QFontDatabase::styles(kDejaVu).contains(QStringLiteral("Bold")))
        QSKIP("DejaVu Sans Bold is not installed");
    QFETCH(const QString, text);
    QFETCH(const int, low);
    QFETCH(const int, high);
    for (const double spacing : {0.0, 0.3}) {
        doc::TextShape shape = onLine(text + text, spacing);
        shape.weight = 700;
        shape.em = 2048.0;
        const Heights found = heightsOf(text::outlineOf(shape));
        QVERIFY2(std::abs(found.low - low) < 1.5 && std::abs(found.high - high) < 1.5,
                 qPrintable(QStringLiteral("%1 to %2").arg(found.low).arg(found.high)));
    }
}

// The letter comes last in this group, and neither end of it is an accent.
void ReviewAnchors::signBehindTurnedAccent() {
    if (!QFontDatabase::families().contains(kDejaVu))
        QSKIP("DejaVu Sans is not installed");
    doc::TextShape shape = onLine(QStringLiteral("\u202Ex\u0301\u034F"), 0.0);
    shape.em = 2048.0;
    const Heights found = heightsOf(text::outlineOf(shape));
    QVERIFY2(std::abs(found.high - 1638) < 1.5, qPrintable(QString::number(found.high)));
}

// A sign can stand between a letter and an accent with an advance of its own, where the direction
// of reading changes. That is no reason to refuse the text.
void ReviewAnchors::signBehindWideAccent_data() {
    QTest::addColumn<QString>("family");
    QTest::addColumn<QString>("text");
    QTest::newRow("Devanagari") << QStringLiteral("Noto Sans Devanagari")
                                << QStringLiteral("\u0915\u200F\u0902\u200F");
    QTest::newRow("Khmer") << QStringLiteral("Noto Sans Khmer")
                           << QStringLiteral("\u1780\u200F\u17C6\u200F");
}

void ReviewAnchors::signBehindWideAccent() {
    QFETCH(const QString, family);
    QFETCH(const QString, text);
    if (!QFontDatabase::families().contains(family))
        QSKIP("The font is not installed");
    doc::TextShape straight = onLine(text, 0.3);
    straight.family = family;
    const auto one = text::outlineOf(straight);
    QVERIFY2(one, one ? "" : qPrintable(one.error().message));
    doc::CurveTextShape along = onArc(text);
    along.family = family;
    along.em = 20.0;
    const auto other = text::outlineAlong(along);
    QVERIFY2(other, other ? "" : qPrintable(other.error().message));
}

// Accents that come again and again, not only one behind the other.
void ReviewAnchors::copiesOnOnePlace() {
    if (!QFontDatabase::families().contains(kDejaVu))
        QSKIP("DejaVu Sans is not installed");
    // Both lie across the letter, and the font neither lifts a second one nor has a letter with
    // them.
    const QString accents = QStringLiteral("\u0334\u0338");
    const QString once = QStringLiteral("o") + accents;
    const QString often = QStringLiteral("o") + accents.repeated(5);
    QVERIFY(farthest(text::outlineOf(onLine(once, 0.0)), text::outlineOf(onLine(often, 0.0))) <
            0.01);
    QVERIFY(farthest(text::outlineAlong(onArc(once)), text::outlineAlong(onArc(often))) < 0.01);
}

// The limit for damaged fonts is far away from what a sound font needs.
void ReviewAnchors::veryLongText() {
    if (!QFontDatabase::families().contains(kDejaVu))
        QSKIP("DejaVu Sans is not installed");
    QFont font(kDejaVu);
    font.setPixelSize(2048);
    const QRawFont raw = QRawFont::fromFont(font);
    const quint32 letter = raw.glyphIndexesForString(QStringLiteral("x")).value(0);
    const quint32 accent = raw.glyphIndexesForString(QStringLiteral("\u0301")).value(0);
    Anchors anchors(raw.fontTable("GPOS"));
    // As Qt 6.11 sets them, and as hb-shape does.
    const QList<QPointF> high{{0, 0}, {1122, -2294}};
    const QList<QPointF> right{{0, 0}, {1122, 0}};
    constexpr int kLetters = 100000;
    for (int i = 0; i < kLetters; ++i)
        if (anchors.setRight({letter, accent}, {0, 0}, high) != right)
            QFAIL(qPrintable(QStringLiteral("Letter %1").arg(i)));
}

// Every lookup is the same one, of another kind and with as many subtables as can be.
void ReviewAnchors::damagedLists() {
    QByteArray table(200000, '\0');
    put(table, 8, 10);
    put(table, 10, 10000);
    put(table, 14, 65535);
    const test::WorkTimer timer;
    Anchors anchors(table);
    QVERIFY2(timer.isWithin(300), qPrintable(QString::number(timer.elapsed())));
}

// A joined letter of 65535 parts, named by subtables that are all the same one.
static QByteArray endlessJoinedLetter(int tables) {
    constexpr int kLookup = 14;
    constexpr int kAt = 6000;
    QByteArray table(200000, '\1');
    table.replace(0, kLookup, numbers({1, 0, 0, 0, 10, 1, 4}));
    table.replace(kLookup, 6, numbers({5, 0, tables}));
    for (int i = 0; i < tables; ++i)
        put(table, kLookup + 6 + 2 * i, kAt - kLookup);
    const QByteArray joined = numbers({1, 12, 18, 1, 24, 36}) + numbers({1, 1, int(kAccent)}) +
                              numbers({1, 1, int(kLetter)}) + numbers({1, 0, 6, 1, 0, 0}) +
                              numbers({1, 4, 65535});
    table.replace(kAt, joined.size(), joined);
    return table;
}

void ReviewAnchors::damagedJoinedLetter() {
    const QByteArray table = endlessJoinedLetter(1000);
    Anchors anchors(table);
    const test::WorkTimer timer;
    const QList<QPointF> places{{0, 0}, {9000, 9000}};
    QCOMPARE(anchors.setRight({kLetter, kAccent}, {0, 0}, places), places);
    QVERIFY2(timer.isWithin(300), qPrintable(QString::number(timer.elapsed())));
}

// Of a whole line, in one letter or as spaced text, where each has a call of its own.
void ReviewAnchors::damagedForManyAccents_data() {
    QTest::addColumn<int>("calls");
    QTest::addColumn<int>("accents");
    QTest::newRow("on one letter") << 1 << 4000;
    QTest::newRow("spaced") << 2000 << 1;
}

void ReviewAnchors::damagedForManyAccents() {
    QFETCH(const int, calls);
    QFETCH(const int, accents);
    Anchors anchors(endlessJoinedLetter(2048));
    QList<quint32> glyphs(accents + 1, kAccent);
    glyphs.front() = kLetter;
    QList<QPointF> places(accents + 1, {9000, 9000});
    places.front() = {0, 0};
    const QList<qsizetype> starts(accents + 1, 0);
    const test::WorkTimer timer;
    for (int i = 0; i < calls; ++i)
        QCOMPARE(anchors.setRight(glyphs, starts, places), places);
    // Much less than without a limit in the program, and enough for the sanitizers: reading bytes
    // is about a hundred times slower with them.
    QVERIFY2(timer.isWithin(4000), qPrintable(QString::number(timer.elapsed())));
}

int main(int argc, char** argv) {
    std::vector<char*> arguments(argv, argv + argc);
    char platform[] = "-platform";
#ifdef Q_OS_WIN
    char name[] = "windows"; // as hobel does, for the fonts
#else
    char name[] = "offscreen";
#endif
    arguments.push_back(platform);
    arguments.push_back(name);
    int count = static_cast<int>(arguments.size());
    QGuiApplication app(count, arguments.data());
    if (!hobel::test::applyTestLocale())
        return 1;
    ReviewAnchors test;
    return QTest::qExec(&test, hobel::test::withOutput(QCoreApplication::arguments()));
}

#include "review_anchors.moc"
