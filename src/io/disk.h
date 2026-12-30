// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QString>

#include <functional>
#include <optional>

class QFileDevice;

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

// Windows does not replace, move or delete a file while another program has it open, if only to
// read it. Scanners for viruses and the like do so for a moment. The next three therefore try again
// there for a while. That program may also be writing something new into it.

// Puts `from` into the place of `to`, whatever is there, also if the paths are long. Says why it
// did not work, and then nothing has changed. Before it tries again it asks whether it still may.
std::optional<QString> replaceFile(const QString& from, const QString& to,
                                   const std::function<bool()>& mayStill = {});
// As replaceFile(), but false if there is a file named `to` already, or if it did not work.
bool moveToFreeName(const QString& from, const QString& to);
// False if it is still there. Waits less, as what is left behind does no harm.
bool removeFile(const QString& path);
// The same for a file that this program has made. It may have taken rights that forbid deleting it,
// and gives them up for that.
bool removeOwnFile(const QString& path);

// Gives the open and still empty file `to` the rights that `from` has of its own: on Windows those
// that do not come from the folder, elsewhere the permissions with the group and on Linux the
// access list. Otherwise others could read what a person has closed to them. Does its best, as a
// folder on the network may let nobody change them, but never gives the group more for that. False
// if somebody may do something else with the new file now. Who owns it does not count.
bool takeRights(const QString& from, QFileDevice& to);

} // namespace hobel::io
