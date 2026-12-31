// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/intersect.h"
#include "geom/tolerance.h"
#include "support/made_font.h"
#include "support/test_parts.h"
#include "support/work_timer.h"
#include "text/outline.h"

#include <QFontDatabase>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QJsonArray>
#include <QPainterPath>
#include <QRawFont>
#include <QTest>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

using namespace hobel;
using geom::Contour;
using geom::Segment;
using geom::Vec2;

namespace {

const QString kNoto = QStringLiteral("Noto Sans");
const QString kDejaVu = QStringLiteral("DejaVu Sans");
const QString kLithuanian = QStringLiteral("ĄČĘĖĮŠŲŪŽąčęėįšųūž");

bool installed(const QString& family) {
    return QFontDatabase::families().contains(family);
}

// Our contours as a Qt path, filled even-odd, as .hbl fills them.
QPainterPath pathOf(const std::vector<Contour>& contours) {
    QPainterPath path;
    path.setFillRule(Qt::OddEvenFill);
    for (const Contour& c : contours) {
        path.moveTo(c.start().x, c.start().y);
        for (const Segment& s : c.segments()) {
            if (s.kind() == Segment::Kind::Cubic)
                path.cubicTo(s.control1().x, s.control1().y, s.control2().x, s.control2().y,
                             s.end().x, s.end().y);
            else
                path.lineTo(s.end().x, s.end().y);
        }
        path.closeSubpath();
    }
    return path;
}

// One letter as the font draws it, filled by winding number, in mm with y up.
QPainterPath fontPath(const QString& family, const QString& letter, double size) {
    QRawFont raw = QRawFont::fromFont(QFont(family));
    raw.setPixelSize(raw.unitsPerEm());
    const auto glyphs = raw.glyphIndexesForString(letter);
    const double scale = size / raw.unitsPerEm();
    QPainterPath path = raw.pathForGlyph(glyphs.front());
    path.setFillRule(Qt::WindingFill);
    return QTransform::fromScale(scale, -scale).map(path);
}

// Points of a grid over the letter where the two fills differ. A point counts only
// where the reference gives the same answer a little way off in all four
// directions, so that edges moved within the tolerance are no difference.
int differences(const QPainterPath& ours, const QPainterPath& reference, double clearance) {
    const QRectF box = reference.boundingRect().adjusted(-1, -1, 1, 1);
    constexpr int kSteps = 80;
    int found = 0;
    for (int i = 0; i <= kSteps; ++i)
        for (int j = 0; j <= kSteps; ++j) {
            const QPointF p(box.left() + box.width() * i / kSteps,
                            box.top() + box.height() * j / kSteps);
            const bool inside = reference.contains(p);
            bool clear = true;
            for (const QPointF d : {QPointF(clearance, 0), QPointF(-clearance, 0),
                                    QPointF(0, clearance), QPointF(0, -clearance)})
                clear = clear && reference.contains(p + d) == inside;
            found += clear && ours.contains(p) != inside;
        }
    return found;
}

// Contours may touch at their ends, but never cross or touch inside a segment.
bool crossingFree(const std::vector<Contour>& contours) {
    std::vector<Segment> all;
    for (const Contour& c : contours)
        all.insert(all.end(), c.segments().begin(), c.segments().end());
    for (std::size_t i = 0; i < all.size(); ++i)
        for (std::size_t j = i + 1; j < all.size(); ++j)
            for (const geom::Meeting& m : geom::meetings(all[i], all[j]))
                if ((m.ta > 0 && m.ta < 1) || (m.tb > 0 && m.tb < 1))
                    return false;
    return true;
}

geom::Bounds boundsOf(const std::vector<Contour>& contours) {
    geom::Bounds box = contours.front().bounds();
    for (const Contour& c : contours) {
        const geom::Bounds b = c.bounds();
        box.min = {std::min(box.min.x, b.min.x), std::min(box.min.y, b.min.y)};
        box.max = {std::max(box.max.x, b.max.x), std::max(box.max.y, b.max.y)};
    }
    return box;
}

doc::TextShape shapeOf(const QString& family, const QString& text) {
    doc::TextShape shape;
    shape.text = text;
    shape.family = family;
    shape.em = 100.0;
    return shape;
}

// From left to right, one box for each contour that runs round its letter. The letters
// used for places have only one.
std::vector<geom::Bounds> boxes(const doc::TextShape& shape) {
    std::vector<geom::Bounds> all;
    const auto made = text::outlineOf(shape);
    if (!made) {
        qWarning() << made.error().code << made.error().message;
        return all;
    }
    for (const Contour& c : made.value())
        if (c.signedArea() > 0.0)
            all.push_back(c.bounds());
    std::sort(all.begin(), all.end(),
              [](const geom::Bounds& a, const geom::Bounds& b) { return a.min.x < b.min.x; });
    return all;
}

// Whether the letters of `shape` have their origins at `places`, given from left to right.
bool standsAt(const doc::TextShape& shape, const std::vector<std::pair<QString, Vec2>>& places) {
    const auto found = boxes(shape);
    if (found.size() != places.size()) {
        qWarning() << found.size() << "letters instead of" << places.size();
        return false;
    }
    for (std::size_t i = 0; i < found.size(); ++i) {
        doc::TextShape alone = shapeOf(shape.family, places[i].first);
        alone.style = shape.style;
        const auto box = boxes(alone);
        if (box.size() != 1)
            return false;
        const Vec2 off = found[i].min - box[0].min - places[i].second;
        const Vec2 size = found[i].max - found[i].min - (box[0].max - box[0].min);
        if (length(off) > geom::tol::kSamePoint || length(size) > geom::tol::kSamePoint) {
            qWarning() << places[i].first << "is off by" << off.x << off.y;
            return false;
        }
    }
    return true;
}

// The advance the font gives a piece of text at 100 mm, kerning included.
double advanceOf(const QString& family, const QString& text) {
    QFont font(family);
    font.setHintingPreference(QFont::PreferNoHinting);
    font.setStyleStrategy(QFont::NoFontMerging);
    const double units = QRawFont::fromFont(font).unitsPerEm();
    font.setPixelSize(static_cast<int>(units));
    return QFontMetricsF(font).horizontalAdvance(text) * 100.0 / units;
}

QString refusalOf(const doc::TextShape& shape) {
    const auto made = text::outlineOf(shape);
    return made ? QStringLiteral("accepted") : made.error().code + u' ' + made.error().argument;
}

// Asked before there is an application, which a test function cannot do.
QString withoutApplication;

} // namespace

class TestText : public QObject {
    Q_OBJECT

private slots:
    void lithuanianLetters();
    void neighbouringLetters();
    void placeAndSize();
    void lines();
    void kerning();
    void advance();
    void refusals();
    void emptyText();
    void severalContoursPerLetter();
    void sameTwice();
    void alignment();
    void letterSpacing();
    void accentsStandOnTheirLetters_data();
    void accentsStandOnTheirLetters();
    void ligatures();
    void ligaturesStayWithoutSpacing();
    void requiredFormsStay();
    void lettersAreUnits();
    void accentsBehindSigns_data();
    void accentsBehindSigns();
    void rightToLeft();
    void styles();
    void oneNameOfTwoMakers();
    void whatNoFontSets();
    void missingLetters();
    void pictures();
    void drawsText();
    void otherNames();
    void givesUp();
    void commandsGiveUp();
    void sameLetterOnOnePlace();
    void refusesTooManyCrossings();
    void findsEveryName();
    void findsNamesNextToAnotherWeight();
    void forgetsNamesOfRemovedFonts();
    void refusalsNameTheFamilyAskedFor();
    void refusesTooManyPoints();
    void refusesTooManyPointsInLines();
    void refusesThemBeforeCutting();
    void onAnotherThread();
    void needsAnApplication();
};

