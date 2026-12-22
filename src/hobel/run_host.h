// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "hobel/host.h"

#include <QStringList>

namespace hobel::host {

// `hobel host --path P --mode open|new|recover --starter T`, for HostFinder. `arguments` are
// those after `host`. Gives the exit code: 2 if another host has the project, 1 if it could
// not start, with the reason on the error output. Needs a QCoreApplication.
int runHost(const QStringList& arguments, const doc::Registry& commands, Loader load,
            const HostTimes& times = {});

} // namespace hobel::host
