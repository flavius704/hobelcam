// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QByteArray>
#include <QFile>
#include <QProcess>
#include <QString>
#include <QtSystemDetection>

#ifdef Q_OS_LINUX
#include <cstddef>
#include <sys/xattr.h>
#include <unistd.h>

// Programs in a sandbox that knows no user but this one. There the system refuses an access list
// with anybody else on it, so a save loses the list.
namespace hobel::test {

// A script in the folder that starts `program` like that. Empty if this system does not allow it.
inline QString sandboxed(const QString& program, const QString& folder) {
    const QStringList alone{QStringLiteral("--user"), QStringLiteral("--map-current-user")};
    if (QProcess::execute(QStringLiteral("unshare"), alone + QStringList{QStringLiteral("true")}))
        return {};
    QFile script(folder + QStringLiteral("/sandboxed"));
    if (!script.open(QIODevice::WriteOnly))
        return {};
    script.write("#!/bin/sh\nexec unshare " + alone.join(u' ').toUtf8() + " \"" +
                 QFile::encodeName(program) + "\" \"$@\"\n");
    script.close();
    return script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner)
               ? script.fileName()
               : QString();
}

// Lets one more user write into the file (see acl(5)). False if the disk has no access lists.
inline bool letStrangerWrite(const QString& file) {
    QByteArray list("\2\0\0\0", 4);
    const auto add = [&](int whom, int may, quint32 which = 0xffffffff) {
        list.append(char(whom)).append('\0').append(char(may)).append('\0');
        for (int i = 0; i < 4; ++i)
            list.append(char((which >> (8 * i)) & 0xffU));
    };
    add(1, 6); // the owner
    add(2, 6, ::geteuid() + 1);
    add(4, 0);  // the group
    add(16, 6); // the most for these two
    add(32, 0); // everybody
    return ::setxattr(QFile::encodeName(file).constData(), "system.posix_acl_access",
                      list.constData(), std::size_t(list.size()), 0) == 0;
}

} // namespace hobel::test
#endif
