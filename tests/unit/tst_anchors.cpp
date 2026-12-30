// SPDX-License-Identifier: EUPL-1.2
// Accents that Qt sets too low, with tables made by hand after the description of "GPOS".
#include "support/test_main.h"
#include "support/work_timer.h"
#include "text/anchors.h"

#include <QtTest>

#include <vector>

using hobel::text::Anchors;

namespace {

QByteArray numbers(std::initializer_list<int> values) {
    QByteArray bytes;
    for (const int value : values) {
        bytes += static_cast<char>((value >> 8) & 0xff);
        bytes += static_cast<char>(value & 0xff);
    }
    return bytes;
}

// Anchors by coordinates alone, or with a point of the outline too.
QByteArray plain(int x, int y) {
    return numbers({1, x, y});
}
QByteArray byPoint(int x, int y) {
    return numbers({2, x, y, 7});
}

// Glyphs in the order of their numbers, as a list or as ranges of one each.
QByteArray coverage(const std::vector<int>& glyphs, bool asRanges = false) {
    QByteArray bytes = numbers({asRanges ? 2 : 1, static_cast<int>(glyphs.size())});
    for (std::size_t i = 0; i < glyphs.size(); ++i)
        bytes +=
            asRanges ? numbers({glyphs[i], glyphs[i], static_cast<int>(i)}) : numbers({glyphs[i]});
    return bytes;
}

// Parts behind a head that ends with where each of them begins.
QByteArray joined(const QByteArray& head, const std::vector<QByteArray>& parts) {
    QByteArray bytes = head;
    auto at = static_cast<int>(head.size() + 2 * static_cast<qsizetype>(parts.size()));
    for (const QByteArray& part : parts) {
        bytes += numbers({at});
        at += static_cast<int>(part.size());
    }
    for (const QByteArray& part : parts)
        bytes += part;
    return bytes;
}

struct Placed {
    int glyph = 0;
    QByteArray anchor;
};

QByteArray accentArray(const std::vector<Placed>& accents) {
    QByteArray bytes = numbers({static_cast<int>(accents.size())});
    int at = 2 + 4 * static_cast<int>(accents.size());
    for (const Placed& accent : accents) {
        bytes += numbers({0, at});
        at += static_cast<int>(accent.anchor.size());
    }
    for (const Placed& accent : accents)
        bytes += accent.anchor;
    return bytes;
}

std::vector<int> glyphsOf(const std::vector<Placed>& all) {
    std::vector<int> glyphs;
    for (const Placed& one : all)
        glyphs.push_back(one.glyph);
    return glyphs;
}

// One kind of accents on letters, or on other accents.
QByteArray subtable(const std::vector<Placed>& accents, const std::vector<Placed>& below,
                    bool asRanges = false) {
    std::vector<QByteArray> anchors;
    for (const Placed& one : below)
        anchors.push_back(one.anchor);
    const QByteArray rows = joined(numbers({static_cast<int>(below.size())}), anchors);
    const std::vector<QByteArray> parts{coverage(glyphsOf(accents), asRanges),
                                        coverage(glyphsOf(below), asRanges), accentArray(accents),
                                        rows};
    // The number of kinds stands between the second and the third.
    QByteArray bytes = numbers({1});
    int at = 12;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i == 2)
            bytes += numbers({1});
        bytes += numbers({at});
        at += static_cast<int>(parts[i].size());
    }
    for (const QByteArray& part : parts)
        bytes += part;
    return bytes;
}

// Accents on one joined letter with an anchor for each of its parts.
QByteArray onJoined(const std::vector<Placed>& accents, int glyph,
                    const std::vector<QByteArray>& anchors) {
    const QByteArray attach = joined(numbers({static_cast<int>(anchors.size())}), anchors);
    const QByteArray letters = joined(numbers({1}), {attach});
    const std::vector<QByteArray> parts{coverage(glyphsOf(accents)), coverage({glyph}),
                                        accentArray(accents), letters};
    QByteArray bytes = numbers({1});
    int at = 12;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i == 2)
            bytes += numbers({1});
        bytes += numbers({at});
        at += static_cast<int>(parts[i].size());
    }
    for (const QByteArray& part : parts)
        bytes += part;
    return bytes;
}

struct Lookup {
    int kind = 4;
    QByteArray subtable;
};

QByteArray gpos(const std::vector<Lookup>& lookups) {
    std::vector<QByteArray> parts;
    for (const Lookup& lookup : lookups)
        parts.push_back(joined(numbers({lookup.kind, 0, 1}), {lookup.subtable}));
    // Scripts and features are not asked for.
    return numbers({1, 0, 0, 0, 10}) + joined(numbers({static_cast<int>(parts.size())}), parts);
}

constexpr int kLetter = 10;      // its anchor names a point
constexpr int kPlainLetter = 11; // its anchor does not
constexpr int kAccent = 20;
constexpr int kPointAccent = 21; // its anchor names a point
constexpr int kUpper = 22;       // goes on other accents
constexpr int kJoined = 30;
constexpr int kSign = 40; // the font has no places for it

