// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QString>

class QSettings;

namespace hobel::shell {

// Writes into own, HKEY_CURRENT_USER\Software\Classes of the Windows registry, that program opens
// .hbl files and has their icon. ofAll is the same for all users, in HKEY_LOCAL_MACHINE, and is
// only read. If .hbl files belong to another program in either, HobelCAM is only added to those
// offered under "Open with". Returns whether anything was different before.
bool registerFileType(QSettings& own, const QSettings& ofAll, const QString& program);

#ifdef Q_OS_WIN
// The same for this user and the program that is running. Done at every start, because the folder
// of the program can be moved, and there is no installer that would know.
void registerFileType();
#endif

} // namespace hobel::shell
