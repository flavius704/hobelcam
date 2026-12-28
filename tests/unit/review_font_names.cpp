// SPDX-License-Identifier: EUPL-1.2
// Fonts of the system, in a system set to German: every name of a font finds it, and the name that
// the window takes is one of its own list.
#include "support/made_font.h"
#include "support/test_main.h"
#include "text/outline.h"

#include <QFile>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QTemporaryDir>
#include <QTest>

using namespace hobel;

namespace {

constexpr int kGerman = 0x407;
constexpr int kEnglish = 0x409;

bool write(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

// Four styles in a family, as most fonts have them, and a third weight under a family name of its
// own, by which only older programs know it.
bool writeFonts(const QTemporaryDir& folder) {
    const auto names = [](const char* english, const char* german) {
        return std::vector<test::MadeFont::Name>{{kEnglish, 1, QStringLiteral("Hobel Sort")},
                                                 {kEnglish, 2, QString::fromLatin1(english)},
                                                 {kGerman, 1, QStringLiteral("Hobel Sorte")},
                                                 {kGerman, 2, QString::fromLatin1(german)}};
    };
    std::vector<test::MadeFont::Name> third{{kEnglish, 1, QStringLiteral("Hobel Sort Black")},
                                            {kEnglish, 2, QStringLiteral("Regular")},
                                            {kGerman, 1, QStringLiteral("Hobel Sorte Schwarz")},
                                            {kGerman, 2, QStringLiteral("Standard")},
                                            {kEnglish, 16, QStringLiteral("Hobel Sort")},
                                            {kEnglish, 17, QStringLiteral("Black")},
                                            {kGerman, 16, QStringLiteral("Hobel Sorte")},
                                            {kGerman, 17, QStringLiteral("Schwarz")}};
    // A variable font whose default is its thinnest weight, as many are. The names of the font are
    // those of that weight alone, the other weights have only the name of their style.
    const std::vector<test::MadeFont::Weight> weights{{100, 257}, {400, 258}, {700, 259}};
    std::vector<test::MadeFont::Name> variable{{kEnglish, 1, QStringLiteral("Hobel Wander Thin")},
                                               {kEnglish, 2, QStringLiteral("Regular")},
                                               {kEnglish, 16, QStringLiteral("Hobel Wander")},
                                               {kEnglish, 17, QStringLiteral("Thin")},
                                               {kEnglish, 256, QStringLiteral("Weight")},
                                               {kEnglish, 257, QStringLiteral("Thin")},
                                               {kEnglish, 258, QStringLiteral("Regular")},
                                               {kEnglish, 259, QStringLiteral("Bold")}};
    std::vector<test::MadeFont::Name> both{{kGerman, 1, QStringLiteral("Hobel Schritt Fein")},
                                           {kGerman, 2, QStringLiteral("Standard")},
                                           {kGerman, 16, QStringLiteral("Hobel Schritt")},
                                           {kGerman, 17, QStringLiteral("Fein")},
                                           {kGerman, 257, QStringLiteral("Fein")},
                                           {kGerman, 258, QStringLiteral("Standard")},
                                           {kGerman, 259, QStringLiteral("Fett")}};
    for (test::MadeFont::Name name : variable) {
        name.text.replace(QStringLiteral("Wander"), QStringLiteral("Stride"));
        both.push_back(name);
    }
    // Its default is the 400 of its own names, and the font has names only for two other weights.
    std::vector<test::MadeFont::Name> unnamed{{kEnglish, 1, QStringLiteral("Hobel Plank")},
                                              {kEnglish, 2, QStringLiteral("Regular")},
                                              {kEnglish, 256, QStringLiteral("Weight")},
                                              {kEnglish, 257, QStringLiteral("Thin")},
                                              {kEnglish, 258, QStringLiteral("Bold")}};
    return folder.isValid() &&
           write(
               folder.filePath(QStringLiteral("6.ttf")),
               test::MadeFont::ofSquares(unnamed, 1, false, 2048, {{100, 257}, {700, 258}}, 400)) &&
           write(folder.filePath(QStringLiteral("4.ttf")),
                 test::MadeFont::ofSquares(variable, 1, false, 2048, weights)) &&
           write(folder.filePath(QStringLiteral("5.ttf")),
                 test::MadeFont::ofSquares(both, 1, false, 2048, weights)) &&
           write(folder.filePath(QStringLiteral("1.ttf")),
                 test::MadeFont::ofSquares(names("Regular", "Standard"), 1)) &&
           write(folder.filePath(QStringLiteral("2.ttf")),
                 test::MadeFont::ofSquares(names("Bold", "Fett"), 2, true)) &&
           write(folder.filePath(QStringLiteral("3.ttf")),
                 test::MadeFont::ofSquares(third, 3, true)) &&
           write(folder.filePath(QStringLiteral("fonts.conf")),
                 QStringLiteral("<?xml version=\"1.0\"?><!DOCTYPE fontconfig SYSTEM \"fonts.dtd\">"
                                "<fontconfig><dir>%1</dir><cachedir>%1/cache</cachedir>"
                                "</fontconfig>")
                     .arg(folder.path())
                     .toUtf8());
}

} // namespace

class ReviewFontNames : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        if (!QFontDatabase::families().contains(QStringLiteral("Hobel Sorte")))
            QSKIP("Only fontconfig lists the fonts of a folder by their German names");
    }
    void everyName_data();
    void everyName();
    void neverAnotherWeight_data();
    void neverAnotherWeight();
    void everyListedWeight();
    void weightWithoutAStyle_data();
    void weightWithoutAStyle();
};

