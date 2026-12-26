// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "hobel/command_line.h"
#include "hobel/journal.h"
#include "proto/registry.h"

#include <QDateTime>
#include <QString>

#include <vector>

// The projects whose last changes only the recovery journals have, because the computer or a
// part of the program stopped. The window offers them when it starts.
namespace hobel::host {

struct UnsavedProject {
    enum class State {
        Unsaved,
        Damaged, // recovering puts it aside and tells what is wrong
        // These cannot be recovered as it is now.
        OtherVersion, // of the program has written it
        NoFolder,     // for the project's file, as if its disk is not in
        OtherFile,    // or something else is where the project's file was, such as a link
        Unreadable    // it does not say whose it is
    };
    QString path; // as passed to a host. Empty if it is not known
    bool isUntitled = false;
    QDateTime changed; // the last time
    State state = State::Unsaved;
    QString record; // the journal's file
};

// The one that was changed last comes first. Without those that a host has open.
std::vector<UnsavedProject> unsavedProjects(const JournalFolder& folder,
                                            const proto::Registry& registry);

// `hobel unsaved [--json]`, also for the window. `words` are those after `unsaved`.
cli::Answer listUnsaved(const QStringList& words);

} // namespace hobel::host
