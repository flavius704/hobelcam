// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"
#include "io/zip.h"

#include <QByteArray>
#include <QString>

#include <memory>
#include <optional>
#include <vector>

// From a project to the entries of its .hbl file, in the one spelling that
// docs/hbl-format.md defines.
namespace hobel::io {

// Of the program that writes. Neither may be empty.
struct WriterInfo {
    QString name = QStringLiteral("HobelCAM");
    QString version;
};

// Finds out whether a project can be saved, by the exact sizes of its entries. For use
// before every change: it remembers the sizes of what the project last checked consists
// of, and counts only what is new since then.
class HblSizes {
public:
    HblSizes();
    ~HblSizes();
    HblSizes(HblSizes&&) noexcept;
    HblSizes& operator=(HblSizes&&) noexcept;

    // Refused with limit, with unsafe_name for an extension whose name cannot be an entry, or
    // with invalid_project if the format cannot hold a value. A kept member over a limit is
    // invalid_project too: no file can have brought it, so the project was built wrong. The
    // project must have no problems(). Checking a change that is not made afterwards is
    // fine.
    std::optional<FileError> check(const doc::Project& project, const WriterInfo& writer);

    // Of the project last checked without an error, in the order of the archive.
    const std::vector<ZipSize>& entries() const;

private:
    struct State;
    std::unique_ptr<State> m_state;
};

struct HblEntries {
    std::optional<FileError> error;
    std::vector<ZipEntry> entries; // ready for writeZip with hblLimits(). Empty after an error
};

// Refused as HblSizes::check refuses, and with invalid_project also for problems(). A
// preview is a PNG image, or empty for none. It is left out if there is no room for it,
// since it must not stop anybody from saving.
HblEntries hblEntries(const doc::Project& project, const WriterInfo& writer,
                      const QByteArray& preview = {});
// The same, faster with the sizes that were kept for the checks.
HblEntries hblEntries(const doc::Project& project, const WriterInfo& writer,
                      const QByteArray& preview, HblSizes& sizes);

} // namespace hobel::io
