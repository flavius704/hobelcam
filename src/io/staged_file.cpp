// SPDX-License-Identifier: EUPL-1.2
#include "io/staged_file.h"

#include "io/disk.h"
#include "io/hbl_format.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

#include <algorithm>
#include <utility>

namespace hobel::io {
namespace {

constexpr auto kHash = QCryptographicHash::Sha256;
constexpr qint64 kBlock = qint64(4) << 20; // between two questions whether to go on

FileError writeFailed(const QString& why) {
    return {QStringLiteral("write_failed"),
            QStringLiteral("The file cannot be written: %1").arg(why),
            {}};
}

} // namespace

// Hashes what goes into the file, so that it need not be read again.
class StagedFile::Device final : public QIODevice {
public:
    explicit Device(const QString& destination) : file(destination) {}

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

StagedFile::StagedFile(QString destination)
    : m_destination(std::move(destination)), m_device(std::make_unique<Device>(m_destination)) {}

StagedFile::~StagedFile() = default;

std::optional<FileError> StagedFile::begin(const std::function<bool()>& isCancelled) {
    QSaveFile& file = m_device->file;
    if (!file.open(QIODevice::WriteOnly))
        return writeFailed(file.errorString());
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
    syncFolder(QFileInfo(m_destination).path());
    return std::nullopt;
}

} // namespace hobel::io