void ReviewFontNames::everyName_data() {
    QTest::addColumn<QString>("family");
    QTest::addColumn<QString>("style");
    QTest::addColumn<int>("squares");
    const auto row = [](const char* family, const char* style, int squares) {
        QTest::addRow("%s, %s", family, style)
            << QString::fromLatin1(family) << QString::fromLatin1(style) << squares;
    };
    for (const char* family : {"Hobel Sorte", "Hobel Sort"}) {
        row(family, "Standard", 1);
        row(family, "Regular", 1);
        row(family, "Fett", 2);
        row(family, "Bold", 2);
        row(family, "Schwarz", 3);
        row(family, "Black", 3);
    }
    row("Hobel Sorte Schwarz", "Standard", 3);
    // As the list of a system set to English has it.
    row("Hobel Sort Black", "Regular", 3);
}

void ReviewFontNames::everyName() {
    QFETCH(const QString, family);
    QFETCH(const QString, style);
    QFETCH(const int, squares);
    doc::TextShape shape;
    shape.text = QStringLiteral("A");
    shape.family = family;
    shape.style = style;
    shape.em = 10.0;
    const auto letters = text::outlineOf(shape);
    QVERIFY2(letters, letters ? "" : qPrintable(letters.error().message));
    QCOMPARE(letters.value().size(), std::size_t(squares));

    // The box of the window asks only for what its list does not have, and says that a font is not
    // installed if the answer is not in the list either.
    if (QFontDatabase::styles(family).contains(style))
        return;
    const auto listed = text::installedFont({family, style}, 400, false);
    QVERIFY2(
        QFontDatabase::styles(listed.family).contains(listed.style),
        qPrintable(
            QStringLiteral("\"%1\", \"%2\" is not in the list").arg(listed.family, listed.style)));
}

void ReviewFontNames::neverAnotherWeight_data() {
    QTest::addColumn<QString>("family");
    QTest::addColumn<QString>("style");
    QTest::addColumn<int>("weight");
    const auto row = [](const char* family, const char* style, int weight) {
        QTest::addRow("%s, %s", family, style)
            << QString::fromLatin1(family) << QString::fromLatin1(style) << weight;
    };
    row("Hobel Wander", "Thin", 100);
    row("Hobel Wander", "Regular", 400);
    row("Hobel Wander", "Bold", 700);
    // The list of the system has this one as well.
    row("Hobel Wander Thin", "Regular", 100);
    row("Hobel Schritt", "Fein", 100);
    row("Hobel Schritt", "Standard", 400);
    row("Hobel Schritt", "Fett", 700);
    row("Hobel Schritt Fein", "Standard", 100);
    // As the list of a system set to English has them.
    row("Hobel Stride", "Thin", 100);
    row("Hobel Stride", "Regular", 400);
    row("Hobel Stride", "Bold", 700);
    row("Hobel Stride Thin", "Regular", 100);
}

