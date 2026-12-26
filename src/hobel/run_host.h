// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "hobel/host.h"
#include "proto/host_finder.h"
#include "proto/project_path.h"

#include <QStringList>

namespace hobel::host {

// The path of a project as another process passed it on. To recover, the file need not be there.
doc::Result<proto::ProjectPath> pathOf(const QString& text, proto::Mode mode);

// `hobel host --path P --mode open|new|recover --starter T`, for HostFinder. `arguments` are
// those after `host`. Gives the exit code: 2 if another host has the project, 1 if it could
// not start, with the reason on the error output. Needs a QCoreApplication.
int runHost(const QStringList& arguments, const doc::Registry& commands, Loader load,
            const HostTimes& times = {});

} // namespace hobel::host
