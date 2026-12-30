// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "io/zip.h"

#include <QByteArray>
#include <QString>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

// Replacing a file so that at every moment either the old one or the whole new one is there,
// also if the power fails (docs/hbl-format.md, "Compatibility, preservation and saving").
namespace hobel::io {

// SHA-256, by which a file is recognized as the one last opened or saved.
QByteArray contentHash(QByteArrayView bytes);
// Nothing if it is not a file or cannot be read.
std::optional<QByteArray> fileHash(const QString& path);

// A new file beside the one it is meant for, gone again unless replace() has worked.
class StagedFile {
public:
    explicit StagedFile(const QString& destination);
    ~StagedFile();
    StagedFile(const StagedFile&) = delete;
    StagedFile& operator=(const StagedFile&) = delete;

    // To be called once. Afterwards all is on the disk, and hash() is that of the file.
    // Refused as writeZip() refuses, and with write_failed also if `isCancelled`, which is
    // asked now and then.
    std::optional<FileError> write(const std::vector<ZipEntry>& entries,
                                   const std::function<bool()>& isCancelled);
    // The same for a file that is not a ZIP. One of the two is called.
    std::optional<FileError> writeBytes(QByteArrayView bytes,
                                        const std::function<bool()>& isCancelled);
    const QByteArray& hash() const { return m_hash; }
    // Whether everybody may do the same with it as with the old file. See takeRights().
    bool areRightsKept() const { return m_areRightsKept; }

    // Puts it into the place of the destination, whatever is there. If it is refused with
    // write_failed, that is still as it was. On Windows it waits a while if another program has a
    // file open, which may be changing it: before each further attempt mayStill() is asked, and
    // false ends it.
    std::optional<FileError> replace(const std::function<bool()>& mayStill = {});

private:
    class Device;
    std::optional<FileError> begin(const std::function<bool()>& isCancelled);
    std::optional<FileError> finish();
    std::unique_ptr<Device> m_device;
    QByteArray m_hash;
    bool m_areRightsKept = true;
};

} // namespace hobel::io