// A refusal is no fault here, only another weight than the one with that name.
void ReviewFontNames::neverAnotherWeight() {
    QFETCH(const QString, family);
    QFETCH(const QString, style);
    QFETCH(const int, weight);
    doc::TextShape shape;
    shape.text = QStringLiteral("A");
    shape.family = family;
    shape.style = style;
    shape.em = 2048.0;
    const auto letters = text::outlineOf(shape);
    if (!letters) {
        QCOMPARE(letters.error().code, QStringLiteral("font_not_found"));
        return;
    }
    const auto box = letters.value().front().bounds();
    QCOMPARE(qRound(box.max.x - box.min.x), 8 + 128 * (weight - 100) / 100);
}

// What the list of the window offers can be drawn, and in that weight.
void ReviewFontNames::everyListedWeight() {
    int seen = 0;
    for (const QString& family : QFontDatabase::families()) {
        if (!family.contains(u"Wander") && !family.contains(u"Schritt"))
            continue;
        for (const QString& style : QFontDatabase::styles(family)) {
            const QString name = family + u", " + style;
            doc::TextShape shape;
            shape.text = QStringLiteral("A");
            shape.family = family;
            shape.style = style;
            shape.em = 2048.0;
            const auto letters = text::outlineOf(shape);
            QVERIFY2(letters, qPrintable(name));
            const auto box = letters.value().front().bounds();
            const int weight = QFontDatabase::weight(family, style);
            QVERIFY2(qRound(box.max.x - box.min.x) == 8 + 128 * (weight - 100) / 100,
                     qPrintable(name));
            ++seen;
        }
    }
    QVERIFY(seen >= 6);
}

void ReviewFontNames::weightWithoutAStyle_data() {
    QTest::addColumn<QString>("family");
    QTest::addColumn<int>("weight");
    QTest::addColumn<int>("width"); // of the letter, 0 for a refusal
    QTest::addColumn<bool>("isSure");
    const auto row = [](const char* family, int weight, int width, bool isSure = true) {
        QTest::addRow("%s, %d", family, weight)
            << QString::fromLatin1(family) << weight << width << isSure;
    };
    row("Hobel Wander", 400, 8 + 3 * 128);
    row("Hobel Wander", 700, 8 + 6 * 128);
    row("Hobel Plank", 400, 8);
    // The system says 700 and draws 700 or 400, one time this and the next time that. The letters
    // of 400 are refused.
    row("Hobel Plank", 700, 8 + 1024 * 3 / 5, false);
    row("Hobel Plank", 900, 0);
}

void ReviewFontNames::weightWithoutAStyle() {
    QFETCH(const QString, family);
    QFETCH(const int, weight);
    QFETCH(const int, width);
    QFETCH(const bool, isSure);
    doc::TextShape shape;
    shape.text = QStringLiteral("A");
    shape.family = family;
    shape.weight = weight;
    shape.em = 2048.0;
    const auto letters = text::outlineOf(shape);
    if (width == 0 || (!isSure && !letters)) {
        QVERIFY(!letters);
        QCOMPARE(letters.error().code, QStringLiteral("font_not_found"));
        QCOMPARE(letters.error().argument, QStringLiteral("weight"));
        return;
    }
    QVERIFY(letters);
    const auto box = letters.value().front().bounds();
    QCOMPARE(qRound(box.max.x - box.min.x), width);
}

int main(int argc, char** argv) {
    // The system reads these when it is first asked for a font. It needs no description of the
    // language for the names.
    QTemporaryDir folder;
    if (!writeFonts(folder))
        return 1;
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("FONTCONFIG_FILE", QFile::encodeName(folder.filePath(QStringLiteral("fonts.conf"))));
    qputenv("LC_ALL", "de_DE.UTF-8");
    QGuiApplication app(argc, argv);
    text::forgetLanguage();
    ReviewFontNames tests;
    return QTest::qExec(&tests, hobel::test::withOutput(QCoreApplication::arguments()));
}

#include "review_font_names.moc"
