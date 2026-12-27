// SPDX-License-Identifier: EUPL-1.2
#include "shell/file_inbox.h"
#include "shell/main_window.h"
#include "text/outline.h"

#include <QApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QMessageBox>
#include <QThread>

#include <chrono>

// `hobelcam [FILE...]`
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    hobel::text::forgetLanguage();
    QApplication::setApplicationName(QStringLiteral("HobelCAM"));
    QApplication::setOrganizationName(QStringLiteral("HobelCAM"));
    QApplication::setApplicationVersion(QStringLiteral(HOBEL_VERSION));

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
    QObject::connect(&inbox, &hobel::shell::FileInbox::arrived, &window,
                     &hobel::shell::MainWindow::openPassed);
    QObject::connect(&app, &QGuiApplication::lastWindowClosed, &inbox,
                     &hobel::shell::FileInbox::stop);
    for (const QString& file : std::as_const(files))
        window.openProject(file);
    window.offerUnsaved();
    return QApplication::exec();
}
