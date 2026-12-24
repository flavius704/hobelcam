// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/command.h"
#include "doc/session.h"

#include <QByteArray>

#include <optional>

// Documents and changes to them as bytes, for the recovery journal. Every number comes back
// exactly as it was, and it is far quicker than the .hbl format. Only the version that wrote
// them can read them, so they are for nothing that is meant to last.
namespace hobel::io {

QByteArray projectBytes(const doc::Project& project);
// Nothing if the bytes are not a project. That it is a sound one, doc::problems() tells.
std::optional<doc::Project> projectFrom(QByteArrayView bytes);

QByteArray commitBytes(const doc::Commit& commit);
std::optional<doc::Commit> commitFrom(QByteArrayView bytes);

} // namespace hobel::io
