// SPDX-License-Identifier: EUPL-1.2
#include "shell/file_type.h"

#include <QCoreApplication>
#include <QDir>
#include <QSettings>

#ifdef Q_OS_WIN
#include <windows.h>

#include <shlobj.h>
#endif

namespace hobel::shell {

bool registerFileType(QSettings& classes, const QString& chosen, const QString& program) {
    const QString type = QStringLiteral("HobelCAM.Project");
    bool changed = false;
    // QSettings calls the unnamed value of a key ".".
    const auto set = [&](const QString& key, const QString& value) {
        if (classes.contains(key) && classes.value(key).toString() == value)
            return;
        classes.setValue(key, value);
        changed = true;
    };
    const QString file = QDir::toNativeSeparators(program);
    set(type + QStringLiteral("/."), QStringLiteral("HobelCAM project"));
    // The number of the icon in desktop/hobelcam.rc.
    set(type + QStringLiteral("/DefaultIcon/."), QStringLiteral("\"%1\",-2").arg(file));
    set(type + QStringLiteral("/shell/open/command/."),
        QStringLiteral("\"%1\" \"%2\"").arg(file, QStringLiteral("%1")));
    set(QStringLiteral(".hbl/OpenWithProgids/") + type, QString());
    if (chosen.isEmpty() || chosen == type)
        set(QStringLiteral(".hbl/."), type);
    return changed;
}

#ifdef Q_OS_WIN
void registerFileType() {
    // What applies to this user, from their own settings and those of the computer.
    const QString chosen =
        QSettings(QStringLiteral("HKEY_CLASSES_ROOT\\.hbl"), QSettings::NativeFormat)
            .value(QStringLiteral("."))
            .toString();
    QSettings classes(QStringLiteral("HKEY_CURRENT_USER\\Software\\Classes"),
                      QSettings::NativeFormat);
    if (!registerFileType(classes, chosen, QCoreApplication::applicationFilePath()))
        return;
    classes.sync();
    // Otherwise the Explorer goes on showing the old icons.
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}
#endif

} // namespace hobel::shell