QByteArray font(bool asRanges = false) {
    return gpos(
        {{4, subtable({{kAccent, plain(100, 600)},
                       {kPointAccent, byPoint(100, 600)},
                       {kUpper, plain(100, 600)}},
                      {{kLetter, byPoint(300, 700)}, {kPlainLetter, plain(300, 700)}}, asRanges)},
         {5,
          onJoined({{kAccent, plain(100, 600)}}, kJoined, {byPoint(200, 700), byPoint(800, 750)})},
         {6, subtable({{kUpper, plain(100, 600)}},
                      {{kAccent, plain(100, 900)}, {kPointAccent, plain(100, 900)}})}});
}

} // namespace

class TestAnchors : public QObject {
    Q_OBJECT
private slots:
    void places_data();
    void places();
    void otherLettersStay();
    void accentsBetweenSigns();
    void accentsOfSeveralSides();
    void furtherAway();
    void manyOnOneLetter();
    void noTable();
    void cutOff();
};

// With y downwards. The letter is at 1000, 50, and the accents belong 200, -100 from it.
void TestAnchors::places_data() {
    QTest::addColumn<QList<quint32>>("glyphs");
    QTest::addColumn<QList<QPointF>>("before");
    QTest::addColumn<QList<QPointF>>("after");
    using Glyphs = QList<quint32>;
    using Points = QList<QPointF>;
    const QPointF letter(1000, 50);
    const QPointF right(1200, -50);
    // The anchor of the letter counts as -700, so the accent is 1400 too low.
    const QPointF low(1200, 1350);
    QTest::newRow("too low") << Glyphs{kLetter, kAccent} << Points{letter, low}
                             << Points{letter, right};
    QTest::newRow("right already")
        << Glyphs{kLetter, kAccent} << Points{letter, right} << Points{letter, right};
    QTest::newRow("no point") << Glyphs{kPlainLetter, kAccent} << Points{letter, low}
                              << Points{letter, low};
    // That of the accent counts as -600, so it is 1200 too high.
    QTest::newRow("too high") << Glyphs{kPlainLetter, kPointAccent} << Points{letter, {1200, -1250}}
                              << Points{letter, right};
    QTest::newRow("both") << Glyphs{kLetter, kPointAccent} << Points{letter, {1200, 150}}
                          << Points{letter, right};
    QTest::newRow("moved by something else")
        << Glyphs{kLetter, kAccent} << Points{letter, {1200, 1300}} << Points{letter, {1200, 1300}};
    QTest::newRow("moved sideways")
        << Glyphs{kLetter, kAccent} << Points{letter, {1230, 1350}} << Points{letter, {1230, 1350}};
    // It stands right on the other one, which goes up.
    QTest::newRow("accent on accent")
        << Glyphs{kLetter, kAccent, kUpper} << Points{letter, low, {1200, 1050}}
        << Points{letter, right, {1200, -350}};
    QTest::newRow("read from the right")
        << Glyphs{kUpper, kAccent, kLetter} << Points{{1200, 1050}, low, letter}
        << Points{{1200, -350}, right, letter};
    // The signs at the ends carry no accents, so they do not tell where the letter is.
    const QPointF behind(1500, 50);
    QTest::newRow("between two signs") << Glyphs{kSign, kLetter, kAccent, kUpper, kSign}
                                       << Points{letter, letter, low, {1200, 1050}, behind}
                                       << Points{letter, letter, right, {1200, -350}, behind};
    QTest::newRow("read from the right, between two signs")
        << Glyphs{kSign, kUpper, kAccent, kLetter, kSign}
        << Points{letter, {1200, 1050}, low, letter, behind}
        << Points{letter, {1200, -350}, right, letter, behind};
    QTest::newRow("read from the right, behind a sign")
        << Glyphs{kSign, kUpper, kAccent, kLetter} << Points{letter, {1200, 1050}, low, letter}
        << Points{letter, {1200, -350}, right, letter};
    // Letters on both sides of the accent: it goes on the first, as if there were no sign.
    const QPointF next(2000, 50);
    QTest::newRow("two letters and a sign")
        << Glyphs{kLetter, kAccent, kLetter, kSign} << Points{letter, low, next, behind}
        << Points{letter, right, next, behind};
    QTest::newRow("first of two joined")
        << Glyphs{kJoined, kAccent} << Points{letter, {1100, 1350}} << Points{letter, {1100, -50}};
    QTest::newRow("second of two joined")
        << Glyphs{kJoined, kAccent} << Points{letter, {1700, 1400}} << Points{letter, {1700, -100}};
    QTest::newRow("accent alone") << Glyphs{kAccent} << Points{low} << Points{low};
    QTest::newRow("accents alone")
        << Glyphs{kAccent, kAccent} << Points{low, low} << Points{low, low};
}

void TestAnchors::places() {
    QFETCH(const QList<quint32>, glyphs);
    QFETCH(const QList<QPointF>, before);
    QFETCH(const QList<QPointF>, after);
    const QList<qsizetype> starts(glyphs.size(), 3);
    QCOMPARE(Anchors(font()).setRight(glyphs, starts, before), after);
    QCOMPARE(Anchors(font(true)).setRight(glyphs, starts, before), after);
    // A second time changes nothing, as with a Qt that is right.
    QCOMPARE(Anchors(font()).setRight(glyphs, starts, after), after);
}