// The finding of M0-05: even-odd fill of the font's own contours leaves holes where
// an ogonek overlaps its letter. United contours must not.
void TestText::lithuanianLetters() {
    if (!installed(kNoto))
        QSKIP("Noto Sans is not installed");
    constexpr double kSize = 100.0;
    const double clearance = 1e-3 * kSize;
    int evenOddHoles = 0;
    for (const QChar letter : kLithuanian) {
        const auto result = text::outline(QString(letter), {kNoto, kSize});
        QVERIFY2(result, qPrintable(QString(letter)));
        const std::vector<Contour>& contours = result.value().contours;
        QVERIFY(crossingFree(contours));
        double area = 0;
        for (const Contour& c : contours)
            area += c.signedArea();
        QVERIFY(area > 0);

        const QPainterPath reference = fontPath(kNoto, QString(letter), kSize);
        QCOMPARE(differences(pathOf(contours), reference, clearance), 0);
        QPainterPath evenOdd = reference;
        evenOdd.setFillRule(Qt::OddEvenFill);
        evenOddHoles += differences(evenOdd, reference, clearance) > 0;
    }
    // Otherwise this test could not see the fault it is for.
    QVERIFY(evenOddHoles > 0);
}

// The whole text is united at once. Letters next to each other must come out whole,
// and a combining ogonek like the precomposed letter.
void TestText::neighbouringLetters() {
    if (!installed(kNoto))
        QSKIP("Noto Sans is not installed");
    const auto single = text::outline(QStringLiteral("ą"), {kNoto, 10.0});
    QVERIFY(single);
    const auto pair = text::outline(QStringLiteral("ąą"), {kNoto, 10.0});
    QVERIFY(pair);
    QVERIFY(crossingFree(pair.value().contours));
    double one = 0, two = 0;
    for (const Contour& c : single.value().contours)
        one += c.signedArea();
    for (const Contour& c : pair.value().contours)
        two += c.signedArea();
    QVERIFY(std::abs(two - 2 * one) < 1e-6 * one);

    const auto combining = text::outline(QStringLiteral("a\u0328"), {kNoto, 10.0});
    QVERIFY(combining);
    QVERIFY(combining.value().contours == single.value().contours);
}

void TestText::placeAndSize() {
    if (!installed(kNoto))
        QSKIP("Noto Sans is not installed");
    const auto result = text::outline(QStringLiteral("H"), {kNoto, 100.0});
    QVERIFY(result);
    QRawFont raw = QRawFont::fromFont(QFont(kNoto));
    raw.setPixelSize(raw.unitsPerEm());
    const double capHeight = raw.capHeight() * 100.0 / raw.unitsPerEm();
    const geom::Bounds box = boundsOf(result.value().contours);
    QVERIFY(std::abs(box.min.y) < 1e-9);
    QVERIFY(std::abs(box.max.y - capHeight) < 1e-6 * capHeight);
    QVERIFY(box.min.x > 0 && box.max.x < result.value().width);

    const auto ogonek = text::outline(QStringLiteral("Ą"), {kNoto, 100.0});
    QVERIFY(ogonek);
    QVERIFY(boundsOf(ogonek.value().contours).min.y < -1.0);
}

void TestText::lines() {
    if (!installed(kNoto))
        QSKIP("Noto Sans is not installed");
    const auto one = text::outline(QStringLiteral("H"), {kNoto, 10.0});
    const auto two = text::outline(QStringLiteral("HH\nH"), {kNoto, 10.0});
    QVERIFY(one && two);
    QCOMPARE(two.value().contours.size(), 3 * one.value().contours.size());
    const geom::Bounds a = boundsOf(one.value().contours);
    const geom::Bounds b = boundsOf(two.value().contours);
    QFont font(kNoto);
    font.setPixelSize(1000);
    const double spacing = QFontMetricsF(font).lineSpacing() * 10.0 / 1000.0;
    QVERIFY(std::abs(b.min.y - (a.min.y - spacing)) < 1e-3);
    QVERIFY(std::abs(two.value().width - 2 * one.value().width) < 1e-9);
}

void TestText::kerning() {
    if (!installed(kDejaVu))
        QSKIP("DejaVu Sans is not installed");
    const auto pair = text::outline(QStringLiteral("AV"), {kDejaVu, 10.0});
    const auto a = text::outline(QStringLiteral("A"), {kDejaVu, 10.0});
    const auto v = text::outline(QStringLiteral("V"), {kDejaVu, 10.0});
    QVERIFY(pair && a && v);
    QVERIFY(pair.value().width < a.value().width + v.value().width - 0.1);
}

// From B's review: the width is where the next text would start, so it is the pen
// advance and not the ink. The "f" of Noto Sans reaches past its advance, and
// trailing spaces have no ink but do advance.
void TestText::advance() {
    if (!installed(kNoto))
        QSKIP("Noto Sans is not installed");
    QFont font(kNoto);
    font.setHintingPreference(QFont::PreferNoHinting);
    font.setStyleStrategy(QFont::NoFontMerging);
    const auto em = static_cast<int>(QRawFont::fromFont(font).unitsPerEm());
    QVERIFY(em > 0);
    font.setPixelSize(em);
    const QFontMetricsF metrics(font);
    const auto expected = [&](const QString& line) {
        return metrics.horizontalAdvance(line) * 10.0 / em;
    };
    const auto f = text::outline(QStringLiteral("f"), {kNoto, 10.0});
    QVERIFY(f);
    QVERIFY(boundsOf(f.value().contours).max.x > f.value().width + 0.1);
    QVERIFY(std::abs(f.value().width - expected(QStringLiteral("f"))) < geom::tol::kSamePoint);
    for (const QString& s : {QStringLiteral("T  "), QStringLiteral("f\n ")}) {
        const auto out = text::outline(s, {kNoto, 10.0});
        QVERIFY(out);
        double longest = 0.0;
        for (const QString& line : s.split(u'\n'))
            longest = std::max(longest, expected(line));
        QVERIFY2(std::abs(out.value().width - longest) < geom::tol::kSamePoint, qPrintable(s));
    }
}

void TestText::refusals() {
    const auto noFont = text::outline(QStringLiteral("A"), {QStringLiteral("No Such Family 47")});
    QVERIFY(!noFont);
    QCOMPARE(noFont.error().code, QStringLiteral("font_not_found"));
    QCOMPARE(noFont.error().argument, QStringLiteral("family"));

    for (double size : {0.0, -1.0, std::nan(""), std::numeric_limits<double>::infinity()}) {
        const auto bad = text::outline(QStringLiteral("A"), {kNoto, size});
        QVERIFY(!bad);
        QCOMPARE(bad.error().code, QStringLiteral("out_of_range"));
        QCOMPARE(bad.error().argument, QStringLiteral("size"));
    }

    if (!installed(kNoto))
        QSKIP("Noto Sans is not installed");
    const auto missing = text::outline(QStringLiteral("a漢b漢"), {kNoto});
    QVERIFY(!missing);
    QCOMPARE(missing.error().code, QStringLiteral("letters_missing"));
    QVERIFY(missing.error().message.contains(QStringLiteral("漢")));
}

void TestText::emptyText() {
    if (!installed(kNoto))
        QSKIP("Noto Sans is not installed");
    for (const QString& empty : {QString(), QStringLiteral("  "), QStringLiteral("\n")}) {
        const auto result = text::outline(empty, {kNoto});
        QVERIFY(result);
        QVERIFY(result.value().contours.empty());
    }
}

// The converter starts a new contour at every move of the glyph's path (M1-18).
// After the union, B and 8 have two holes, o one, and i a separate dot; the spaces
// between them have no contour at all.
void TestText::severalContoursPerLetter() {
    if (!installed(kNoto))
        QSKIP("Noto Sans is not installed");
    const auto letters = text::outline(QStringLiteral("B 8 o i "), {kNoto, 10.0});
    QVERIFY(letters);
    QCOMPARE(letters.value().contours.size(), std::size_t{3 + 3 + 2 + 2});
    int holes = 0;
    for (const geom::Contour& contour : letters.value().contours)
        holes += contour.signedArea() < 0.0;
    QCOMPARE(holes, 5);
}

