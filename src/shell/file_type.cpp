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

bool registerFileType(QSettings& own, const QSettings& ofAll, const QString& program) {
    const QString extension = QStringLiteral(".hbl/.");
    // Each by itself. HKEY_CLASSES_ROOT shows both as one, but which of them wins there if this
    // user has the key without a value is not said clearly, and Wine shows only one.
    QString chosen = own.value(extension).toString();
    if (chosen.isEmpty())
        chosen = ofAll.value(extension).toString();
    const QString type = QStringLiteral("HobelCAM.Project");
    bool changed = false;
    // QSettings calls the unnamed value of a key ".".
    const auto set = [&](const QString& key, const QString& value) {
        if (own.contains(key) && own.value(key).toString() == value)
            return;
        own.setValue(key, value);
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
        set(extension, type);
    return changed;
}

#ifdef Q_OS_WIN
void registerFileType() {
    QSettings own(QStringLiteral("HKEY_CURRENT_USER\\Software\\Classes"), QSettings::NativeFormat);
    const QSettings ofAll(QStringLiteral("HKEY_LOCAL_MACHINE\\Software\\Classes"),
                          QSettings::NativeFormat);
    if (!registerFileType(own, ofAll, QCoreApplication::applicationFilePath()))
        return;
    own.sync();
    // Otherwise the Explorer goes on showing the old icons.
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}
#endif

} // namespace hobel::shell
