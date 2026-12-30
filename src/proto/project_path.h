// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/result.h"

#include <QString>

#include <optional>

// The one path under which all processes know a project (docs/protocol.md, "Finding a host").
namespace hobel::proto {

class ProjectPath {
public:
    enum class For { Existing, New };

    // Links and other spellings of the same file give the same path. Refused with `not_found`,
    // `already_exists` (for New), `not_a_file`, `several_names` or `invalid_path`.
    static doc::Result<ProjectPath> of(const QString& path, For use);
    // A project that has no file yet.
    static ProjectPath untitled();
    // Reads what untitled() made, passed on by another process. Nothing for anything else.
    static std::optional<ProjectPath> readUntitled(const QString& text);

    // Under which the window that takes files from later starts of the program is found. It is no
    // project, and no project can have it.
    static ProjectPath ofTheWindow();

    // What processes compare, and what the protocol calls P. Where the disk ignores case it
    // is folded, so it may be spelled differently from file().
    const QString& shared() const { return m_shared; }
    // To open, write and show, as spelled on the disk. Empty if untitled.
    const QString& file() const { return m_file; }
    bool isUntitled() const { return m_file.isEmpty(); }
    // Passed to a host, which finds the same shared() from it.
    const QString& toPass() const { return isUntitled() ? m_shared : m_file; }
    // The name of its files in the registry, without the ending.
    QString key() const;

    friend bool operator==(const ProjectPath& a, const ProjectPath& b) {
        return a.m_shared == b.m_shared;
    }

private:
    ProjectPath(QString shared, QString file)
        : m_shared(std::move(shared)), m_file(std::move(file)) {}

    QString m_shared;
    QString m_file;
};

// 32 hex digits from the random numbers of the system, for instances and starters.
QString randomId();
bool isRandomId(QStringView text);

// Where a path leads after all links, and on Windows after junctions too, which Qt does not follow.
// Empty if nothing is there, nothing at all if the name of that place cannot be told.
std::optional<QString> withoutLinks(const QString& path);
struct Place {
    QString path;
    // Windows does not say it for every kind of disk, nor for certain for folders on a server.
    // Then junctions may still be in the path.
    bool isCertain = true;
};
std::optional<Place> placeBehind(const QString& path);

} // namespace hobel::proto
