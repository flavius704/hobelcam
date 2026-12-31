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

// A file as it was opened or last saved, with the project it holds. Saving takes the bytes
// of every entry that no edit touched from here, so that the spelling of another program,
// comments in the SVG and what it wrote about itself survive.
struct HblFile {
    doc::Project project;
    std::vector<ZipEntry> entries; // without those that opening had to repair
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

    // The file whose bytes the next saves can keep, or null. To be set again after a save.
    void setFile(std::shared_ptr<const HblFile> file);
    const std::shared_ptr<const HblFile>& file() const;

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
// since it must not stop anybody from saving, and if nothing changed since the file of
// `sizes`: then the result is that file.
HblEntries hblEntries(const doc::Project& project, const WriterInfo& writer,
                      const QByteArray& preview = {});
// The same, faster with the sizes that were kept for the checks.
HblEntries hblEntries(const doc::Project& project, const WriterInfo& writer,
                      const QByteArray& preview, HblSizes& sizes);

// The vectors.svg of a sheet by itself, for the clipboard. What it lacks there is added, so that
// it can be pasted anywhere:
//   h:layer                             on a layer, its entry in sheet.json
//   inkscape:groupmode, inkscape:label  there too, so that Inkscape shows the layer by its name
//   h:group="1"                         on a group, to know it again when another program put
//                                       groups of its own around it
//   h:check                             on what is live, whether another program changed it
// readSheetSvg() takes them off again. No .hbl file has them.
struct ClipSvg {
    std::optional<FileError> error;
    QByteArray bytes;
};
ClipSvg clipSvg(const doc::Sheet& sheet);

} // namespace hobel::io
