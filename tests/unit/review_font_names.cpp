// SPDX-License-Identifier: EUPL-1.2
// Fonts of the system, in a system set to German: every name of a font finds it, and the name that
// the window takes is one of its own list.
#include "support/made_font.h"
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
    return folder.isValid() &&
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
    return QTest::qExec(&tests, argc, argv);
}

#include "review_font_names.moc"
