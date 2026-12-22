// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QString>

#include <functional>
#include <optional>
#include <vector>

class QIODevice;

// The container of .hbl files, as docs/hbl-format.md defines it: a classic ZIP archive on
// one disk. What the entries mean is not known here.
namespace hobel::io {

struct FileError {
    // Stable, like the codes of commands: not_zip, damaged, unsupported, unsafe_name,
    // limit or write_failed. For JSON and XML: invalid_json, invalid_xml or limit. For a
    // project that cannot be written: invalid_project, unsafe_name or limit. For one that
    // cannot be read also not_hbl, newer_version, and unsupported for SVG outside the format.
    QString code;
    QString message;
    QString entry; // the archive entry at fault, or empty
    // For "limit".
    std::optional<qint64> measured = std::nullopt;
    std::optional<qint64> allowed = std::nullopt;
    std::optional<qint64> offset = std::nullopt; // of the byte at fault in the entry
    QString object = {}; // id of the sheet, layer or object at fault, or empty
    friend bool operator==(const FileError&, const FileError&) = default;
};

struct ZipEntry {
    QString name;
    QByteArray bytes; // unpacked
    friend bool operator==(const ZipEntry&, const ZipEntry&) = default;
};

// The limits of the .hbl format, all in bytes but `entries`.
struct ZipLimits {
    qint64 archive = qint64(512) << 20;
    qint64 entries = 4096; // directory entries included
    qint64 entry = qint64(128) << 20;
    qint64 total = qint64(512) << 20; // of all entries, unpacked
    // A smaller limit for certain entries, by name.
    std::function<std::optional<qint64>(const QString& name)> forEntry = {};
};

struct Unzipped {
    std::optional<FileError> error;
    std::vector<ZipEntry> entries; // in directory order. Empty after an error
};

// Checks every size the archive declares before it unpacks anything, and unpacks no
// further than declared.
Unzipped readZip(QByteArrayView archive, const ZipLimits& limits = {});

// An entry that is not there yet, or need not be looked at.
struct ZipSize {
    QString name;
    qint64 size = 0; // unpacked
};
// What writeZip would refuse about entries of these names and sizes.
std::optional<FileError> checkZip(const std::vector<ZipSize>& entries,
                                  const ZipLimits& limits = {});

// Writes entries in the order given, stored. Nothing is written if they break a rule or a
// limit. After write_failed the device holds part of an archive. No error does not mean that
// the bytes are on the disk: a QFile may keep them, so the caller must check its flush() or
// commit().
std::optional<FileError> writeZip(QIODevice& device, const std::vector<ZipEntry>& entries,
                                  const ZipLimits& limits = {});

// The exact size of what writeZip writes: kZipFixedSize, and zipEntrySize for each entry.
inline constexpr qint64 kZipFixedSize = 22;
constexpr qint64 zipEntrySize(qint64 nameBytes, qint64 size) {
    return 30 + 46 + 2 * nameBytes + size;
}

} // namespace hobel::io
