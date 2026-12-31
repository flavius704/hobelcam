// SPDX-License-Identifier: EUPL-1.2
#include "io/staged_file.h"

#include "doc/system_path.h"
#include "io/disk.h"
#include "io/hbl_format.h"

#include <QCryptographicHash>
#include <QDateTime>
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

#ifndef Q_OS_WIN
constexpr int kMostLinks = 40; // as Linux follows at most

// Where links lead if nothing is there yet. Followed here to the end: Qt would go on with its own
// names, where another sign stands for bytes that are no text, and find another file.
QString behindLinksToNothing(std::filesystem::path at) {
    std::error_code failed;
    for (int links = 0; links < kMostLinks; ++links) {
        const std::filesystem::path in = at.has_parent_path() ? at.parent_path() : ".";
        if (const auto folder = std::filesystem::canonical(in, failed); !failed)
            at = folder / at.filename();
        if (!doc::isText(at.c_str()))
            return {};
#ifdef Q_OS_MACOS
        // A slash at the end asks for a folder, and Linux refuses to make a file there. macOS goes
        // through a link in front of the slash and drops the slash with it.
        if (at.filename().empty() && std::filesystem::is_symlink(at.parent_path(), failed))
            at = at.parent_path();
#endif
        const std::filesystem::path next = std::filesystem::read_symlink(at, failed);
        if (failed) // no link any more
            return doc::shownPath(at);
        at = at.parent_path() / next;
    }
    return {};
}
#endif

// Where a link leads, as only that is replaced. Empty if that is a circle, or a place whose name
// cannot be told.
QString behindLink(const QString& path) {
    const QFileInfo info(path);
    if (!info.isSymLink())
        return path;
    if (info.exists())
        return doc::behindLinks(path).value_or(QString());
#ifdef Q_OS_WIN
    return info.symLinkTarget();
#else
    return behindLinksToNothing(doc::systemPath(path));
#endif
}

constexpr qsizetype kHalfOfShortName = 16; // digits

// How the names begin that a file with this long name has until the end.
QString shortNamesOf(const QString& fileName) {
    const QByteArray hash = contentHash(fileName.toUtf8()).toHex();
    return QStringLiteral(".hobelcam-") + QString::fromLatin1(hash.first(kHalfOfShortName));
}

// QSaveFile adds seven characters to the name while it writes. For Windows see NewFile.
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
// On Windows they last while the file is written, when nobody can delete it, and then for as long
// as it waits for its place. So only an older one is surely left over.
void removeLeftOver(const QString& path) {
    const QFileInfo info(path);
    QDir folder = info.dir();
    const QString names =
        shortNamesOf(info.fileName()) + QStringLiteral("[0-9a-f]").repeated(kHalfOfShortName);
    for (const QFileInfo& found : folder.entryInfoList({names}, QDir::Files | QDir::Hidden)) {
#ifdef Q_OS_WIN
        constexpr qint64 kSurelyOver = 60; // seconds
        if (found.lastModified().secsTo(QDateTime::currentDateTime()) < kSurelyOver)
            continue;
#endif
        if (!folder.remove(found.fileName()))
            (void)removeOwnFile(found.filePath());
    }
}

#ifdef Q_OS_WIN
// As QSaveFile, which gives up and deletes what was written when the file cannot be put into its
// place at once. There it often can a moment later.
class NewFile final : public QFile {
public:
    explicit NewFile(const QString& path) : QFile(path) {}
    ~NewFile() override { giveUp(); }
    NewFile(const NewFile&) = delete;
    NewFile& operator=(const NewFile&) = delete;

    bool begin() {
        m_isThere = open(QIODevice::WriteOnly | QIODevice::NewOnly);
        return m_isThere;
    }
    std::optional<QString> moveTo(const QString& path, const std::function<bool()>& mayStill) {
        close();
        auto why = error() != NoError ? std::optional(errorString())
                                      : replaceFile(fileName(), path, mayStill);
        if (why)
            giveUp();
        m_isThere = false;
        return why;
    }

private:
    // Once, as whoever holds it that long will go on. The next save of the same file deletes it.
    void giveUp() {
        if (!m_isThere)
            return;
        close();
        (void)removeOwnFile(fileName());
        m_isThere = false;
    }
    bool m_isThere = false;
};
#else
class NewFile final : public QSaveFile {
public:
    using QSaveFile::QSaveFile;

    bool begin() { return open(QIODevice::WriteOnly); }
    std::optional<QString> moveTo(const QString& path, const std::function<bool()>& mayStill) {
        if (!commit())
            return errorString();
        if (fileName() == path)
            return std::nullopt;
        auto why = replaceFile(fileName(), path, mayStill);
        if (why)
            (void)removeFile(fileName());
        return why;
    }
};
#endif

} // namespace

// Hashes what goes into the file, so that it need not be read again.
class StagedFile::Device final : public QIODevice {
public:
    explicit Device(const QString& path)
        : destination(behindLink(path)), shortName(besideLongName(destination)),
          file(shortName.isEmpty() ? destination : shortName) {}

    const QString destination;
    const QString shortName; // which it has until the end. Empty if there is no need.
    NewFile file;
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
    NewFile& file = m_device->file;
    if (m_device->destination.isEmpty())
        return writeFailed(QStringLiteral(
            "the link leads in a circle, or to a file or folder whose name is not UTF-8."));
    const QFileInfo old(m_device->destination);
    const bool isShort = !m_device->shortName.isEmpty();
    // QSaveFile sees to both itself if it knows the old file.
    if (isShort && old.exists() && !old.isWritable())
        return writeFailed(QStringLiteral("it is write-protected."));
    if (isShort)
        removeLeftOver(m_device->destination);
    if (!file.begin())
        return writeFailed(file.errorString());
    if (old.exists())
        m_areRightsKept = takeRights(m_device->destination, file);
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
    NewFile& file = m_device->file;
    // Here and not only in commit(), so that nothing slow lies between the last look at the old
    // file and its replacement.
    if (!file.flush())
        return writeFailed(file.errorString());
    if (!syncToDisk(file.handle()))
        return writeFailed(QStringLiteral("the disk reported an error."));
    m_hash = m_device->sum.result();
    return std::nullopt;
}

std::optional<FileError> StagedFile::replace(const std::function<bool()>& mayStill) {
    if (const auto why = m_device->file.moveTo(m_device->destination, mayStill))
        return writeFailed(*why);
    syncFolder(QFileInfo(m_device->destination).path());
    return std::nullopt;
}

} // namespace hobel::io
