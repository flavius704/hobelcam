// SPDX-License-Identifier: EUPL-1.2
#include "io/staged_file.h"

#include "io/disk.h"
#include "io/hbl_format.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QUuid>

#include <algorithm>
#include <filesystem>
#include <system_error>

namespace hobel::io {
namespace {

constexpr auto kHash = QCryptographicHash::Sha256;
constexpr qint64 kBlock = qint64(4) << 20; // between two questions whether to go on

FileError writeFailed(const QString& why) {
    return {QStringLiteral("write_failed"),
            QStringLiteral("The file cannot be written: %1").arg(why),
            {}};
}

// Where a link leads, as only that is replaced.
QString behindLinks(const QString& path) {
    const QFileInfo info(path);
    if (!info.isSymLink())
        return path;
    const QString end = info.canonicalFilePath();
    return end.isEmpty() ? info.symLinkTarget() : end;
}

// QSaveFile adds seven bytes to the name while it writes, and most disks take no more than 255.
QString besideLongName(const QString& path) {
    constexpr qsizetype kMost = 255 - 7;
    const QFileInfo info(path);
    if (QFile::encodeName(info.fileName()).size() <= kMost)
        return {};
    return info.path() + QStringLiteral("/.hobelcam-") + QUuid::createUuid().toString(QUuid::Id128);
}

} // namespace

// Hashes what goes into the file, so that it need not be read again.
class StagedFile::Device final : public QIODevice {
public:
    explicit Device(const QString& path)
        : destination(behindLinks(path)), shortName(besideLongName(destination)),
          file(shortName.isEmpty() ? destination : shortName) {}

    const QString destination;
    const QString shortName; // which it has until the end. Empty if there is no need.
    QSaveFile file;
    QCryptographicHash sum{kHash};
    std::function<bool()> isCancelled;

    bool isSequential() const override { return true; }

protected:
    qint64 readData(char*, qint64) override { return -1; }
    qint64 writeData(const char* data, qint64 size) override {
        if (isCancelled && isCancelled()) {
            setErrorString(QStringLiteral("cancelled"));
            return -1;
        }
        const qint64 done = file.write(data, std::min(size, kBlock));
        if (done < 0)
            setErrorString(file.errorString());
        else
            sum.addData(QByteArrayView(data, done));
        return done;
    }
};

QByteArray contentHash(QByteArrayView bytes) {
    return QCryptographicHash::hash(bytes, kHash);
}

std::optional<QByteArray> fileHash(const QString& path) {
    // Opening a pipe waits until somebody writes into it.
    if (!QFileInfo(path).isFile())
        return std::nullopt;
    QFile file(path);
    QCryptographicHash sum(kHash);
    if (!file.open(QIODevice::ReadOnly) || !sum.addData(&file) ||
        file.error() != QFileDevice::NoError)
        return std::nullopt;
    return sum.result();
}

StagedFile::StagedFile(const QString& destination)
    : m_device(std::make_unique<Device>(destination)) {}

StagedFile::~StagedFile() = default;

std::optional<FileError> StagedFile::begin(const std::function<bool()>& isCancelled) {
    QSaveFile& file = m_device->file;
    const QFileInfo old(m_device->destination);
    const bool isShort = !m_device->shortName.isEmpty();
    // QSaveFile sees to both itself if it knows the old file.
    if (isShort && old.exists() && !old.isWritable())
        return writeFailed(QStringLiteral("it is write-protected."));
    if (!file.open(QIODevice::WriteOnly))
        return writeFailed(file.errorString());
    if (isShort && old.exists())
        file.setPermissions(old.permissions());
    m_device->isCancelled = isCancelled;
    m_device->open(QIODevice::WriteOnly | QIODevice::Unbuffered);
    return std::nullopt;
}

std::optional<FileError> StagedFile::write(const std::vector<ZipEntry>& entries,
                                           const std::function<bool()>& isCancelled) {
    if (auto error = begin(isCancelled))
        return error;
    if (auto error = writeZip(*m_device, entries, hblLimits()))
        return error;
    return finish();
}

std::optional<FileError> StagedFile::writeBytes(QByteArrayView bytes,
                                                const std::function<bool()>& isCancelled) {
    if (auto error = begin(isCancelled))
        return error;
    while (!bytes.isEmpty()) {
        const qint64 done = m_device->write(bytes.data(), bytes.size());
        if (done <= 0)
            return writeFailed(m_device->errorString());
        bytes = bytes.sliced(done);
    }
    return finish();
}

std::optional<FileError> StagedFile::finish() {
    QSaveFile& file = m_device->file;
    // Here and not only in commit(), so that nothing slow lies between the last look at the old
    // file and its replacement.
    if (!file.flush())
        return writeFailed(file.errorString());
    if (!syncToDisk(file.handle()))
        return writeFailed(QStringLiteral("the disk reported an error."));
    m_hash = m_device->sum.result();
    return std::nullopt;
}

std::optional<FileError> StagedFile::replace() {
    if (!m_device->file.commit())
        return writeFailed(m_device->file.errorString());
    if (const QString& from = m_device->shortName; !from.isEmpty()) {
        std::error_code failed;
        std::filesystem::rename(QFileInfo(from).filesystemFilePath(),
                                QFileInfo(m_device->destination).filesystemFilePath(), failed);
        if (failed) {
            QFile::remove(from);
            return writeFailed(QString::fromLocal8Bit(failed.message()));
        }
    }
    syncFolder(QFileInfo(m_device->destination).path());
    return std::nullopt;
}

} // namespace hobel::io
