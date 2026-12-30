// SPDX-License-Identifier: EUPL-1.2
// Two variable fonts whose default weight has no name among the others. For these the system takes
// the letters asked for or those of another weight, by chance and anew in every run. Wrong letters
// would therefore show only in some runs, in about two of three. In the font that gets wider
// towards its thin side they were not even those of the default weight.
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

constexpr int kDefaultWidth = 8;

bool write(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

QString familyOf(bool isWideWhenThin) {
    return isWideWhenThin ? QStringLiteral("Hobel Down") : QStringLiteral("Hobel Up");
}

// 100 and 700 have names, the default 400 has none. The letter gets wider on the way to 900, or on
// the way to 100.
QByteArray fontOf(bool isWideWhenThin) {
    QByteArray font = test::MadeFont::ofSquares({{0x409, 1, familyOf(isWideWhenThin)},
                                                 {0x409, 2, QStringLiteral("Regular")},
                                                 {0x409, 256, QStringLiteral("Weight")},
                                                 {0x409, 257, QStringLiteral("Thin")},
                                                 {0x409, 258, QStringLiteral("Bold")}},
                                                1, false, 2048, {{100, 257}, {700, 258}}, 400);
    // Where the change is at its full size, in the table "gvar": 1 is 900, -1 is 100.
    if (isWideWhenThin)
        font.replace(QByteArray::fromHex("8001000a000880004000"),
                     QByteArray::fromHex("8001000a00088000c000"));
    return font;
}

bool writeFonts(const QTemporaryDir& folder) {
    if (!folder.isValid())
        return false;
    for (const bool isWideWhenThin : {false, true})
        if (!write(folder.filePath(familyOf(isWideWhenThin) + QStringLiteral(".ttf")),
                   fontOf(isWideWhenThin)))
            return false;
    return write(folder.filePath(QStringLiteral("fonts.conf")),
                 QStringLiteral("<?xml version=\"1.0\"?><!DOCTYPE fontconfig SYSTEM \"fonts.dtd\">"
                                "<fontconfig><dir>%1</dir><cachedir>%1/cache</cachedir>"
                                "</fontconfig>")
                     .arg(folder.path())
                     .toUtf8());
}

} // namespace

class ReviewUnnamedWeight : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        if (!QFontDatabase::families().contains(familyOf(false)))
            QSKIP("Only fontconfig takes the fonts of a folder");
    }
    void neverTheLettersOfAnother_data();
    void neverTheLettersOfAnother();
};

void ReviewUnnamedWeight::neverTheLettersOfAnother_data() {
    QTest::addColumn<bool>("isWideWhenThin");
    QTest::addColumn<int>("weight");
    QTest::addColumn<int>("width");
    QTest::newRow("up, 100") << false << 100 << kDefaultWidth;
    QTest::newRow("up, 400") << false << 400 << kDefaultWidth;
    QTest::newRow("up, 700") << false << 700 << kDefaultWidth + 1024 * 3 / 5;
    QTest::newRow("down, 100") << true << 100 << kDefaultWidth + 1024;
    QTest::newRow("down, 400") << true << 400 << kDefaultWidth;
    QTest::newRow("down, 700") << true << 700 << kDefaultWidth;
}

void ReviewUnnamedWeight::neverTheLettersOfAnother() {
    QFETCH(const bool, isWideWhenThin);
    QFETCH(const int, weight);
    QFETCH(const int, width);
    doc::TextShape shape;
    shape.text = QStringLiteral("A");
    shape.family = familyOf(isWideWhenThin);
    shape.weight = weight;
    shape.em = 2048.0;
    const auto letters = text::outlineOf(shape);
    if (!letters) {
        // The default weight can always be had.
        QVERIFY2(weight != 400, qPrintable(letters.error().message));
        QCOMPARE(letters.error().code, QStringLiteral("font_not_found"));
        QCOMPARE(letters.error().argument, QStringLiteral("weight"));
        return;
    }
    const auto box = letters.value().front().bounds();
    QCOMPARE(qRound(box.max.x - box.min.x), width);
}

int main(int argc, char** argv) {
    // The system reads these when it is first asked for a font.
    QTemporaryDir folder;
    if (!writeFonts(folder))
        return 1;
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("FONTCONFIG_FILE", QFile::encodeName(folder.filePath(QStringLiteral("fonts.conf"))));
    QGuiApplication app(argc, argv);
    ReviewUnnamedWeight tests;
    return QTest::qExec(&tests, hobel::test::withOutput(QCoreApplication::arguments()));
}

#include "review_unnamed_weight.moc"
