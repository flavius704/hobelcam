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
    QString path; // as passed to a host
    bool isUntitled = false;
    QDateTime changed; // the last time
    // Never NothingUnsaved. The others are named too: recovering tells what is wrong.
    Journal::Glance::State state = Journal::Glance::State::Unsaved;
};

// The one that was changed last comes first. Without those that a host has open, those whose
// folder is not there at the moment, and those that do not say whose they are.
std::vector<UnsavedProject> unsavedProjects(const JournalFolder& folder,
                                            const proto::Registry& registry);

// `hobel unsaved [--json]`, also for the window. `words` are those after `unsaved`.
cli::Answer listUnsaved(const QStringList& words);

} // namespace hobel::host
