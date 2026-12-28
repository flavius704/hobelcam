// SPDX-License-Identifier: EUPL-1.2
#include "shell/file_type.h"
#include "shell/program_icon.h"
#include "support/widget_test_main.h"

#include <QDir>
#include <QImage>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>

using namespace hobel;

namespace {

QString text(const char* s) {
    return QString::fromUtf8(s);
}

QString value(const QSettings& classes, const char* key) {
    return classes.value(text(key)).toString();
}

} // namespace

class TestFileType : public QObject {
    Q_OBJECT

private slots:
    void registers();
    void leavesTheChoiceOfAnother();
    void movesWithTheProgram();
    void showsTheSmallDrawings_data();
    void showsTheSmallDrawings();
    void showsThemOnSharpScreens();

private:
    // The files in it stand for the registry, which only Windows has.
    QTemporaryDir m_folder;
};

void TestFileType::registers() {
    const QSettings none(m_folder.filePath(text("none.ini")), QSettings::IniFormat);
    QSettings own(m_folder.filePath(text("new.ini")), QSettings::IniFormat);
    const auto program = text("/some folder/hobelcam.exe");
    QVERIFY(shell::registerFileType(own, none, program));
    const QString file = QDir::toNativeSeparators(program);
    QCOMPARE(value(own, ".hbl/."), text("HobelCAM.Project"));
    QVERIFY(own.contains(text(".hbl/OpenWithProgids/HobelCAM.Project")));
    QCOMPARE(value(own, "HobelCAM.Project/shell/open/command/."),
             text("\"") + file + text("\" \"%1\""));
    QCOMPARE(value(own, "HobelCAM.Project/DefaultIcon/."), text("\"") + file + text("\",-2"));

    QVERIFY(!shell::registerFileType(own, none, program));
}

void TestFileType::leavesTheChoiceOfAnother() {
    const auto program = text("/hobelcam.exe");
    const QSettings none(m_folder.filePath(text("none.ini")), QSettings::IniFormat);
    QSettings own(m_folder.filePath(text("other.ini")), QSettings::IniFormat);
    own.setValue(text(".hbl/."), text("Another.Program"));
    // Also at the second start, when there is something of ours.
    for (const bool isFirst : {true, false}) {
        QCOMPARE(shell::registerFileType(own, none, program), isFirst);
        QCOMPARE(value(own, ".hbl/."), text("Another.Program"));
        QVERIFY(own.contains(text(".hbl/OpenWithProgids/HobelCAM.Project")));
    }

    // One that the computer has for all users.
    QSettings all(m_folder.filePath(text("all.ini")), QSettings::IniFormat);
    all.setValue(text(".hbl/."), text("Another.Program"));
    QSettings mine(m_folder.filePath(text("mine.ini")), QSettings::IniFormat);
    for (const bool isFirst : {true, false}) {
        QCOMPARE(shell::registerFileType(mine, all, program), isFirst);
        QVERIFY(!mine.contains(text(".hbl/.")));
        QVERIFY(mine.contains(text(".hbl/OpenWithProgids/HobelCAM.Project")));
    }

    // What this user has chosen counts more than that.
    mine.setValue(text(".hbl/."), text("HobelCAM.Project"));
    QVERIFY(!shell::registerFileType(mine, all, program));
    QCOMPARE(value(mine, ".hbl/."), text("HobelCAM.Project"));

    // The other way round: HobelCAM has them for all users, this one has chosen another.
    all.setValue(text(".hbl/."), text("HobelCAM.Project"));
    mine.setValue(text(".hbl/."), text("Another.Program"));
    QVERIFY(!shell::registerFileType(mine, all, program));
    QCOMPARE(value(mine, ".hbl/."), text("Another.Program"));
}

void TestFileType::movesWithTheProgram() {
    const QSettings none(m_folder.filePath(text("none.ini")), QSettings::IniFormat);
    QSettings own(m_folder.filePath(text("moved.ini")), QSettings::IniFormat);
    QVERIFY(shell::registerFileType(own, none, text("/old/hobelcam.exe")));
    QVERIFY(shell::registerFileType(own, none, text("/new/hobelcam.exe")));
    QVERIFY(value(own, "HobelCAM.Project/shell/open/command/.").contains(text("new")));
    QVERIFY(value(own, "HobelCAM.Project/DefaultIcon/.").contains(text("new")));
}

void TestFileType::showsTheSmallDrawings_data() {
    QTest::addColumn<int>("size");
    for (const int size : {16, 24, 32, 48, 64, 128, 256, 512})
        QTest::addRow("%d", size) << size;
}

void TestFileType::showsTheSmallDrawings() {
    QFETCH(const int, size);
    const QIcon icon = shell::programIcon();
    QCOMPARE(icon.availableSizes().size(), 8);
    const QImage drawn(text(HOBEL_ICONS "/linux/hicolor/%1x%1/apps/hobelcam.png").arg(size));
    QCOMPARE(drawn.size(), QSize(size, size));
    const auto plain = [](const QImage& image) {
        return image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    };
    QCOMPARE(plain(icon.pixmap(QSize(size, size), 1.0).toImage()), plain(drawn));
}

// A screen at 200 % shows 16 px with 32 real ones: the drawing for 32, not that for 16 made larger.
void TestFileType::showsThemOnSharpScreens() {
    const QIcon icon = shell::programIcon();
    const auto plain = [](const QImage& image) {
        QImage flat = image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        flat.setDevicePixelRatio(1.0);
        return flat;
    };
    for (const int size : {16, 24, 32, 64}) {
        const QImage drawn(
            text(HOBEL_ICONS "/linux/hicolor/%1x%1/apps/hobelcam.png").arg(2 * size));
        const QImage shown = icon.pixmap(QSize(size, size), 2.0).toImage();
        QCOMPARE(shown.size(), QSize(2 * size, 2 * size));
        QCOMPARE(plain(shown), plain(drawn));
    }
}

HOBEL_WIDGET_TEST_MAIN(TestFileType)
#include "tst_file_type.moc"
