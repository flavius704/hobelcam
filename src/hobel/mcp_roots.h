// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/command.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>

// The directories that an agent may use.
namespace hobel::mcp {

class Roots {
public:
    // Refused if there is none, or one of them is not a directory.
    static doc::Result<Roots> of(const QStringList& folders);

    // With links followed.
    const QStringList& folders() const { return m_folders; }

    // The path to use instead of the given one: absolute, with links followed, so that what was
    // looked at here is what is opened. A relative one starts at the first directory. The file
    // need not exist. Refused with outside_roots or invalid_path.
    doc::Result<QString> inside(const QString& path) const;

    // The arguments with inside() applied to every file, those in the steps of a batch included.
    // Leaves all of a wrong type for Registry::check().
    doc::Result<QJsonObject> inside(const doc::Registry& commands, const doc::Command& command,
                                    QJsonObject args) const;

private:
    explicit Roots(QStringList folders) : m_folders(std::move(folders)) {}

    QStringList m_folders;
};

} // namespace hobel::mcp
