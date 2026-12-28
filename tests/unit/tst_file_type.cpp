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
    QSettings own(m_folder.filePath(text("new.ini")), QSettings::IniFormat);
    QVERIFY(shell::registerFileType(own, {}, text("/some folder/hobelcam.exe")));
    const QString file = QDir::toNativeSeparators(text("/some folder/hobelcam.exe"));
    QCOMPARE(value(own, ".hbl/."), text("HobelCAM.Project"));
    QVERIFY(own.contains(text(".hbl/OpenWithProgids/HobelCAM.Project")));
    QCOMPARE(value(own, "HobelCAM.Project/shell/open/command/."),
             text("\"") + file + text("\" \"%1\""));
    QCOMPARE(value(own, "HobelCAM.Project/DefaultIcon/."), text("\"") + file + text("\",-2"));

    const auto same = text("/some folder/hobelcam.exe");
    QVERIFY(!shell::registerFileType(own, text("HobelCAM.Project"), same));
}

void TestFileType::leavesTheChoiceOfAnother() {
    QSettings own(m_folder.filePath(text("other.ini")), QSettings::IniFormat);
    own.setValue(text(".hbl/."), text("Another.Program"));
    QVERIFY(shell::registerFileType(own, text("Another.Program"), text("/hobelcam.exe")));
    QCOMPARE(value(own, ".hbl/."), text("Another.Program"));
    QVERIFY(own.contains(text(".hbl/OpenWithProgids/HobelCAM.Project")));

    // One that the computer has for all users is not in the settings of this one.
    QSettings ofAll(m_folder.filePath(text("all.ini")), QSettings::IniFormat);
    QVERIFY(shell::registerFileType(ofAll, text("Another.Program"), text("/hobelcam.exe")));
    QVERIFY(!ofAll.contains(text(".hbl/.")));
}

void TestFileType::movesWithTheProgram() {
    QSettings own(m_folder.filePath(text("moved.ini")), QSettings::IniFormat);
    QVERIFY(shell::registerFileType(own, {}, text("/old/hobelcam.exe")));
    QVERIFY(shell::registerFileType(own, text("HobelCAM.Project"), text("/new/hobelcam.exe")));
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
