// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QString>

// What it takes for a file to survive a power cut.
namespace hobel::io {

// Waits until all of an open file is on the disk. False only if the disk reported an error.
// Some file systems cannot do it at all.
bool syncToDisk(int descriptor);

// Makes new names in the folder last too. Nothing can be done if it does not work: the files
// are there.
void syncFolder(const QString& folder);

} // namespace hobel::io