void TestAnchors::otherLettersStay() {
    const QList<quint32> glyphs{kLetter, kAccent, kLetter, kAccent};
    const QList<QPointF> before{{0, 0}, {200, 1300}, {1000, 0}, {1200, 1300}};
    const QList<QPointF> after{{0, 0}, {200, -100}, {1000, 0}, {1200, -100}};
    QCOMPARE(Anchors(font()).setRight(glyphs, {0, 0, 1, 1}, before), after);
    // An accent that is a letter of its own is on nothing.
    QCOMPARE(Anchors(font()).setRight(glyphs, {0, 1, 2, 3}, before), before);
}

// One that stands on the letter comes between two that stand on each other.
// Without a letter that has places, nothing says that the way is turned.
void TestAnchors::accentsBetweenSigns() {
    const QByteArray table =
        gpos({{6, subtable({{kUpper, plain(100, 600)}}, {{kAccent, byPoint(100, 900)}})}});
    const QPointF sign(1000, 50);
    QCOMPARE(Anchors(table).setRight({kSign, kAccent, kUpper, kSign}, {3, 3, 3, 3},
                                     {sign, sign, {1000, 1550}, sign}),
             (QList<QPointF>{sign, sign, {1000, -250}, sign}));
}

void TestAnchors::accentsOfSeveralSides() {
    const QList<quint32> glyphs{kLetter, kAccent, kPointAccent, kUpper};
    const QList<QPointF> before{{0, 0}, {200, 1300}, {200, 100}, {200, 1000}};
    const QList<QPointF> after{{0, 0}, {200, -100}, {200, -100}, {200, -400}};
    QCOMPARE(Anchors(font()).setRight(glyphs, {0, 0, 0, 0}, before), after);
}

// Large fonts say in another place where the anchors are.
void TestAnchors::furtherAway() {
    const QByteArray real = subtable({{kAccent, plain(100, 600)}}, {{kLetter, byPoint(300, 700)}});
    const QByteArray pointer = numbers({1, 4, 0, 8});
    const QList<QPointF> after{{0, 0}, {200, -100}};
    QCOMPARE(Anchors(gpos({{9, pointer + real}}))
                 .setRight({kLetter, kAccent}, {0, 0}, {{0, 0}, {200, 1300}}),
             after);
    // Beyond what 16 bits reach.
    const QByteArray far = numbers({1, 4, 1, 8}) + QByteArray(65536, '\0') + real;
    QCOMPARE(Anchors(gpos({{9, far}})).setRight({kLetter, kAccent}, {0, 0}, {{0, 0}, {200, 1300}}),
             after);
}

// Each one stands on the one before it, and all go up with the lowest.
void TestAnchors::manyOnOneLetter() {
    constexpr int kMany = 100000;
    QList<quint32> glyphs{kLetter, kAccent};
    QList<QPointF> before{{0, 0}, {200, 1300}};
    QList<QPointF> after{{0, 0}, {200, -100}};
    const QByteArray table =
        gpos({{4, subtable({{kAccent, plain(100, 600)}}, {{kLetter, byPoint(300, 700)}})},
              {6, subtable({{kAccent, plain(100, 600)}}, {{kAccent, plain(100, 900)}})}});
    for (int i = 0; i < kMany; ++i) {
        glyphs << kAccent;
        before << before.back() - QPointF(0, 300);
        after << after.back() - QPointF(0, 300);
    }
    const hobel::test::WorkTimer timer;
    QCOMPARE(Anchors(table).setRight(glyphs, QList<qsizetype>(glyphs.size(), 0), before), after);
    QVERIFY2(timer.isWithin(500), qPrintable(QString::number(timer.elapsed())));
}

void TestAnchors::noTable() {
    const QList<QPointF> places{{0, 0}, {200, 1300}};
    QCOMPARE(Anchors(QByteArray()).setRight({kLetter, kAccent}, {0, 0}, places), places);
}

void TestAnchors::cutOff() {
    const QByteArray whole = font();
    const QList<QPointF> places{{0, 0}, {200, 1300}, {200, 1000}};
    for (qsizetype size = 0; size < whole.size(); ++size) {
        const auto found =
            Anchors(whole.first(size)).setRight({kLetter, kAccent, kUpper}, {0, 0, 0}, places);
        QCOMPARE(found.size(), places.size());
        QCOMPARE(found[0], places[0]);
    }
    // Numbers that lead anywhere.
    for (qsizetype at = 0; at + 1 < whole.size(); ++at) {
        QByteArray broken = whole;
        broken[at] = '\xff';
        broken[at + 1] = '\xff';
        const auto found = Anchors(broken).setRight({kLetter, kAccent, kUpper}, {0, 0, 0}, places);
        QCOMPARE(found.size(), places.size());
    }
}

HOBEL_TEST_MAIN(TestAnchors)
#include "tst_anchors.moc"
