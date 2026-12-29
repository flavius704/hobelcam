// SPDX-License-Identifier: EUPL-1.2
#include "io/staged_file.h"

#include "doc/system_path.h"
#include "io/disk.h"
#include "io/hbl_format.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QUuid>

#include <algorithm>

namespace hobel::io {
namespace {

constexpr auto kHash = QCryptographicHash::Sha256;
constexpr qint64 kBlock = qint64(4) << 20; // between two questions whether to go on

FileError writeFailed(const QString& why) {
    return {QStringLiteral("write_failed"),
            QStringLiteral("The file cannot be written: %1").arg(why),
            {}};
}

// Where a link leads, as only that is replaced. Empty if the name of that place cannot be told.
QString behindLink(const QString& path) {
    const QFileInfo info(path);
    if (!info.isSymLink())
        return path;
    const QString end = doc::behindLinks(path).value_or(QString());
    if (!end.isEmpty() || info.exists())
        return end;
#ifndef Q_OS_WIN
    std::error_code failed;
    if (!doc::isText(std::filesystem::read_symlink(doc::systemPath(path), failed).c_str()))
        return {};
#endif
    return info.symLinkTarget();
}

constexpr qsizetype kHalfOfShortName = 16; // digits

// How the names begin that a file with this long name has until the end.
QString shortNamesOf(const QString& fileName) {
    const QByteArray hash = contentHash(fileName.toUtf8()).toHex();
    return QStringLiteral(".hobelcam-") + QString::fromLatin1(hash.first(kHalfOfShortName));
}

// QSaveFile adds seven characters to the name while it writes. It also gives up, and deletes what
// was written, when the file cannot be replaced at once, and on Windows it often can a moment
// later.
QString besideLongName(const QString& path) {
    const QFileInfo info(path);
#ifndef Q_OS_WIN
    constexpr qsizetype kAdded = 7;
    if (nameLength(info.fileName()) <= longestName(info.path()) - kAdded)
        return {};
#endif
    return info.path() + u'/' + shortNamesOf(info.fileName()) +
           QUuid::createUuid().toString(QUuid::Id128).first(kHalfOfShortName);
}

// Short names last for a moment, so one that is there comes from a program that ended in it. Should
// another program be saving the same file just then, it is refused and says so.
void removeLeftOver(const QString& path) {
    const QFileInfo info(path);
    QDir folder = info.dir();
    const QString names =
        shortNamesOf(info.fileName()) + QStringLiteral("[0-9a-f]").repeated(kHalfOfShortName);
    for (const QString& name : folder.entryList({names}, QDir::Files | QDir::Hidden))
        folder.remove(name);
}

} // namespace

// Hashes what goes into the file, so that it need not be read again.
class StagedFile::Device final : public QIODevice {
public:
    explicit Device(const QString& path)
        : destination(behindLink(path)), shortName(besideLongName(destination)), whole(destination),
          beside(shortName), file(shortName.isEmpty() ? static_cast<QFileDevice&>(whole) : beside) {
    }
    ~Device() override { giveUp(); }
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;

    // Into the place of the destination.
    std::optional<QString> replace() {
        if (shortName.isEmpty())
            return whole.commit() ? std::nullopt : std::optional(whole.errorString());
        beside.close();
        if (beside.error() != QFileDevice::NoError)
            return beside.errorString();
        auto why = replaceFile(shortName, destination);
        isBeside = why.has_value();
        return why;
    }
    void giveUp() {
        if (!isBeside)
            return;
        beside.close();
        isBeside = !removeFile(shortName);
    }

    const QString destination;
    const QString shortName; // which it has until the end. Empty if there is no need.
    QSaveFile whole;         // used without a short name, and this one with it
    QFile beside;
    QFileDevice& file;
    bool isBeside = false; // written, and not yet in its place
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
    QFileDevice& file = m_device->file;
    if (m_device->destination.isEmpty())
        return writeFailed(
            QStringLiteral("the link leads to a file or folder whose name is not UTF-8."));
    const QFileInfo old(m_device->destination);
    const bool isShort = !m_device->shortName.isEmpty();
    // QSaveFile sees to both itself if it knows the old file.
    if (isShort && old.exists() && !old.isWritable())
        return writeFailed(QStringLiteral("it is write-protected."));
    if (isShort)
        removeLeftOver(m_device->destination);
    if (!file.open(isShort ? QIODevice::WriteOnly | QIODevice::NewOnly : QIODevice::WriteOnly))
        return writeFailed(file.errorString());
    m_device->isBeside = isShort;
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
    QFileDevice& file = m_device->file;
    // Here and not only in replace(), so that nothing slow lies between the last look at the old
    // file and its replacement.
    if (!file.flush())
        return writeFailed(file.errorString());
    if (!syncToDisk(file.handle()))
        return writeFailed(QStringLiteral("the disk reported an error."));
    m_hash = m_device->sum.result();
    return std::nullopt;
}

std::optional<FileError> StagedFile::replace() {
    if (const auto why = m_device->replace()) {
        m_device->giveUp();
        return writeFailed(*why);
    }
    syncFolder(QFileInfo(m_device->destination).path());
    return std::nullopt;
}

} // namespace hobel::io