void TestText::sameTwice() {
    if (!installed(kNoto))
        QSKIP("Noto Sans is not installed");
    const auto first = text::outline(kLithuanian, {kNoto, 25.0});
    const auto second = text::outline(kLithuanian, {kNoto, 25.0});
    QVERIFY(first && second);
    QVERIFY(first.value().contours == second.value().contours);
}

// From here on docs/hbl-format.md, "Text": every line stands by itself, at the left end,
// the middle or the right end of the advances of its letters.
void TestText::alignment() {
    if (!installed(kNoto))
        QSKIP("Noto Sans is not installed");
    const QString h = QStringLiteral("H"), i = QStringLiteral("I");
    const double wh = advanceOf(kNoto, h), wi = advanceOf(kNoto, i);
    QVERIFY(wh > wi + 10.0);
    doc::TextShape shape = shapeOf(kNoto, QStringLiteral("H\n\nI"));
    shape.lineSpacing = 1.5;
    QVERIFY(standsAt(shape, {{i, {0, -300}}, {h, {0, 0}}}) ||
            standsAt(shape, {{h, {0, 0}}, {i, {0, -300}}}));
    shape.align = doc::TextAlign::Center;
    QVERIFY(standsAt(shape, {{h, {-wh / 2, 0}}, {i, {-wi / 2, -300}}}));
    shape.align = doc::TextAlign::Right;
    QVERIFY(standsAt(shape, {{h, {-wh, 0}}, {i, {-wi, -300}}}));

    // Spaces are letters, at the end of a line too.
    const double space = advanceOf(kNoto, QStringLiteral(" "));
    QVERIFY(space > 10.0);
    shape.text = QStringLiteral("H ");
    QVERIFY(standsAt(shape, {{h, {-wh - space, 0}}}));

    // x and y belong to the command.
    shape = shapeOf(kNoto, h);
    shape.x = 30.0;
    shape.y = 40.0;
    QVERIFY(standsAt(shape, {{h, {0, 0}}}));
}

void TestText::letterSpacing() {
    if (!installed(kDejaVu))
        QSKIP("DejaVu Sans is not installed");
    const QString a = QStringLiteral("A"), v = QStringLiteral("V"), l = QStringLiteral("l");
    const double pair = advanceOf(kDejaVu, QStringLiteral("AV"));
    const double wa = advanceOf(kDejaVu, a), wv = advanceOf(kDejaVu, v);
    const double wl = advanceOf(kDejaVu, l);
    const double kerned = pair - wv;
    QVERIFY(kerned < wa - 1.0);

    // Added to the kerned distance, between the letters only.
    doc::TextShape shape = shapeOf(kDejaVu, QStringLiteral("AVl"));
    const double third = advanceOf(kDejaVu, shape.text) - wl;
    shape.letterSpacing = 0.5;
    QVERIFY(standsAt(shape, {{a, {0, 0}}, {v, {kerned + 50, 0}}, {l, {third + 100, 0}}}));
    const double width = third + 100 + wl;
    shape.align = doc::TextAlign::Right;
    QVERIFY(standsAt(
        shape, {{a, {-width, 0}}, {v, {kerned + 50 - width, 0}}, {l, {third + 100 - width, 0}}}));
    // A soft hyphen inside a line is not seen and gets no space.
    for (const QString& text : {QStringLiteral("A\u00ADVl"), QStringLiteral("\u00ADAV\u00ADl")}) {
        shape.text = text;
        QVERIFY(standsAt(
            shape,
            {{a, {-width, 0}}, {v, {kerned + 50 - width, 0}}, {l, {third + 100 - width, 0}}}));
    }
    // Every line counts its own letters.
    shape.text = QStringLiteral("l\nll");
    shape.lineSpacing = 1.0;
    QVERIFY(standsAt(shape, {{l, {-2 * wl - 50, -100}}, {l, {-wl, 0}}, {l, {-wl, -100}}}) ||
            standsAt(shape, {{l, {-2 * wl - 50, -100}}, {l, {-wl, -100}}, {l, {-wl, 0}}}));

    // Beyond their advance the letters run backwards. The width is the range they cover.
    shape = shapeOf(kDejaVu, QStringLiteral("Al"));
    shape.letterSpacing = -1.0;
    const double second = advanceOf(kDejaVu, shape.text) - wl - 100.0;
    QVERIFY(second < -10.0);
    QVERIFY(standsAt(shape, {{l, {0, 0}}, {a, {-second, 0}}}));
    shape.align = doc::TextAlign::Right;
    QVERIFY(standsAt(shape, {{l, {second - wa, 0}}, {a, {-wa, 0}}}));
    shape.align = doc::TextAlign::Center;
    const double middle = (second + wa) / 2;
    QVERIFY(standsAt(shape, {{l, {second - middle, 0}}, {a, {-middle, 0}}}));
}

void TestText::accentsStandOnTheirLetters_data() {
    QTest::addColumn<QString>("letter");
    QTest::addColumn<QString>("accents");
    // Not among the characters as one, so that the font has to put them together. DejaVu Sans
    // places all but the last by a point of the outline. Where both sides have one of the same
    // height, as with the acute and the grave, Qt is right.
    QTest::newRow("a, ogonek, macron") << QStringLiteral("\u0105") << QStringLiteral("\u0304");
    QTest::newRow("a, ogonek, acute") << QStringLiteral("\u0105") << QStringLiteral("\u0301");
    QTest::newRow("open e, macron") << QStringLiteral("\u025b") << QStringLiteral("\u0304");
    QTest::newRow("open o, grave") << QStringLiteral("\u0254") << QStringLiteral("\u0300");
    QTest::newRow("slashed o, macron") << QStringLiteral("\u00f8") << QStringLiteral("\u0304");
    QTest::newRow("c, macron, acute") << QStringLiteral("c") << QStringLiteral("\u0304\u0301");
    QTest::newRow("x, macron") << QStringLiteral("x") << QStringLiteral("\u0304");
}

// Qt 6.11 puts some of them below the letter.
void TestText::accentsStandOnTheirLetters() {
    if (!installed(kDejaVu))
        QSKIP("DejaVu Sans is not installed");
    QFETCH(const QString, letter);
    QFETCH(const QString, accents);
    const QString text = letter + accents;
    const auto boundsOfText = [](const doc::TextShape& shape) {
        const auto made = text::outlineOf(shape);
        return made ? boundsOf(made.value()) : geom::Bounds{};
    };
    const geom::Bounds alone = boundsOfText(shapeOf(kDejaVu, letter));
    QVERIFY(alone.max.y > 50.0);
    // Clear above the letter, and nothing below it.
    const auto isAbove = [&](const geom::Bounds& box) {
        return box.max.y > alone.max.y + 5.0 && box.max.y < alone.max.y + 60.0 &&
               std::abs(box.min.y - alone.min.y) < geom::tol::kSamePoint;
    };
    doc::TextShape shape = shapeOf(kDejaVu, text);
    const geom::Bounds straight = boundsOfText(shape);
    QVERIFY2(isAbove(straight), qPrintable(QStringLiteral("%1 to %2, the letter %3 to %4")
                                               .arg(straight.min.y)
                                               .arg(straight.max.y)
                                               .arg(alone.min.y)
                                               .arg(alone.max.y)));
    shape.text = text + text;
    shape.letterSpacing = 0.5;
    QVERIFY(isAbove(boundsOfText(shape)));

    doc::CurveTextShape along{.curve = *geom::ContourBuilder({0, 0}).lineTo({1000, 0}).open(),
                              .text = text,
                              .family = kDejaVu};
    along.em = 100.0;
    const auto made = text::outlineAlong(along);
    QVERIFY(made);
    QVERIFY(isAbove(boundsOf(made.value())));
}

