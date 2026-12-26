// SPDX-License-Identifier: EUPL-1.2
#include "shell/main_window.h"

#include <QApplication>
#include <QDir>
#include <QMessageBox>

// `hobelcam [FILE...]`
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("HobelCAM"));
    QApplication::setOrganizationName(QStringLiteral("HobelCAM"));
    QApplication::setApplicationVersion(QStringLiteral(HOBEL_VERSION));

    const auto registry = hobel::proto::Registry::open();
    if (!registry) {
        QMessageBox::critical(nullptr, QStringLiteral("HobelCAM"), registry.error().message);
        return 1;
    }
#ifdef Q_OS_WIN
    const QString name = QStringLiteral("hobel.exe");
#else
    const QString name = QStringLiteral("hobel");
#endif
    hobel::shell::MainWindow window(
        {registry.value(), QDir(QApplication::applicationDirPath()).filePath(name), {}});
    window.show();
    const QStringList files = QApplication::arguments().mid(1);
    for (const QString& file : files)
        window.openProject(file);
    window.offerUnsaved();
    return QApplication::exec();
}
