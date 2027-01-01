// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"
#include "io/hbl_write.h"
#include "io/zip.h"

#include <QByteArray>
#include <QSet>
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

// What clipSvg() wrote, read as strictly as a sheet of a file.
struct SheetSvg {
    std::optional<FileError> error; // with the codes of HblRead
    doc::Sheet sheet;               // with the size and the layers that the SVG names
    std::vector<HblNote> notes;
    // Of live objects, by their h:check. One without it is in neither.
    QSet<doc::Id> unchanged;
    QSet<doc::Id> changed;
};
SheetSvg readSheetSvg(QByteArrayView text);

// One path of such SVG by itself, by its attributes.
struct PathAttributes {
    QByteArray d;
    std::optional<QByteArray> bulges;
    std::optional<QByteArray> kind;
    std::optional<QByteArray> params;
    std::optional<QByteArray> check;
};
struct PathRead {
    std::optional<FileError> error;
    doc::Path path;
    std::optional<bool> isUnchanged; // by the check, if it has one
    bool repairedArcs = false;       // as the note repaired_arcs
};
PathRead readPath(const PathAttributes& attributes);

// The attribute h:layer: a layer without objects. Nothing if it is damaged.
std::optional<doc::Layer> readLayerEntry(const QByteArray& text);

} // namespace hobel::io
