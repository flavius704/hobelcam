// SPDX-License-Identifier: EUPL-1.2
#include "geom/intersect.h"
#include "geom/tolerance.h"
#include "text/outline.h"

#include <QFontDatabase>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QPainterPath>
#include <QRawFont>
#include <QTest>

#include <algorithm>
#include <cmath>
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

// Fonts need a QGuiApplication, and the tests must run without a display.
int main(int argc, char** argv) {
    std::vector<char*> arguments(argv, argv + argc);
    char platform[] = "-platform";
    char offscreen[] = "offscreen";
    arguments.push_back(platform);
    arguments.push_back(offscreen);
    int count = static_cast<int>(arguments.size());
    QGuiApplication app(count, arguments.data());
    TestText test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_text.moc"