// "fi" is one letter as the font sets it, and two as soon as letters are moved apart or together.
void TestText::ligatures() {
    if (!installed(kDejaVu))
        QSKIP("DejaVu Sans is not installed");
    const QString f = QStringLiteral("f"), l = QStringLiteral("l");
    // The non-joiner between them forbids the ligature.
    const QString two = QStringLiteral("f\u200Ci");
    doc::TextShape shape = shapeOf(kDejaVu, QStringLiteral("fi"));
    const auto ligature = text::outlineOf(shape);
    const auto apart = text::outlineOf(shapeOf(kDejaVu, two));
    QVERIFY(ligature && apart);
    if (ligature.value() == apart.value())
        QSKIP("This DejaVu Sans has no ligature fi");

    for (const double spacing : {1.0, 0.001, -0.02}) {
        shape = shapeOf(kDejaVu, QStringLiteral("fi"));
        shape.letterSpacing = spacing;
        const auto made = text::outlineOf(shape);
        shape.text = two;
        const auto expected = text::outlineOf(shape);
        QVERIFY(made && expected);
        QVERIFY2(made.value() == expected.value(), qPrintable(QString::number(spacing)));
    }
    // Where they stand is easier to see with "fl", as an "i" is a stroke and a dot.
    const QString flat = QStringLiteral("f\u200Cl");
    const double wl = advanceOf(kDejaVu, l);
    const double wf = advanceOf(kDejaVu, flat) - wl;
    const double before = advanceOf(kDejaVu, QStringLiteral("lf")) - advanceOf(kDejaVu, f);
    shape = shapeOf(kDejaVu, QStringLiteral("lfl"));
    shape.letterSpacing = 1.0;
    QVERIFY(standsAt(shape, {{l, {0, 0}}, {f, {before + 100, 0}}, {l, {before + wf + 200, 0}}}));
}

// The font has the ligature as a character too, so it is known how it looks.
void TestText::ligaturesStayWithoutSpacing() {
    if (!installed(kDejaVu))
        QSKIP("DejaVu Sans is not installed");
    doc::TextShape plain = shapeOf(kDejaVu, QStringLiteral("lfil"));
    doc::TextShape one = shapeOf(kDejaVu, QStringLiteral("l\uFB01l"));
    const auto same = [&] {
        const auto a = text::outlineOf(plain);
        const auto b = text::outlineOf(one);
        return a && b && a.value() == b.value();
    };
    QVERIFY(same());
    plain.letterSpacing = one.letterSpacing = -0.0;
    QVERIFY(same());
    plain.letterSpacing = one.letterSpacing = 1.0;
    QVERIFY(!same());
}

// Lam with alef is one letter in Arabic, also when letters are moved apart.
void TestText::requiredFormsStay() {
    if (!installed(kDejaVu))
        QSKIP("DejaVu Sans is not installed");
    doc::TextShape shape = shapeOf(kDejaVu, QStringLiteral("\u0644\u0627"));
    const auto tight = text::outlineOf(shape);
    shape.letterSpacing = 1.0;
    const auto spaced = text::outlineOf(shape);
    QVERIFY(tight && spaced);
    QVERIFY(tight.value() == spaced.value());
    shape.text = QStringLiteral("\u0644\u0644"); // two lams stay two
    const auto two = text::outlineOf(shape);
    shape.letterSpacing = 0.0;
    const auto close = text::outlineOf(shape);
    QVERIFY(two && close);
    QVERIFY(two.value() != close.value());
}

// A letter with its accents counts as one, and nothing comes between them.
void TestText::lettersAreUnits() {
    if (!installed(kDejaVu) || !installed(kNoto))
        QSKIP("DejaVu Sans or Noto Sans is not installed");
    const QString l = QStringLiteral("l");
    const double wl = advanceOf(kDejaVu, l);
    doc::TextShape shape = shapeOf(kDejaVu, l);
    shape.letterSpacing = 1.0;

    // The non-joiner keeps f and i apart, but is no letter of its own.
    shape.text = QStringLiteral("l\u200Cl");
    QVERIFY(standsAt(shape, {{l, {0, 0}}, {l, {wl + 100, 0}}}));

    // An accent stands above its letter, however tall that is.
    for (const QString& letter : {QStringLiteral("x"), QStringLiteral("H")}) {
        const double top = boxes(shapeOf(kNoto, letter)).at(0).max.y;
        auto both = boxes(shapeOf(kNoto, letter + u'\u030A'));
        QCOMPARE(both.size(), std::size_t{2});
        const double ring = std::max(both[0].min.y, both[1].min.y);
        QVERIFY2(ring > top && ring < top + 15.0, qPrintable(letter));
    }

    // "q" with a ring has no letter of its own in Unicode.
    const QString ring = QStringLiteral("q\u030A");
    const auto one = boxes(shapeOf(kNoto, ring));
    QCOMPARE(one.size(), std::size_t{2});
    shape = shapeOf(kNoto, QStringLiteral("l") + ring + l);
    shape.letterSpacing = 1.0;
    const auto three = boxes(shape);
    QCOMPARE(three.size(), std::size_t{4});
    const double before = advanceOf(kNoto, l) + 100.0;
    for (std::size_t i = 0; i < 2; ++i)
        QVERIFY(std::abs(three[i + 1].min.x - one[i].min.x - before) < geom::tol::kSamePoint);
    QVERIFY(std::abs(three[3].min.x - three[0].min.x - before - advanceOf(kNoto, ring) - 100) <
            geom::tol::kSamePoint);
}

void TestText::accentsBehindSigns_data() {
    QTest::addColumn<QString>("plain");
    QTest::addColumn<QString>("parted");
    QTest::newRow("between letters")
        << QStringLiteral("ox\u0301o") << QStringLiteral("ox\u200c\u0301o");
    QTest::newRow("two of them") << QStringLiteral("ox\u0323\u0301o")
                                 << QStringLiteral("ox\u200b\u0323\u200c\u0301o");
    QTest::newRow("on the last letter")
        << QStringLiteral("ox\u0301") << QStringLiteral("ox\u200c\u0301");
    QTest::newRow("read from the right") << QStringLiteral("\u05D3\u05E9\u05B7\u05D3")
                                         << QStringLiteral("\u05D3\u05E9\u200c\u05B7\u05D3");
}

// A sign that nobody sees takes the accent away from its letter in Qt, but not for the reader.
void TestText::accentsBehindSigns() {
    if (!installed(kDejaVu))
        QSKIP("DejaVu Sans is not installed");
    QFETCH(const QString, plain);
    QFETCH(const QString, parted);
    for (const double spacing : {0.0, 0.3, -0.1}) {
        doc::TextShape shape = shapeOf(kDejaVu, plain);
        shape.letterSpacing = spacing;
        const auto wanted = text::outlineOf(shape);
        shape.text = parted;
        const auto found = text::outlineOf(shape);
        QVERIFY(wanted && found);
        QCOMPARE(found.value().size(), wanted.value().size());
        for (std::size_t i = 0; i < wanted.value().size(); ++i) {
            const geom::Bounds a = found.value()[i].bounds();
            const geom::Bounds b = wanted.value()[i].bounds();
            QVERIFY2(geom::distance(a.min, b.min) < 0.01 && geom::distance(a.max, b.max) < 0.01,
                     qPrintable(QStringLiteral("%1: %2 %3")
                                    .arg(spacing)
                                    .arg(a.min.x - b.min.x)
                                    .arg(a.min.y - b.min.y)));
        }
    }
    // The accent is read the other way than its letter, and letters stand between them.
    doc::TextShape shape = shapeOf(kDejaVu, QStringLiteral("x\u202B\u0301\u05D3\u202Cx"));
    shape.letterSpacing = 0.3;
    QVERIFY(text::outlineOf(shape));
}

