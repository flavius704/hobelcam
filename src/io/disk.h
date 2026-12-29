// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QString>

#include <optional>

// What it takes for a file to survive a power cut, and to have a long name.
namespace hobel::io {

// Waits until all of an open file is on the disk. False only if the disk reported an error.
// Some file systems cannot do it at all.
bool syncToDisk(int descriptor);

// Makes new names in the folder last too. Nothing can be done if it does not work: the files
// are there.
void syncFolder(const QString& folder);

// How long the name of a file in the folder can be, measured as nameLength() does. 255 if the
// system does not say. Encrypted folders take less.
qsizetype longestName(const QString& folder);
qsizetype nameLength(const QString& name);

// Puts `from` into the place of `to`, whatever is there, also if the paths are long. Says why it
// did not work, and then nothing has changed.
//
// Windows refuses this, and to delete a file, while another program has one of them open, if only
// to read it. Scanners for viruses and the like do so for a moment. Both are therefore tried again
// for up to two seconds there.
std::optional<QString> replaceFile(const QString& from, const QString& to);
// As replaceFile(), but false if there is a file named `to` already, or if it did not work.
bool moveToFreeName(const QString& from, const QString& to);
// False if it is still there.
bool removeFile(const QString& path);

} // namespace hobel::io
