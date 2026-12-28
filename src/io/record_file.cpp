// SPDX-License-Identifier: EUPL-1.2
#include "io/record_file.h"

#include "io/disk.h"
#include "io/inflate.h"

#include <QFileInfo>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#else
#include <cstdio>
#include <sys/file.h>
#endif

namespace hobel::io {
namespace {

// In front of the bytes of each record, all in little-endian order: kMagic, kind (4 bytes
// each), size (8), the checksum of the bytes, and that of this header with the place of the
// record in the file. So nothing that is copied or left from another file is read as a record.
constexpr quint32 kMagic = 0x4c4a4248; // "HBJL"
constexpr qint64 kHeader = 24;
constexpr qint64 kBlock = qint64(4) << 20;
constexpr auto kPrivate = QFile::ReadOwner | QFile::WriteOwner;

struct Header {
    quint32 kind = 0;
    qint64 size = 0;
    quint32 sum = 0;
};

quint32 headerSum(const char* header, qint64 place) {
    std::array<char, 8> at{};
    qToLittleEndian(place, at.data());
    return crc32({at.data(), 8}, crc32({header, 20}));
}

std::array<char, kHeader> headerBytes(const Header& header, qint64 place) {
    std::array<char, kHeader> bytes{};
    qToLittleEndian(kMagic, bytes.data());
    qToLittleEndian(header.kind, bytes.data() + 4);
    qToLittleEndian(header.size, bytes.data() + 8);
    qToLittleEndian(header.sum, bytes.data() + 16);
    qToLittleEndian(headerSum(bytes.data(), place), bytes.data() + 20);
    return bytes;
}

// Of a record that need not be at its place in the file.
std::optional<Header> readMovedHeader(const char* bytes) {
    if (qFromLittleEndian<quint32>(bytes) != kMagic)
        return std::nullopt;
    const Header header{qFromLittleEndian<quint32>(bytes + 4), qFromLittleEndian<qint64>(bytes + 8),
                        qFromLittleEndian<quint32>(bytes + 16)};
    return header.size >= 0 && header.kind <= RecordFile::kMostKind ? std::optional(header)
                                                                    : std::nullopt;
}

std::optional<Header> readHeader(const char* bytes, qint64 place) {
    return qFromLittleEndian<quint32>(bytes + 20) == headerSum(bytes, place)
               ? readMovedHeader(bytes)
               : std::nullopt;
}

// For the life of this process. False if another one has it. A file system without locks
// cannot say so. Windows needs none: there all programs of a user see the same registrations
// of hosts, which already allow one host for each path (docs/protocol.md, "Finding a host").
bool lock([[maybe_unused]] int descriptor) {
#ifdef Q_OS_WIN
    return true;
#else
    return flock(descriptor, LOCK_EX | LOCK_NB) == 0 || errno != EWOULDBLOCK;
#endif
}

bool rename(const QString& from, const QString& to, bool replaces) {
#ifdef Q_OS_WIN
    return MoveFileExW(from.toStdWString().c_str(), to.toStdWString().c_str(),
                       replaces ? MOVEFILE_REPLACE_EXISTING : 0) != 0;
#else
    if (!replaces && (QFileInfo::exists(to) || QFileInfo(to).isSymLink()))
        return false;
    return std::rename(QFile::encodeName(from).constData(), QFile::encodeName(to).constData()) == 0;
#endif
}

} // namespace

RecordFile::RecordFile(const QString& path) : m_path(path), m_file(path) {}

std::variant<std::unique_ptr<RecordFile>, QString> RecordFile::create(const QString& path) {
    std::unique_ptr<RecordFile> made(new RecordFile(path));
    QFile& file = made->m_file;
    if (!file.open(QIODevice::ReadWrite | QIODevice::NewOnly | QIODevice::Unbuffered, kPrivate))
        return file.errorString();
    made->m_descriptor = file.handle();
    if (!lock(made->m_descriptor))
        return QStringLiteral("Another program has it open.");
    return made;
}

std::variant<std::unique_ptr<RecordFile>, RecordFile::Problem>
RecordFile::open(const QString& path) {
    std::unique_ptr<RecordFile> found(new RecordFile(path));
    QFile& file = found->m_file;
    if (!file.open(QIODevice::ReadWrite | QIODevice::ExistingOnly | QIODevice::Unbuffered))
        return QFileInfo::exists(path) || QFileInfo(path).isSymLink() ? Problem::Failed
                                                                      : Problem::Missing;
    found->m_descriptor = file.handle();
    if (!lock(found->m_descriptor))
        return Problem::Busy;
    return found;
}

std::unique_ptr<RecordFile> RecordFile::look(const QString& path) {
    std::unique_ptr<RecordFile> found(new RecordFile(path));
    if (!found->m_file.open(QIODevice::ReadOnly | QIODevice::ExistingOnly | QIODevice::Unbuffered))
        return nullptr;
    // Without the descriptor nothing is written.
    found->m_isSound = false;
    return found;
}

bool RecordFile::isInUse([[maybe_unused]] const QString& path) {
#ifdef Q_OS_WIN
    return false;
#else
    // Shared, so that two who look are not in each other's way. Closing gives it back.
    QFile file(path);
    return file.open(QIODevice::ReadOnly | QIODevice::ExistingOnly | QIODevice::Unbuffered) &&
           flock(file.handle(), LOCK_SH | LOCK_NB) != 0 && errno == EWOULDBLOCK;
#endif
}

RecordFile::~RecordFile() {
    {
        const std::lock_guard guard(m_mutex);
        m_isEnding = true;
    }
    m_wake.notify_all();
    if (m_flusher.joinable())
        m_flusher.join();
}

RecordFile::Read RecordFile::read(FileRecord& record, qint64 most) {
    const qint64 left = m_file.size() - m_end;
    if (left <= 0)
        return Read::End;
    const auto broken = [&] {
        if (isFollowedByRecord())
            return Read::Damaged;
        return m_file.error() == QFileDevice::NoError ? Read::Torn : Read::Failed;
    };
    if (left < kHeader)
        return Read::Torn;
    std::array<char, kHeader> start{};
    if (!m_file.seek(m_end) || m_file.read(start.data(), kHeader) != kHeader)
        return Read::Failed;
    const auto header = readHeader(start.data(), m_end);
    if (!header || header->size > left - kHeader)
        return broken();
    QByteArray bytes;
    if (header->size > most) {
        if (!isWhole(m_end + kHeader, header->size, header->sum))
            return broken();
    } else {
        bytes = m_file.read(header->size);
        if (bytes.size() != header->size)
            return Read::Failed;
        if (crc32(bytes) != header->sum)
            return broken();
    }
    record = {header->kind, std::move(bytes)};
    m_end += kHeader + header->size;
    return Read::Record;
}

bool RecordFile::endsInRecord() {
    const qint64 left = m_file.size() - m_end;
    if (left < kHeader)
        return left > 0;
    std::array<char, kHeader> start{};
    if (!m_file.seek(m_end) || m_file.read(start.data(), kHeader) != kHeader)
        return false;
    const auto header = readHeader(start.data(), m_end);
    return header && header->size > left - kHeader;
}

// Whether these are the bytes that the checksum in the header is of.
bool RecordFile::isWhole(qint64 at, qint64 size, quint32 sum) {
    if (size > m_file.size() - at || !m_file.seek(at))
        return false;
    quint32 found = 0;
    while (size > 0) {
        const QByteArray block = m_file.read(std::min(size, kBlock));
        if (block.isEmpty())
            return false;
        found = crc32(block, found);
        size -= block.size();
    }
    return found == sum;
}

// Whether anything behind the place where the next record should be is the header of one, or
// a whole one that is not where it was written: then something before it is missing or doubled.
// That can be at the very place too. What a crash has cut off there is not whole. After a power
// cut a file can end in zeros, which look like a record without bytes behind the start of a header.
// But then the header has no checksum of its own either.
bool RecordFile::isFollowedByRecord() {
    std::array<char, 4> magic{};
    qToLittleEndian(kMagic, magic.data());
    const QByteArrayView wanted(magic);
    qint64 at = m_end;
    while (m_file.seek(at)) {
        const QByteArray block = m_file.read(kBlock);
        if (block.size() < kHeader)
            return false;
        for (qsizetype i = 0; (i = block.indexOf(wanted, i)) >= 0; ++i) {
            if (i + kHeader > block.size())
                break;
            const char* bytes = block.constData() + i;
            const auto moved = readMovedHeader(bytes);
            if ((at + i > m_end && readHeader(bytes, at + i)) ||
                (moved && qFromLittleEndian<quint32>(bytes + 20) != 0 &&
                 isWhole(at + i + kHeader, moved->size, moved->sum)))
                return true;
        }
        at += block.size() - kHeader + 1; // a header may lie across the end of the block
    }
    return false;
}

bool RecordFile::cut() {
    m_isSound = m_isSound && m_file.resize(m_end) && m_file.seek(m_end);
    return m_isSound;
}

std::optional<QString> RecordFile::append(quint32 kind, QByteArrayView bytes) {
    Q_ASSERT(kind <= kMostKind);
    if (!m_isSound)
        return QStringLiteral("The disk reported an error.");
    if (!m_flusher.joinable())
        m_flusher = std::thread([this] { flushNowAndThen(); });
    const auto header = headerBytes({kind, bytes.size(), crc32(bytes)}, m_end);
    if (!m_file.seek(m_end) || m_file.write(header.data(), kHeader) != kHeader ||
        m_file.write(bytes.data(), bytes.size()) != bytes.size()) {
        QString why = m_file.errorString();
        m_file.unsetError();
        cut();
        return why;
    }
    m_end += kHeader + bytes.size();
    {
        const std::lock_guard guard(m_mutex);
        m_isDirty = true;
    }
    m_wake.notify_all();
    return std::nullopt;
}

bool RecordFile::sync() {
    const std::lock_guard open(m_open);
    {
        const std::lock_guard guard(m_mutex);
        m_isDirty = false;
    }
    if (m_descriptor < 0 || !syncToDisk(m_descriptor))
        m_isSound = false;
    syncFolder(QFileInfo(m_path).path());
    return m_isSound;
}

void RecordFile::flushNowAndThen() {
    std::unique_lock guard(m_mutex);
    while (true) {
        m_wake.wait(guard, [&] { return m_isDirty || m_isEnding; });
        m_wake.wait_for(guard, kFlushed, [&] { return m_isEnding; });
        const bool isLast = m_isEnding;
        if (m_isDirty) {
            guard.unlock();
            sync();
            guard.lock();
        }
        if (isLast)
            return;
    }
}

// Windows does not rename a file that is open. The lock goes with the open file elsewhere.
bool RecordFile::reopen() {
#ifdef Q_OS_WIN
    m_file.setFileName(m_path);
    m_isSound =
        m_file.open(QIODevice::ReadWrite | QIODevice::ExistingOnly | QIODevice::Unbuffered) &&
        m_isSound;
    m_descriptor = m_file.handle();
#endif
    return m_isSound;
}

bool RecordFile::moveTo(const QString& path, bool replaces) {
    const std::lock_guard open(m_open);
#ifdef Q_OS_WIN
    m_file.close();
    m_descriptor = -1;
#endif
    const bool isMoved = rename(m_path, path, replaces);
    if (isMoved)
        m_path = path;
    reopen();
    syncFolder(QFileInfo(m_path).path());
    return isMoved;
}

bool RecordFile::remove() {
    const std::lock_guard open(m_open);
    {
        const std::lock_guard guard(m_mutex);
        m_isDirty = false;
    }
    m_isSound = false;
    m_descriptor = -1;
#ifdef Q_OS_WIN
    m_file.close();
#endif
    const bool isGone = QFile::remove(m_path);
    syncFolder(QFileInfo(m_path).path());
    return isGone;
}

} // namespace hobel::io