// Left and right are positions, and a number inside Hebrew reads from left to right.
void TestText::rightToLeft() {
    if (!installed(kDejaVu))
        QSKIP("DejaVu Sans is not installed");
    const QString dalet = QStringLiteral("\u05D3"), resh = QStringLiteral("\u05E8");
    const QString one = QStringLiteral("1"), l = QStringLiteral("l");
    const double wd = advanceOf(kDejaVu, dalet), wr = advanceOf(kDejaVu, resh);
    const double w1 = advanceOf(kDejaVu, one);
    const double wl = advanceOf(kDejaVu, l);
    doc::TextShape shape = shapeOf(kDejaVu, dalet + resh);
    QVERIFY(standsAt(shape, {{resh, {0, 0}}, {dalet, {wr, 0}}}));
    shape.letterSpacing = 0.25;
    QVERIFY(standsAt(shape, {{resh, {0, 0}}, {dalet, {wr + 25, 0}}}));
    shape.align = doc::TextAlign::Right;
    QVERIFY(standsAt(shape, {{resh, {-wd - 25 - wr, 0}}, {dalet, {-wd, 0}}}));

    // The first letters of both inner runs stand next to each other.
    shape = shapeOf(kDejaVu, l + dalet + one + l);
    shape.letterSpacing = 0.25;
    QVERIFY(standsAt(shape, {{l, {0, 0}},
                             {one, {wl + 25, 0}},
                             {dalet, {wl + w1 + 50, 0}},
                             {l, {wl + w1 + wd + 75, 0}}}));
    // Every line has its own direction: in the second one Latin letters go to the left.
    shape = shapeOf(kDejaVu, l + u'\n' + dalet + one + l);
    shape.lineSpacing = 1.0;
    shape.align = doc::TextAlign::Right;
    const double all = wd + w1 + wl;
    const std::pair<QString, Vec2> first{l, {-wl, 0}}, last{dalet, {-wd, -100}};
    QVERIFY(standsAt(shape, {{one, {-all, -100}}, {l, {w1 - all, -100}}, last, first}) ||
            standsAt(shape, {{one, {-all, -100}}, {l, {w1 - all, -100}}, first, last}));
}

// A style name decides alone. Without one, weight and italic do, and what is not installed
// is refused with a list of what is.
void TestText::styles() {
    if (!installed(kDejaVu))
        QSKIP("DejaVu Sans is not installed");
    const QStringList names = QFontDatabase::styles(kDejaVu);
    const QString bold = QStringLiteral("Bold");
    if (!names.contains(bold) || !names.contains(QStringLiteral("Book")))
        QSKIP("This DejaVu Sans has other styles");
    const auto widthOf = [](const QString& style, int weight, bool italic) {
        doc::TextShape shape = shapeOf(kDejaVu, QStringLiteral("I"));
        shape.style = style;
        shape.weight = weight;
        shape.italic = italic;
        const auto found = boxes(shape);
        return found.size() == 1 ? found[0].width() : 0.0;
    };
    const double regular = widthOf({}, 400, false), heavy = widthOf({}, 700, false);
    QVERIFY(regular > 0.0 && heavy > 1.3 * regular);
    QCOMPARE(widthOf(bold, 400, false), heavy);
    QCOMPARE(widthOf(bold, 400, true), heavy);
    QCOMPARE(widthOf(QStringLiteral("Book"), 700, false), regular);
    if (names.contains(QStringLiteral("Oblique")))
        QCOMPARE(widthOf({}, 400, true), widthOf(QStringLiteral("Oblique"), 400, false));

    doc::TextShape shape = shapeOf(kDejaVu, QStringLiteral("I"));
    shape.style = QStringLiteral("Bolder");
    auto made = text::outlineOf(shape);
    QVERIFY(!made);
    QCOMPARE(refusalOf(shape), QStringLiteral("font_not_found style"));
    // Plain names first, and those from light to heavy. macOS has a weight of its own for the
    // lightest one.
    qsizetype before = 0;
    for (const char* style :
         {"ExtraLight (", "Book (400)", "Bold (700)", "Condensed Oblique (400)"}) {
        const QString name = QLatin1String(style);
        if (!names.contains(name.first(name.indexOf(QStringLiteral(" (")))))
            continue;
        const qsizetype at = made.error().hint.indexOf(u' ' + name);
        QVERIFY2(at > before, qPrintable(made.error().hint));
        before = at;
    }
    shape.style.clear();
    for (const int weight : {399, 450, 900}) {
        shape.weight = weight;
        QCOMPARE(refusalOf(shape), QStringLiteral("font_not_found weight"));
    }
    if (installed(QStringLiteral("Noto Music"))) {
        shape = shapeOf(QStringLiteral("Noto Music"), QStringLiteral("\U0001D11E"));
        QCOMPARE(refusalOf(shape), QStringLiteral("accepted"));
        shape.italic = true;
        QCOMPARE(refusalOf(shape), QStringLiteral("font_not_found italic"));
        shape.italic = false;
        shape.weight = 700;
        QCOMPARE(refusalOf(shape), QStringLiteral("font_not_found weight"));
    }

    // Neither one of several families nor what the system puts in its place.
    for (const char* family : {"No Such Family 47, DejaVu Sans", "Monospace", "Helvetica"}) {
        const QString name = QString::fromLatin1(family);
        if (installed(name))
            continue;
        QCOMPARE(refusalOf(shapeOf(name, QStringLiteral("I"))),
                 QStringLiteral("font_not_found family"));
    }
    QCOMPARE(refusalOf(shapeOf(kDejaVu.toLower(), QStringLiteral("I"))),
             QStringLiteral("accepted"));

    for (const double em : {0.0, -1.0, std::nan(""), std::numeric_limits<double>::infinity()}) {
        shape = shapeOf(kDejaVu, QStringLiteral("I"));
        shape.em = em;
        QCOMPARE(refusalOf(shape), QStringLiteral("out_of_range em"));
    }
}

// Qt names such a family "C059 [UKWN]" and never calls it an exact match of "C059".
void TestText::oneNameOfTwoMakers() {
    int tried = 0;
    for (const QString& family : QFontDatabase::families()) {
        const qsizetype maker = family.indexOf(QStringLiteral(" ["));
        if (maker < 0 || tried == 3)
            continue;
        const QString bare = family.first(maker);
        for (const QString& name : {bare, family}) {
            for (const QString& style : QFontDatabase::styles(family)) {
                doc::TextShape shape = shapeOf(name, QStringLiteral("A"));
                shape.style = style;
                const QString answer = refusalOf(shape);
                QVERIFY2(answer == u"accepted" || answer == u"letters_missing text",
                         qPrintable(name + u' ' + style + u' ' + answer));
            }
        }
        ++tried;
    }
    if (tried == 0)
        QSKIP("No family of two makers is installed");
}

void TestText::whatNoFontSets() {
    if (!installed(kNoto))
        QSKIP("Noto Sans is not installed");
    for (const char16_t c : {u'\t', u'\r', u'\v', u'\0', u'\u0085', u'\u2028', u'\u2029'}) {
        const auto made =
            text::outlineOf(shapeOf(kNoto, QStringLiteral("a") + QChar(c) + QStringLiteral("b")));
        QVERIFY(!made);
        QCOMPARE(made.error().code, QStringLiteral("invalid_format"));
        QCOMPARE(made.error().argument, QStringLiteral("text"));
        QVERIFY2(made.error().message.contains(
                     QStringLiteral("U+%1").arg(uint{c}, 4, 16, QLatin1Char('0')).toUpper()),
                 qPrintable(made.error().message));
    }
    // Half a character. A font may have a sign for what it does not know.
    for (const char16_t c : {char16_t{0xd835}, char16_t{0xdc00}}) {
        const auto made =
            text::outlineOf(shapeOf(kNoto, QStringLiteral("a") + QChar(c) + QStringLiteral("b")));
        QVERIFY(!made);
        QCOMPARE(made.error().code, QStringLiteral("invalid_format"));
        QCOMPARE(made.error().argument, QStringLiteral("text"));
    }
    for (const QString& empty : {QString(), QStringLiteral("  "), QStringLiteral("\n")}) {
        const auto made = text::outlineOf(shapeOf(kNoto, empty));
        QVERIFY(made && made.value().empty());
    }
}

