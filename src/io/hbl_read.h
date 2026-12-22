// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"
#include "io/hbl_write.h"
#include "io/zip.h"

#include <QByteArray>
#include <QString>

#include <memory>
#include <optional>
#include <vector>

// From the entries of an .hbl file to a project, as docs/hbl-format.md defines it.
namespace hobel::io {

// Something the person who opens a file should know, reported once for each entry.
struct HblNote {
    // Stable:
    //   repaired_arcs    the bulges of these objects were missing or wrong, so their arcs come
    //                    from the radii
    //   repaired_page    size, colours, visibility or layer order of vectors.svg were not those
    //                    of the JSON entries, which count
    //   unknown_kind     a newer version made these objects or gave them parameters, which
    //                    therefore cannot be edited here
    //   comments         XML comments, which an edit of the sheet loses
    //   invalid_preview  not a PNG image of an allowed size
    QString code;
    QString message;
    QString entry;
    std::vector<doc::Id> objects;
    // The project is no longer exactly what the file holds. The next save writes it as it is.
    bool repair = false;
    friend bool operator==(const HblNote&, const HblNote&) = default;
};

// What can be said about a file of a newer major version.
struct HblNewer {
    qint64 major = 0;
    QString writer; // both may be empty
    QString version;
    QByteArray preview; // a valid one, or empty
};

struct HblRead {
    // Codes: not_hbl, newer_version, invalid_project, invalid_json, invalid_xml, limit, and
    // unsupported for SVG outside of the format, which only an import could read. Nothing
    // else is set then, but `newer` for newer_version.
    std::optional<FileError> error;
    std::optional<HblNewer> newer;

    doc::Project project;
    std::vector<HblNote> notes;
    QByteArray preview; // a valid one, or empty

    // Ready for checking edits and for saving. They have the bytes of the entries.
    HblSizes sizes;
    // Why the project could not be saved even without an edit, so it is only for reading.
    std::optional<FileError> readOnly;
};

// The entries are those that readZip() gave with hblLimits().
HblRead readHbl(std::vector<ZipEntry> entries, const WriterInfo& writer);

} // namespace hobel::io
