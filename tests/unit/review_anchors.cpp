// SPDX-License-Identifier: EUPL-1.2
// Accents of a font by its anchors, against places that hb-shape gives, and tables that are odd or
// damaged.
#include "geom/contour.h"
#include "support/work_timer.h"
#include "text/anchors.h"
#include "text/outline.h"

#include <QFontDatabase>
#include <QtTest>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <limits>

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
    QTest::newRow("q, dot below, acute") << QStringLiteral("q\u0323\u0301") << -804 << 1638;
    QTest::newRow("a with ogonek, macron") << QStringLiteral("\u0105\u0304") << -395 << 1526;
    QTest::newRow("c, macron, acute") << QStringLiteral("c\u0304\u0301") << -29 << 1638;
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
    QVERIFY2(timer.isWithin(2000), qPrintable(QString::number(timer.elapsed())));
}

QTEST_MAIN(ReviewAnchors)
#include "review_anchors.moc"