void TestText::missingLetters() {
    if (!installed(kNoto))
        QSKIP("Noto Sans is not installed");
    // On every line, each once, and not the soft hyphen that the font shares a place with.
    const auto made = text::outlineOf(
        shapeOf(kNoto, QStringLiteral("a\u6F22\u6F22\nb\u00AD\u5B57\nc\U0002070E")));
    QVERIFY(!made);
    QCOMPARE(made.error().code, QStringLiteral("letters_missing"));
    QCOMPARE(made.error().argument, QStringLiteral("text"));
    QVERIFY2(made.error().message.endsWith(QStringLiteral(" \u6F22, \u5B57, \U0002070E.")),
             qPrintable(made.error().message));
    // Unicode counts this sign as a format character, but it is drawn.
    QCOMPARE(refusalOf(shapeOf(kNoto, QStringLiteral("a\u0600"))),
             QStringLiteral("letters_missing text"));
    // What only changes the look of a letter is not named with it.
    const auto varied = text::outlineOf(shapeOf(kNoto, QStringLiteral("\u6F22\uFE00")));
    QVERIFY(!varied);
    QVERIFY2(varied.error().message.endsWith(QStringLiteral(" \u6F22.")),
             qPrintable(varied.error().message));
    // A joiner and a variation selector are requests, which a font may ignore.
    for (const char16_t c : {u'\u200D', u'\uFE0F', u'\u00AD', u'\u200E'})
        QCOMPARE(refusalOf(shapeOf(kNoto, QStringLiteral("a") + QChar(c) + QStringLiteral("b"))),
                 QStringLiteral("accepted"));
    // One that the font lacks leaves nothing behind.
    const auto plain = boxes(shapeOf(kNoto, QStringLiteral("a")));
    for (const QString& selector : {QStringLiteral("\uFE00"), QStringLiteral("\U000E0100")}) {
        const auto ignored = boxes(shapeOf(kNoto, u'a' + selector));
        QCOMPARE(ignored.size(), plain.size());
        QVERIFY(std::abs(ignored[0].width() - plain[0].width()) < 1e-9);
    }
}

void TestText::pictures() {
    const QString emoji = QStringLiteral("Noto Color Emoji");
    if (!installed(emoji))
        QSKIP("Noto Color Emoji is not installed");
    const QRawFont raw = QRawFont::fromFont(QFont(emoji));
    if (raw.fontTable("CBDT").isEmpty() && raw.fontTable("sbix").isEmpty())
        QSKIP("This Noto Color Emoji has outlines");
    QCOMPARE(refusalOf(shapeOf(emoji, QStringLiteral("\U0001F600"))),
             QStringLiteral("outline_failed family"));
    // A space has no picture, and needs none. Asked second, because Qt then no longer knows
    // the units of such a font.
    if (raw.supportsCharacter(u' '))
        QCOMPARE(refusalOf(shapeOf(emoji, QStringLiteral(" "))), QStringLiteral("accepted"));
}

// The command with real fonts, from the text to the object.
void TestText::drawsText() {
    if (!installed(kNoto))
        QSKIP("Noto Sans is not installed");
    doc::Registry registry;
    QVERIFY(doc::addTextCommands(registry, text::outlineOf));
    doc::Session session(registry, test::emptyProject());
    const QJsonObject args{{QStringLiteral("on"), QStringLiteral("s1")},
                           {QStringLiteral("text"), QStringLiteral("\u0104H\nI")},
                           {QStringLiteral("family"), kNoto},
                           {QStringLiteral("em"), 20},
                           {QStringLiteral("align"), QStringLiteral("right")},
                           {QStringLiteral("letter_spacing"), 0.1},
                           {QStringLiteral("at"), QJsonArray{50, 60}}};
    const auto done = session.run(QStringLiteral("draw.text"), args, doc::Author::Cli);
    QVERIFY2(done, done ? "" : qPrintable(done.error().message));
    const auto& objects = session.project().sheets.front()->layers.front()->objects;
    QCOMPARE(objects.size(), std::size_t{1});
    const auto* path = std::get_if<doc::Path>(&objects.front()->content);
    QVERIFY(path);
    const auto* shape = std::get_if<doc::TextShape>(&path->live);
    QVERIFY(shape);
    const auto expected = text::outlineOf(*shape);
    QVERIFY(expected);
    const geom::Bounds want = boundsOf(expected.value());
    const geom::Bounds have = boundsOf(path->contours);
    QVERIFY(distance(have.min, want.min + Vec2{50, 60}) < geom::tol::kSamePoint);
    QVERIFY(distance(have.max, want.max + Vec2{50, 60}) < geom::tol::kSamePoint);
    QVERIFY(have.max.x < 50.0 && have.min.y < 60.0 - 20.0);
}

// "DejaVu Sans", "Condensed" is also "DejaVu Sans Condensed", "Book", and the list of installed
// fonts has both. They are the same letters, and not those of a neighbour.
void TestText::otherNames() {
    if (!installed(kDejaVu) || !installed(kDejaVu + QStringLiteral(" Condensed")))
        QSKIP("DejaVu Sans Condensed is not installed");
    const auto of = [](const QString& family, const QString& style, int weight, bool isItalic) {
        doc::TextShape shape = shapeOf(family, QStringLiteral("Rag"));
        shape.style = style;
        shape.weight = weight;
        shape.italic = isItalic;
        return shape;
    };
    const QString narrow = kDejaVu + QStringLiteral(" Condensed");
    const std::vector<std::tuple<const char*, const char*, int, bool>> pairs{
        {"Book", "Condensed", 400, false},
        {"Bold", "Condensed Bold", 700, false},
        {"Oblique", "Condensed Oblique", 400, true},
        {"Bold Oblique", "Condensed Bold Oblique", 700, true}};
    std::vector<std::vector<Contour>> all;
    for (const auto& [style, main, weight, isItalic] : pairs) {
        const auto made = text::outlineOf(of(narrow, QString::fromLatin1(style), weight, isItalic));
        QVERIFY2(made, made ? "" : qPrintable(made.error().message));
        const auto same = text::outlineOf(of(kDejaVu, QString::fromLatin1(main), weight, isItalic));
        QVERIFY2(same, same ? "" : qPrintable(same.error().message));
        QVERIFY(made.value() == same.value());
        for (const auto& other : all)
            QVERIFY(made.value() != other);
        all.push_back(made.value());
    }
    // But not one that no font has of that family, whatever the system takes instead.
    QCOMPARE(refusalOf(of(narrow, QStringLiteral("Condensed Bold"), 700, false)),
             QStringLiteral("font_not_found style"));
    QCOMPARE(refusalOf(of(narrow, QStringLiteral("book"), 400, false)),
             QStringLiteral("font_not_found style"));
    QCOMPARE(refusalOf(of(narrow, QStringLiteral("ExtraLight"), 200, false)),
             QStringLiteral("font_not_found style"));
}

void TestText::givesUp() {
    if (!installed(kDejaVu))
        QSKIP("DejaVu Sans is not installed");
    const doc::TextShape shape = shapeOf(kDejaVu, QStringLiteral("Raggedly\nRaggedly\nRaggedly"));
    int asked = 0;
    const auto whole = text::outlineOf(shape, [&] { return ++asked > 0; });
    QVERIFY(whole);
    QVERIFY(whole.value() == text::outlineOf(shape).value());
    QVERIFY(asked > 20);
    // Wherever it is.
    for (int last = 0; last < asked; ++last) {
        int now = 0;
        const auto made = text::outlineOf(shape, [&] { return now++ < last; });
        QVERIFY2(!made, qPrintable(QString::number(last)));
        QCOMPARE(made.error().code, QStringLiteral("cancelled"));
        QVERIFY(now <= last + 4);
    }
}

