// SPDX-License-Identifier: EUPL-1.2
#include "shell/file_inbox.h"
#include "shell/file_type.h"
#include "shell/main_window.h"
#include "shell/program_icon.h"
#include "text/outline.h"

#include <QApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QGuiApplication>
#include <QMessageBox>
#include <QThread>

#include <array>
#include <chrono>
#include <string>

#if defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)
#define HOBEL_THEMES_SHAPE

namespace {

// QApplication loads the theme of the desktop, and that of GTK uses the library that chooses the
// letters before we could make it forget the language. So a program without a theme comes first,
// only for that.
void forgetLanguageFirst() {
    const char* const theme = "QT_QPA_PLATFORMTHEME";
    const bool isSet = qEnvironmentVariableIsSet(theme);
    const QByteArray before = qgetenv(theme);
    qunsetenv(theme);
    {
        std::string name = "hobelcam";
        std::string option = "-platform";
        std::string platform = "offscreen";
        std::array<char*, 4> arguments{name.data(), option.data(), platform.data(), nullptr};
        int count = 3;
        const QGuiApplication first(count, arguments.data());
        hobel::text::forgetLanguage();
    }
    if (isSet)
        qputenv(theme, before);
}

} // namespace
#endif

// `hobelcam [FILE...]`
int main(int argc, char** argv) {
#ifdef HOBEL_THEMES_SHAPE
    forgetLanguageFirst();
#endif
    QApplication app(argc, argv);
#ifndef HOBEL_THEMES_SHAPE
    hobel::text::forgetLanguage();
#endif
    QApplication::setApplicationName(QStringLiteral("HobelCAM"));
    QApplication::setOrganizationName(QStringLiteral("HobelCAM"));
    QApplication::setApplicationVersion(QStringLiteral(HOBEL_VERSION));

    // Under Wayland the desktop takes name and icon from the .desktop file of this name.
    QApplication::setDesktopFileName(QStringLiteral("hobelcam"));
#ifndef Q_OS_MACOS // It would replace the one of the bundle in the Dock.
    QApplication::setWindowIcon(hobel::shell::programIcon());
#endif

    const auto registry = hobel::proto::Registry::open();
    if (!registry) {
        QMessageBox::critical(nullptr, QStringLiteral("HobelCAM"), registry.error().message);
        return 1;
    }
    // The folder they are named from can be another one for the window that opens them.
    QStringList files = QApplication::arguments().mid(1);
    for (QString& file : files)
        file = QDir::current().absoluteFilePath(file);
    using namespace std::chrono_literals;
    hobel::shell::FileInbox inbox(registry.value());
    // The window that is there can still be starting, or just going.
    for (const QDeadlineTimer until(5s); !inbox.take() && !files.isEmpty();) {
        if (hobel::shell::FileInbox::pass(registry.value(), files, 5s))
            return 0;
        if (until.hasExpired())
            break;
        QThread::msleep(20);
    }
#ifdef Q_OS_WIN
    const QString name = QStringLiteral("hobel.exe");
#else
    const QString name = QStringLiteral("hobel");
#endif
    hobel::shell::MainWindow window(
        {registry.value(), QDir(QApplication::applicationDirPath()).filePath(name), {}});
    window.show();
#ifdef Q_OS_WIN
    // Not for a test, which draws into memory.
    if (QGuiApplication::platformName() == u"windows")
        hobel::shell::registerFileType();
#endif
    QObject::connect(&inbox, &hobel::shell::FileInbox::arrived, &window,
                     &hobel::shell::MainWindow::openPassed);
    QObject::connect(&app, &QGuiApplication::lastWindowClosed, &inbox,
                     &hobel::shell::FileInbox::stop);
    for (const QString& file : std::as_const(files))
        window.openProject(file);
    window.offerUnsaved();
    return QApplication::exec();
}
