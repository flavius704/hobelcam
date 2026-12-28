// SPDX-License-Identifier: EUPL-1.2
// Reviewer's checks for lines of text longer than the 4096 units that Qt shapes in one go.
#include "support/made_font.h"
#include "support/test_main.h"
#include "text/outline.h"

#include <QFontDatabase>
#include <QGuiApplication>
#include <QTest>

#include <algorithm>
#include <cmath>

using namespace hobel;

namespace {

const QString kFamily = QStringLiteral("DejaVu Sans");

} // namespace

class ReviewLongLines : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() {
        if (!QFontDatabase::families().contains(kFamily))
            QSKIP("DejaVu Sans is not installed");
    }
    void lettersOfTwoUnits();
    void marksStayAtTheirLetters();
    void kerningGoesOn();
    void widerThanCanBeCounted();
    void alongACurve();
};

// What Qt shapes in one go comes out right up to the last letter, and one more is refused: Qt would
// cut the line anywhere, and before this rule the letter there broke into two signs for unknown
// letters.
void ReviewLongLines::lettersOfTwoUnits() {
    // A double-struck A, U+1D538. The space puts one astride the end of a run.
    const QString letter = QString::fromUcs4(U"\U0001D538");
    const auto one = text::outline(letter, {kFamily});
    if (!one)
        QSKIP("This DejaVu Sans has no double-struck letters");
    const auto most = text::outline(letter.repeated(2048), {kFamily});
    QVERIFY(most);
    QCOMPARE(most.value().contours.size(), 2048 * one.value().contours.size());
    for (const QString& more : {letter.repeated(2049), u' ' + letter.repeated(2048)}) {
        const auto refused = text::outline(more, {kFamily});
        QVERIFY(!refused);
        QCOMPARE(refused.error().code, QStringLiteral("out_of_range"));
        QCOMPARE(refused.error().argument, QStringLiteral("text"));
        QVERIFY(refused.error().message.isValidUtf16());
        // On two lines there is room for all of them.
        const auto two = text::outline(more.chopped(2048) + u'\n' + more.last(2048), {kFamily});
        QVERIFY2(two, two ? "" : qPrintable(two.error().message));
    }
}

void ReviewLongLines::marksStayAtTheirLetters() {
    // q with dots above and below: no letter of its own, so the font places the marks.
    const QString letter = QStringLiteral("q\u0308\u0323");
    constexpr int kLetters = 1365;
    const auto one = text::outline(letter, {kFamily});
    const auto many = text::outline(letter.repeated(kLetters), {kFamily});
    QVERIFY(one && many);
    const double step = many.value().width / kLetters;
    double worst = 0.0;
    for (const auto& contour : many.value().contours) {
        const geom::Vec2 at = contour.bounds().min;
        double nearest = 1e9;
        for (const auto& own : one.value().contours) {
            const geom::Vec2 first = own.bounds().min;
            const double which = std::round((at.x - first.x) / step);
            nearest = std::min(nearest, std::hypot(at.x - first.x - which * step, at.y - first.y));
        }
        worst = std::max(worst, nearest);
    }
    QVERIFY2(worst < 0.01, qPrintable(QStringLiteral("a mark is %1 mm off").arg(worst)));
}

void ReviewLongLines::kerningGoesOn() {
    const auto width = [](int pairs) {
        const auto text = text::outline(QStringLiteral("AV").repeated(pairs), {kFamily});
        return text ? text.value().width : 0.0;
    };
    const double pair = (width(1000) - width(500)) / 500;
    const double added = width(2048) - width(1000);
    QVERIFY2(std::abs(added - 1048 * pair) < 0.01,
             qPrintable(QStringLiteral("%1 mm off").arg(added - 1048 * pair)));
}

// The library counts in 64ths of a unit of the font with 32 bits. Beyond that a line went on at its
// other end, and nobody was told.
void ReviewLongLines::widerThanCanBeCounted() {
    const QString family = QStringLiteral("Hobel Test Wide Squares");
    QVERIFY(QFontDatabase::addApplicationFontFromData(test::MadeFont::ofSquares(
                {{0x409, 1, family}, {0x409, 2, QStringLiteral("Regular")}}, 1, false, 32000)) >=
            0);
    constexpr int kMost = (1 << 24) / 32000;
    const auto most = text::outline(QString(kMost, u'A'), {family, 2048.0});
    QVERIFY(most);
    QCOMPARE(most.value().contours.size(), std::size_t(kMost));
    QCOMPARE(most.value().contours.back().bounds().min.x, 32000.0 * (kMost - 1));
    for (const int count : {kMost + 1, 2000, 4000}) {
        const auto refused = text::outline(QString(count, u'A'), {family, 2048.0});
        QVERIFY(!refused);
        QCOMPARE(refused.error().code, QStringLiteral("out_of_range"));
    }
}

void ReviewLongLines::alongACurve() {
    doc::CurveTextShape shape{.curve = *geom::ContourBuilder({0, 0}).lineTo({1e6, 0}).open()};
    shape.family = kFamily;
    shape.text = QString(4096, u'l');
    shape.em = 10.0;
    const auto most = text::outlineAlong(shape);
    QVERIFY2(most, most ? "" : qPrintable(most.error().message));
    QCOMPARE(most.value().size(), std::size_t(4096));
    shape.text += u'l';
    const auto refused = text::outlineAlong(shape);
    QVERIFY(!refused);
    QCOMPARE(refused.error().code, QStringLiteral("out_of_range"));
}

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    ReviewLongLines tests;
    return QTest::qExec(&tests, hobel::test::withOutput(QCoreApplication::arguments()));
}

#include "review_long_lines.moc"