// Letters on top of each other take long. The command stops soon, wherever it is.
void TestText::commandsGiveUp() {
    if (!installed(kDejaVu))
        QSKIP("DejaVu Sans is not installed");
    struct Watch final : doc::RunWatch {
        bool isCancelled() const override { return asked >= last; }
        void progress(std::optional<double>, const QString&) override { ++asked; }
        std::optional<doc::Error> admit(const doc::Reply&, const doc::Project*) override {
            return {};
        }
        int asked = 0;
        int last = 0;
    };
    doc::Registry registry;
    QVERIFY(doc::addTextCommands(registry, text::outlineOf));
    doc::Session session(registry, test::emptyProject());
    QJsonObject args{{QStringLiteral("on"), QStringLiteral("s1")},
                     {QStringLiteral("text"), QStringLiteral("Raggedly\nRaggedly\nRaggedly")},
                     {QStringLiteral("family"), kDejaVu},
                     {QStringLiteral("em"), 20},
                     {QStringLiteral("line_spacing"), 0.01},
                     {QStringLiteral("at"), QJsonArray{50, 60}}};
    const auto isGivenUp = [&](const QString& command) {
        Watch all;
        all.last = std::numeric_limits<int>::max();
        doc::Session copy(registry, session.project());
        if (!copy.run(command, args, doc::Author::Cli, {}, &all) || all.asked < 20)
            return false;
        for (const int last : {1, all.asked / 2, all.asked - 1}) {
            Watch watch;
            watch.last = last;
            const auto revision = session.revision();
            const auto done = session.run(command, args, doc::Author::Cli, {}, &watch);
            if (done || done.error().code != QStringLiteral("cancelled") ||
                session.revision() != revision || watch.asked != last)
                return false;
        }
        return true;
    };
    QVERIFY(isGivenUp(QStringLiteral("draw.text")));
    const auto drawn = session.run(QStringLiteral("draw.text"), args, doc::Author::Cli);
    QVERIFY(drawn);
    args = {{QStringLiteral("object"), drawn.value().value[QStringLiteral("id")]},
            {QStringLiteral("text"), QStringLiteral("Ruggedly\nRuggedly\nRuggedly")}};
    QVERIFY(isGivenUp(QStringLiteral("shape.text")));
}

// Uniting a thousand accents took longer than 40 s.
void TestText::sameLetterOnOnePlace() {
    if (!installed(kDejaVu))
        QSKIP("DejaVu Sans is not installed");
    const auto accented = [](int accents) {
        return QStringLiteral("x") + QString(accents, QChar(0x301));
    };
    const test::WorkTimer timer;
    const auto once = text::outlineOf(shapeOf(kDejaVu, accented(1)));
    const auto often = text::outlineOf(shapeOf(kDejaVu, accented(1000)));
    QVERIFY(once && often);
    QCOMPARE(once.value().size(), 2U);
    QVERIFY(once.value() == often.value());
    // Whole lines, and letters with a hole.
    doc::TextShape lines =
        shapeOf(kDejaVu, QStringLiteral("o") + QStringLiteral("\no").repeated(500));
    lines.lineSpacing = 0.0;
    const auto stacked = text::outlineOf(lines);
    QVERIFY(stacked);
    QVERIFY(stacked.value() == text::outlineOf(shapeOf(kDejaVu, QStringLiteral("o"))).value());
    QVERIFY2(timer.isWithin(3000), qPrintable(QString::number(timer.elapsed())));
}

// 10,000 crosses on top of each other would need far more memory than there is.
void TestText::refusesTooManyCrossings() {
    if (!installed(kDejaVu))
        QSKIP("DejaVu Sans is not installed");
    QStringList lines;
    for (int i = 0; i < 100; ++i)
        lines << QString(99, u'X');
    doc::TextShape shape = shapeOf(kDejaVu, lines.join(u'\n'));
    shape.letterSpacing = -0.65;
    shape.lineSpacing = 0.001;
    QCOMPARE(refusalOf(shape), QStringLiteral("limit text"));
}

// A font can have its names in several languages. The system lists one of them, and which one can
// depend on its own language: a text drawn in one country has to be found again in another.
void TestText::findsEveryName() {
    const QString english = QStringLiteral("Hobel Probe Sans");
    const QString german = QStringLiteral("Hobel Probe Schrift");
    const auto names = [&](const char* style, const char* stil) {
        return std::vector<test::MadeFont::Name>{{0x407, 1, german},
                                                 {0x407, 2, QString::fromLatin1(stil)},
                                                 {0x409, 1, english},
                                                 {0x409, 2, QString::fromLatin1(style)}};
    };
    QVERIFY(QFontDatabase::addApplicationFontFromData(
                test::MadeFont::ofSquares(names("Regular", "Standard"), 1)) >= 0);
    QVERIFY(QFontDatabase::addApplicationFontFromData(
                test::MadeFont::ofSquares(names("Bold", "Fett"), 2, true)) >= 0);

    const auto squares = [&](const QString& family, const char* style, int weight = 400) {
        doc::TextShape shape = shapeOf(family, QStringLiteral("A"));
        shape.style = QString::fromLatin1(style);
        shape.weight = weight;
        const auto letters = text::outlineOf(shape);
        return letters ? QString::number(letters.value().size())
                       : letters.error().code + u' ' + letters.error().argument;
    };
    text::FontName listed;
    for (const QString& family : {english, german}) {
        QCOMPARE(squares(family, "Regular"), QStringLiteral("1"));
        QCOMPARE(squares(family, "Standard"), QStringLiteral("1"));
        QCOMPARE(squares(family, "Bold"), QStringLiteral("2"));
        QCOMPARE(squares(family, "Fett"), QStringLiteral("2"));
        QCOMPARE(squares(family, ""), QStringLiteral("1"));
        QCOMPARE(squares(family, "", 700), QStringLiteral("2"));
        QCOMPARE(squares(family, "Halbfett"), QStringLiteral("font_not_found style"));
        QCOMPARE(squares(family, "", 300), QStringLiteral("font_not_found weight"));

        // Whatever a font was called, the list has it once.
        for (const char* style : {"Bold", "Fett"}) {
            const auto found =
                text::installedFont({family, QString::fromLatin1(style)}, 400, false);
            if (listed.family.isEmpty())
                listed = found;
            QCOMPARE(found.family, listed.family);
            QCOMPARE(found.style, listed.style);
            QVERIFY(QFontDatabase::styles(found.family).contains(found.style));
        }
    }
    QCOMPARE(squares(QStringLiteral("Hobel Probe"), ""), QStringLiteral("font_not_found family"));
    QVERIFY(text::installedFont({QStringLiteral("Hobel Probe"), {}}, 400, false).family.isEmpty());
}

// "A" in this font, as the number of its squares, or why there is none.
static QString squaresIn(const QString& family, const QString& style = {}) {
    doc::TextShape shape = shapeOf(family, QStringLiteral("A"));
    shape.style = style;
    const auto letters = text::outlineOf(shape);
    return letters ? QString::number(letters.value().size())
                   : letters.error().code + u' ' + letters.error().argument;
}

// A weight of its own often has two families: one for older programs, and that of the others. The
// second one is then a name of two families in the list, and still means the one.
void TestText::findsNamesNextToAnotherWeight() {
    const auto add = [](const std::vector<test::MadeFont::Name>& names, int squares, bool isBold) {
        return QFontDatabase::addApplicationFontFromData(
                   test::MadeFont::ofSquares(names, squares, isBold)) >= 0;
    };
    QVERIFY(add({{0x407, 1, QStringLiteral("Hobel Nachbar")},
                 {0x407, 2, QStringLiteral("Standard")},
                 {0x409, 1, QStringLiteral("Hobel Next")},
                 {0x409, 2, QStringLiteral("Regular")}},
                1, false));
    QCOMPARE(squaresIn(QStringLiteral("Hobel Nachbar")), QStringLiteral("1"));
    QVERIFY(add({{0x407, 1, QStringLiteral("Hobel Nachbar Schwer")},
                 {0x407, 2, QStringLiteral("Standard")},
                 {0x407, 16, QStringLiteral("Hobel Nachbar")},
                 {0x407, 17, QStringLiteral("Schwer")},
                 {0x409, 1, QStringLiteral("Hobel Next Heavy")},
                 {0x409, 2, QStringLiteral("Regular")},
                 {0x409, 16, QStringLiteral("Hobel Next")},
                 {0x409, 17, QStringLiteral("Heavy")}},
                2, true));
    QCOMPARE(squaresIn(QStringLiteral("Hobel Nachbar")), QStringLiteral("1"));
    QCOMPARE(squaresIn(QStringLiteral("Hobel Nachbar"), QStringLiteral("Standard")),
             QStringLiteral("1"));
    QCOMPARE(squaresIn(QStringLiteral("Hobel Nachbar"), QStringLiteral("Schwer")),
             QStringLiteral("2"));
}

// The list of families is the same before and after, but the name is no longer one of the font.
void TestText::forgetsNamesOfRemovedFonts() {
    const auto names = [](const QString& german) {
        return std::vector<test::MadeFont::Name>{{0x407, 1, german},
                                                 {0x407, 2, QStringLiteral("Standard")},
                                                 {0x409, 1, QStringLiteral("Hobel Change")},
                                                 {0x409, 2, QStringLiteral("Regular")}};
    };
    const QString before = QStringLiteral("Hobel Wechsel");
    const QString after = QStringLiteral("Hobel Tausch");
    const int first =
        QFontDatabase::addApplicationFontFromData(test::MadeFont::ofSquares(names(before), 1));
    QVERIFY(first >= 0);
    QCOMPARE(squaresIn(before), QStringLiteral("1"));
    QVERIFY(QFontDatabase::removeApplicationFont(first));
    QVERIFY(QFontDatabase::addApplicationFontFromData(test::MadeFont::ofSquares(names(after), 2)) >=
            0);
    QCOMPARE(squaresIn(before), QStringLiteral("font_not_found family"));
    QCOMPARE(squaresIn(after), QStringLiteral("2"));
}

// Whoever asks for a family by a name in another language must find that name in the message, not
// the one that the system lists.
void TestText::refusalsNameTheFamilyAskedFor() {
    const QString asked = QStringLiteral("Hobel Absage");
    QVERIFY(QFontDatabase::addApplicationFontFromData(
                test::MadeFont::ofSquares({{0x407, 1, asked},
                                           {0x407, 2, QStringLiteral("Standard")},
                                           {0x409, 1, QStringLiteral("Hobel Refusal")},
                                           {0x409, 2, QStringLiteral("Regular")}},
                                          1)) >= 0);
    QCOMPARE(squaresIn(asked), QStringLiteral("1"));

    doc::TextShape shape;
    shape.text = QStringLiteral("A");
    shape.em = 10.0;
    shape.family = asked;
    doc::TextShape heavy = shape;
    heavy.weight = 900;
    doc::TextShape slanted = shape;
    slanted.italic = true;
    doc::TextShape styled = shape;
    styled.style = QStringLiteral("Schmal");
    doc::TextShape missing = shape;
    missing.text = QStringLiteral("B");
    for (const auto& [wrong, argument] : {std::pair(heavy, "weight"), std::pair(slanted, "italic"),
                                          std::pair(styled, "style"), std::pair(missing, "text")}) {
        const auto made = text::outlineOf(wrong);
        QVERIFY2(!made, argument);
        QCOMPARE(made.error().argument, QString::fromLatin1(argument));
        QVERIFY2(made.error().message.contains(asked), qPrintable(made.error().message));
    }
}

// They are not all collected first: each takes about a megabyte.
void TestText::refusesTooManyPoints() {
    const QString family = QStringLiteral("Hobel Test Squares");
    const int font =
        QFontDatabase::addApplicationFontFromData(test::MadeFont::ofSquares(family, 3000));
    QVERIFY(font >= 0);
    const auto letters = [&](int count) { return shapeOf(family, QString(count, u'A')); };

    const auto two = text::outlineOf(letters(2));
    QVERIFY(two);
    QCOMPARE(two.value().size(), std::size_t(6000));

    int asked = 0;
    const auto counted = [&] { return ++asked > 0; };
    const auto many = text::outlineOf(letters(400), counted);
    QVERIFY(!many);
    QCOMPARE(many.error().code, QStringLiteral("limit"));
    QCOMPARE(many.error().argument, QStringLiteral("text"));
    QVERIFY2(asked < 200, qPrintable(QString::number(asked)));

    doc::CurveTextShape bent{.curve = *geom::ContourBuilder({0, 0}).lineTo({1e6, 0}).open()};
    bent.text = QString(400, u'A');
    bent.family = family;
    bent.em = 10.0;
    asked = 0;
    const auto along = text::outlineAlong(bent, counted);
    QVERIFY(!along);
    QCOMPARE(along.error().code, QStringLiteral("limit"));
    QVERIFY(QFontDatabase::removeApplicationFont(font));
}

// Counted over all lines together, and as early along a curve.
void TestText::refusesTooManyPointsInLines() {
    const QString family = QStringLiteral("Hobel Test Squares");
    const int font =
        QFontDatabase::addApplicationFontFromData(test::MadeFont::ofSquares(family, 3000));
    QVERIFY(font >= 0);
    const int letters = 400;
    const doc::TextShape shape = shapeOf(family, QStringLiteral("A\n").repeated(letters));
    int asked = 0;
    const auto counted = [&] { return ++asked > 0; };
    const auto lines = text::outlineOf(shape, counted);
    QVERIFY(!lines);
    QCOMPARE(lines.error().code, QStringLiteral("limit"));
    QVERIFY2(asked < 2 * 200, qPrintable(QString::number(asked)));

    doc::CurveTextShape bent{.curve = *geom::ContourBuilder({0, 0}).lineTo({1e6, 0}).open()};
    bent.text = QString(letters, u'A');
    bent.family = family;
    bent.em = 10.0;
    asked = 0;
    const auto along = text::outlineAlong(bent, counted);
    QVERIFY(!along);
    QCOMPARE(along.error().code, QStringLiteral("limit"));
    // Once for each to find its place, and then only until there are too many.
    QVERIFY2(asked < letters + 200, qPrintable(QString::number(asked)));
    QVERIFY(QFontDatabase::removeApplicationFont(font));
}

// The same twelve letters fifty times: more than two million places to cut the outlines at, but
// not too many parts come of them. Refused before they are cut, as that takes ten times as long.
void TestText::refusesThemBeforeCutting() {
    if (!installed(kDejaVu))
        QSKIP("DejaVu Sans is not installed");
    doc::TextShape shape = shapeOf(kDejaVu, QStringList(50, QString(12, u'X')).join(u'\n'));
    shape.em = 10.0;
    shape.letterSpacing = -0.6;
    shape.lineSpacing = 0.000001;
    QCOMPARE(refusalOf(shape), QStringLiteral("limit text"));
}

// The host runs its commands on a thread of its own.
void TestText::onAnotherThread() {
    if (!installed(kNoto))
        QSKIP("Noto Sans is not installed");
    doc::TextShape shape = shapeOf(kNoto, kLithuanian);
    shape.letterSpacing = 0.1;
    const auto here = text::outlineOf(shape);
    QVERIFY(here);
    std::vector<std::vector<Contour>> made(2);
    std::vector<std::unique_ptr<QThread>> threads;
    for (auto& result : made)
        threads.emplace_back(QThread::create([&result, &shape] {
            if (auto outline = text::outlineOf(shape))
                result = std::move(outline).value();
        }));
    for (const auto& thread : threads)
        thread->start();
    for (const auto& thread : threads)
        QVERIFY(thread->wait());
    QVERIFY(made[0] == here.value() && made[1] == here.value());
}

// Qt would end the whole program.
void TestText::needsAnApplication() {
    QCOMPARE(withoutApplication, QStringLiteral("internal_error family"));
}

// Fonts need a QGuiApplication, and the tests must run without a display.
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
    withoutApplication = refusalOf(shapeOf(kNoto, QStringLiteral("A")));
    QGuiApplication app(count, arguments.data());
    TestText test;
    return QTest::qExec(&test,
                        hobel::test::withOutput(hobel::test::argumentsForPart(*test.metaObject())));
}

#include "tst_text.moc"
