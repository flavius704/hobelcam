// SPDX-License-Identifier: EUPL-1.2
#include "io/zip.h"

#include "io/inflate.h"

#include <QIODevice>
#include <QSet>
#include <QStringDecoder>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <utility>

namespace hobel::io {
namespace {

// The records of a ZIP archive, by PKWARE's APPNOTE.TXT, sections 4.3.7, 4.3.12 and 4.3.16.
constexpr quint32 kLocalSignature = 0x04034b50;
constexpr quint32 kDirectorySignature = 0x02014b50;
constexpr quint32 kEndSignature = 0x06054b50;
constexpr quint32 kZip64LocatorSignature = 0x07064b50;
constexpr qsizetype kLocalSize = 30;
constexpr qsizetype kDirectorySize = 46;
constexpr qsizetype kEndSize = kZipFixedSize;
constexpr qsizetype kZip64LocatorSize = 20;
constexpr qsizetype kLongestComment = 0xFFFF;

constexpr quint16 kStored = 0;
constexpr quint16 kDeflated = 8;

constexpr quint16 kFlagCompressionLevel = 1U << 1 | 1U << 2;
constexpr quint16 kFlagDescriptor = 1U << 3;
constexpr quint16 kFlagUtf8 = 1U << 11;
constexpr quint16 kKnownFlags = kFlagCompressionLevel | kFlagDescriptor | kFlagUtf8;

constexpr quint16 kZip64Field = 0x0001;

// The upper half of the external attributes is a Unix file mode, or zero. The lower half
// has the attributes of Windows, of which only the mark of a directory counts. The others
// tell how a file was kept where it was packed, and OneDrive marks ordinary files as
// reparse points. The bytes are regular contents either way, and never extracted.
constexpr quint32 kModeType = 0170000;
constexpr quint32 kModeRegular = 0100000;
constexpr quint32 kModeDirectory = 0040000;
constexpr quint32 kDosDirectory = 0x10;

constexpr qsizetype kLongestName = 512;
constexpr qsizetype kMostNameParts = 16;

// What a writer without ZIP64 can express. The largest values announce ZIP64.
constexpr qint64 kLargestClassicSize = 0xFFFFFFFE;
constexpr qint64 kMostClassicEntries = 0xFFFE;

FileError failure(const char* code, QString message, QString entry = {}) {
    return {QString::fromLatin1(code), std::move(message), std::move(entry)};
}

FileError damaged(const char* what, QString entry = {}) {
    return failure("damaged",
                   QStringLiteral("The archive is damaged: %1.").arg(QLatin1String(what)),
                   std::move(entry));
}

FileError overLimit(const char* what, qint64 measured, qint64 allowed, QString entry = {}) {
    FileError error =
        failure("limit",
                QStringLiteral("%1: %2, and at most %3 is allowed.")
                    .arg(QLatin1String(what), QString::number(measured), QString::number(allowed)),
                std::move(entry));
    error.measured = measured;
    error.allowed = allowed;
    return error;
}

qint64 largestEntry(const ZipLimits& limits, const QString& name) {
    const std::optional<qint64> own = limits.forEntry ? limits.forEntry(name) : std::nullopt;
    return own ? std::min(*own, limits.entry) : limits.entry;
}

qint64 largestArchive(const ZipLimits& limits) {
    return std::min(limits.archive, kLargestClassicSize);
}

// ---- Names

// What is wrong with a name, or null. Entries are never extracted to files, but other
// programs do that, and later versions may.
const char* problemWithName(const QString& name, QByteArrayView utf8) {
    if (name.isEmpty())
        return "it is empty";
    if (utf8.size() > kLongestName)
        return "it is longer than 512 bytes";
    for (const QChar character : name) {
        if (character.category() == QChar::Other_Control)
            return "it contains a control character";
        if (character == u'\\' || character == u':')
            return "it contains a backslash or a colon";
    }
    if (name.contains(QLatin1String("..")))
        return "it contains \"..\"";
    const QStringList parts = name.split(u'/');
    if (parts.size() > kMostNameParts)
        return "it has more than 16 parts";
    for (const QString& part : parts) {
        if (part.isEmpty() || part == QLatin1String("."))
            return "it has an empty part or a part \".\"";
    }
    return nullptr;
}

FileError unsafeName(const char* problem, const QString& name) {
    return failure(
        "unsafe_name",
        QStringLiteral("The name of an archive entry is refused: %1.").arg(QLatin1String(problem)),
        name);
}

// ---- Reading

// Little-endian numbers at fixed places. The caller has checked that the record fits.
class Record {
public:
    explicit Record(QByteArrayView bytes) : m_bytes(bytes) {}
    quint16 two(qsizetype at) const { return quint16(number(at, 2)); }
    quint32 four(qsizetype at) const { return number(at, 4); }

private:
    quint32 number(qsizetype at, int count) const {
        quint32 value = 0;
        for (int i = 0; i < count; ++i)
            value |= quint32(quint8(m_bytes[at + i])) << (8 * i);
        return value;
    }
    QByteArrayView m_bytes;
};

// Never drops a byte order mark, which QString::fromUtf8 does. False if it is not UTF-8.
bool decode(QByteArrayView utf8, QString& name) {
    QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::ConvertInitialBom |
                                                     QStringDecoder::Flag::Stateless);
    name = decoder.decode(utf8);
    return !decoder.hasError() && name.toUtf8() == utf8;
}

struct Member {
    QByteArrayView rawName;
    QString name;
    bool directory = false;
    quint16 flags = 0;
    quint16 method = 0;
    quint32 crc = 0;
    qint64 packed = 0;
    qint64 size = 0;
    qint64 offset = 0;
    QByteArrayView data;
};

struct Directory {
    qint64 start = 0;
    qint64 size = 0;
    qint64 count = 0;
};

bool hasZip64Field(QByteArrayView extra) {
    qsizetype at = 0;
    while (extra.size() - at >= 4) {
        const Record field(extra.sliced(at));
        if (field.two(0) == kZip64Field)
            return true;
        at += 4 + field.two(2);
    }
    return false;
}

// The rules both headers of an entry share.
std::optional<FileError> checkHeader(quint16 flags, quint16 method, QByteArrayView rawName,
                                     QByteArrayView extra, const QString& name) {
    if ((flags & ~kKnownFlags) != 0)
        return failure("unsupported",
                       QStringLiteral("An archive entry is encrypted or uses a ZIP feature "
                                      "that is not supported."),
                       name);
    if (method != kStored && method != kDeflated)
        return failure("unsupported",
                       QStringLiteral("An archive entry is compressed with method %1. Only "
                                      "stored and deflated entries are supported.")
                           .arg(method),
                       name);
    const auto ascii = [](char byte) { return quint8(byte) < 0x80; };
    if ((flags & kFlagUtf8) == 0 && !std::all_of(rawName.begin(), rawName.end(), ascii))
        return unsafeName("it is neither ASCII nor marked as UTF-8", name);
    if (hasZip64Field(extra))
        return failure("unsupported", QStringLiteral("ZIP64 archives are not supported."), name);
    return std::nullopt;
}

std::optional<FileError> findDirectory(QByteArrayView archive, const ZipLimits& limits,
                                       Directory& directory) {
    qsizetype end = archive.size() - kEndSize;
    const qsizetype earliest = std::max(qsizetype(0), end - kLongestComment);
    for (;; --end) {
        if (end < earliest)
            return failure("not_zip", QStringLiteral("This is not a ZIP archive, or its end is "
                                                     "missing."));
        const Record record(archive.sliced(end));
        if (record.four(0) == kEndSignature && end + kEndSize + record.two(20) == archive.size())
            break;
    }

    const Record record(archive.sliced(end));
    directory.count = record.two(10);
    directory.size = record.four(12);
    directory.start = record.four(16);
    if (directory.start + directory.size != end) {
        const bool zip64 =
            end >= kZip64LocatorSize &&
            Record(archive.sliced(end - kZip64LocatorSize)).four(0) == kZip64LocatorSignature;
        if (zip64)
            return failure("unsupported", QStringLiteral("ZIP64 archives are not supported."));
        return damaged("its directory does not end where the end record starts");
    }
    if (record.two(4) != 0 || record.two(6) != 0 || record.two(8) != record.two(10))
        return failure("unsupported",
                       QStringLiteral("Archives in several parts are not supported."));
    if (directory.count > limits.entries)
        return overLimit("Entries in the archive", directory.count, limits.entries);
    return std::nullopt;
}

std::optional<FileError> readDirectory(QByteArrayView archive, const Directory& directory,
                                       std::vector<Member>& members) {
    const QByteArrayView bytes = archive.sliced(directory.start, directory.size);
    qsizetype at = 0;
    for (qint64 i = 0; i < directory.count; ++i) {
        if (bytes.size() - at < kDirectorySize)
            return damaged("its directory has fewer entries than the end record says");
        const Record record(bytes.sliced(at));
        const qsizetype nameSize = record.two(28);
        const qsizetype extraSize = record.two(30);
        const qsizetype size = kDirectorySize + nameSize + extraSize + record.two(32);
        if (record.four(0) != kDirectorySignature || bytes.size() - at < size)
            return damaged("an entry of its directory is not valid");

        Member member;
        member.rawName = bytes.sliced(at + kDirectorySize, nameSize);
        const bool isUtf8 = decode(member.rawName, member.name);
        member.flags = record.two(8);
        member.method = record.two(10);
        member.crc = record.four(16);
        member.packed = record.four(20);
        member.size = record.four(24);
        member.offset = record.four(42);
        if (auto error =
                checkHeader(member.flags, member.method, member.rawName,
                            bytes.sliced(at + kDirectorySize + nameSize, extraSize), member.name))
            return error;
        if (!isUtf8)
            return unsafeName("it is not valid UTF-8", member.name);
        if (record.two(34) != 0)
            return failure("unsupported",
                           QStringLiteral("Archives in several parts are not supported."),
                           member.name);

        member.directory = member.name.endsWith(u'/');
        const quint32 attributes = record.four(38);
        const quint32 type = (attributes >> 16) & kModeType;
        const bool isDirectory =
            type == kModeDirectory || (type == 0 && (attributes & kDosDirectory) != 0);
        if ((type != 0 && type != kModeRegular && type != kModeDirectory) ||
            (isDirectory && !member.directory))
            return failure("unsupported",
                           QStringLiteral("An archive entry is a link or another special file."),
                           member.name);
        if (member.directory && member.size != 0)
            return damaged("a directory entry has contents", member.name);
        members.push_back(std::move(member));
        at += size;
    }
    if (at != bytes.size())
        return damaged("its directory has more than the end record says");
    return std::nullopt;
}

// Checks the local headers, and that no two entries share bytes. Finds the data.
std::optional<FileError> locateData(QByteArrayView archive, const Directory& directory,
                                    std::vector<Member>& members) {
    std::vector<Member*> byOffset;
    byOffset.reserve(members.size());
    for (Member& member : members)
        byOffset.push_back(&member);
    std::sort(byOffset.begin(), byOffset.end(),
              [](const Member* a, const Member* b) { return a->offset < b->offset; });
    if (!byOffset.empty() && byOffset.front()->offset != 0)
        return damaged("it does not start with an entry", byOffset.front()->name);

    qint64 free = 0; // the end of the entry before
    for (Member* member : byOffset) {
        if (member->offset < free)
            return damaged("two entries overlap", member->name);
        if (directory.start - member->offset < kLocalSize)
            return damaged("an entry lies outside the archive", member->name);
        const Record record(archive.sliced(member->offset));
        const qsizetype nameSize = record.two(26);
        const qsizetype extraSize = record.two(28);
        const qint64 data = member->offset + kLocalSize + nameSize + extraSize;
        if (record.four(0) != kLocalSignature || directory.start - data < member->packed)
            return damaged("an entry lies outside the archive", member->name);

        const quint16 flags = record.two(6);
        const quint16 method = record.two(8);
        const QByteArrayView rawName = archive.sliced(member->offset + kLocalSize, nameSize);
        if (auto error = checkHeader(
                flags, method, rawName,
                archive.sliced(member->offset + kLocalSize + nameSize, extraSize), member->name))
            return error;
        // With a descriptor the sizes and the checksum were not known yet when the
        // local header was written.
        const bool sizesAgree =
            (flags & kFlagDescriptor) != 0 ||
            (record.four(14) == member->crc && record.four(18) == member->packed &&
             record.four(22) == member->size);
        if (rawName != member->rawName || method != member->method || !sizesAgree)
            return damaged("the two headers of an entry differ", member->name);

        member->data = archive.sliced(data, member->packed);
        free = data + member->packed;
    }
    return std::nullopt;
}

// Some programs write "./" before every name. Drops the entry "./" itself.
std::optional<FileError> normalizeNames(std::vector<Member>& members) {
    const QLatin1String here("./");
    const auto isHere = [&](const Member& member) { return member.name == here; };
    const auto prefixed = std::ranges::count_if(members, [&](const Member& member) {
        return member.name.startsWith(here) && !isHere(member);
    });
    const auto others = std::ranges::count_if(members, std::not_fn(isHere));
    if (prefixed != 0 && prefixed != others)
        return failure("unsafe_name", QStringLiteral("Only some names in the archive start "
                                                     "with \"./\"."));

    QSet<QString> seen;
    for (Member& member : members) {
        // The folder itself has no other name, but its data is checked like any other.
        if (!isHere(member)) {
            const QString inArchive = member.name;
            if (prefixed != 0)
                member.name.remove(0, here.size());
            if (member.directory)
                member.name.chop(1);
            if (const char* problem = problemWithName(member.name, member.name.toUtf8()))
                return unsafeName(problem, inArchive);
        }
        if (seen.contains(member.name))
            return damaged("two entries have the same name", member.name);
        seen.insert(member.name);
    }
    return std::nullopt;
}

std::optional<FileError> checkSizes(const std::vector<Member>& members, const ZipLimits& limits) {
    qint64 total = 0;
    for (const Member& member : members) {
        const qint64 allowed = largestEntry(limits, member.name);
        if (member.size > allowed)
            return overLimit("Bytes in an archive entry", member.size, allowed, member.name);
        total += member.size;
    }
    if (total > limits.total)
        return overLimit("Bytes in all archive entries", total, limits.total);
    return std::nullopt;
}

std::optional<FileError> unpack(const Member& member, QByteArray& bytes) {
    if (member.method == kStored) {
        if (member.packed != member.size)
            return damaged("a stored entry has two sizes", member.name);
        bytes = member.data.toByteArray();
    } else {
        Inflated result = inflate(member.data, member.size);
        if (result.status != InflateStatus::Done || result.used != member.data.size() ||
            result.bytes.size() != member.size)
            return damaged("the compressed data of an entry is not valid", member.name);
        bytes = std::move(result.bytes);
    }
    if (crc32(bytes) != member.crc)
        return damaged("the checksum of an entry is wrong", member.name);
    return std::nullopt;
}

// ---- Writing

struct Part {
    int bytes;
    quint32 value;
};

QByteArray record(std::initializer_list<Part> parts) {
    QByteArray bytes;
    for (const Part& part : parts) {
        for (int i = 0; i < part.bytes; ++i)
            bytes.append(char(quint8(part.value >> (8 * i))));
    }
    return bytes;
}

// The fields the two headers of an entry share, in the same order in both.
QByteArray sharedFields(quint32 crc, quint32 size, quint32 nameSize) {
    return record({{2, 20}, // the version that reads this, 2.0
                   {2, kFlagUtf8},
                   {2, kStored},
                   {2, 0},      // 00:00:00
                   {2, 0x0021}, // 1980-01-01, the first day there is
                   {4, crc},
                   {4, size},
                   {4, size},
                   {2, nameSize},
                   {2, 0}}); // no extra fields
}

// Checks each write, and the archive limit once more on what is really written.
class Output {
public:
    Output(QIODevice& device, qint64 allowed) : m_device(device), m_allowed(allowed) {}

    void write(QByteArrayView bytes) {
        if (m_error)
            return;
        if (m_written + bytes.size() > m_allowed) {
            m_error = overLimit("Bytes in the archive", m_written + bytes.size(), m_allowed);
            return;
        }
        qsizetype done = 0;
        while (done < bytes.size()) {
            const qint64 step = m_device.write(bytes.data() + done, bytes.size() - done);
            if (step <= 0) {
                m_error = failure(
                    "write_failed",
                    QStringLiteral("Writing the archive failed: %1").arg(m_device.errorString()));
                return;
            }
            done += step;
        }
        m_written += bytes.size();
    }
    qint64 written() const { return m_written; }
    const std::optional<FileError>& error() const { return m_error; }

private:
    QIODevice& m_device;
    qint64 m_allowed;
    qint64 m_written = 0;
    std::optional<FileError> m_error;
};

} // namespace

Unzipped readZip(QByteArrayView archive, const ZipLimits& limits) {
    if (archive.size() > limits.archive)
        return {overLimit("Bytes in the archive", archive.size(), limits.archive), {}};
    Directory directory;
    std::vector<Member> members;
    std::optional<FileError> error = findDirectory(archive, limits, directory);
    if (!error)
        error = readDirectory(archive, directory, members);
    if (!error)
        error = locateData(archive, directory, members);
    if (!error)
        error = normalizeNames(members);
    if (!error)
        error = checkSizes(members, limits);
    if (error)
        return {std::move(error), {}};

    Unzipped result;
    for (const Member& member : members) {
        QByteArray bytes;
        if (auto wrong = unpack(member, bytes))
            return {std::move(wrong), {}};
        if (!member.directory)
            result.entries.push_back({member.name, std::move(bytes)});
    }
    return result;
}

std::optional<FileError> checkZip(const std::vector<ZipSize>& entries, const ZipLimits& limits) {
    const qint64 mostEntries = std::min(limits.entries, kMostClassicEntries);
    if (qint64(entries.size()) > mostEntries)
        return overLimit("Entries in the archive", qint64(entries.size()), mostEntries);
    qint64 archive = kZipFixedSize;
    qint64 total = 0;
    QSet<QString> seen;
    for (const ZipSize& entry : entries) {
        const QByteArray name = entry.name.toUtf8();
        if (!entry.name.isValidUtf16())
            return unsafeName("it is not valid Unicode", entry.name);
        if (const char* problem = problemWithName(entry.name, name))
            return unsafeName(problem, entry.name);
        if (seen.contains(entry.name))
            return unsafeName("another entry has it already", entry.name);
        seen.insert(entry.name);
        const qint64 allowed = largestEntry(limits, entry.name);
        if (entry.size > allowed)
            return overLimit("Bytes in an archive entry", entry.size, allowed, entry.name);
        total += entry.size;
        archive += zipEntrySize(name.size(), entry.size);
    }
    if (total > limits.total)
        return overLimit("Bytes in all archive entries", total, limits.total);
    if (archive > largestArchive(limits))
        return overLimit("Bytes in the archive", archive, largestArchive(limits));
    return std::nullopt;
}

std::optional<FileError> writeZip(QIODevice& device, const std::vector<ZipEntry>& entries,
                                  const ZipLimits& limits) {
    std::vector<ZipSize> sizes;
    sizes.reserve(entries.size());
    for (const ZipEntry& entry : entries)
        sizes.push_back({entry.name, entry.bytes.size()});
    if (auto error = checkZip(sizes, limits))
        return error;

    Output output(device, largestArchive(limits));
    QByteArray directory;
    for (const ZipEntry& entry : entries) {
        const QByteArray name = entry.name.toUtf8();
        const QByteArray shared =
            sharedFields(crc32(entry.bytes), quint32(entry.bytes.size()), quint32(name.size()));
        directory += record({{4, kDirectorySignature}, {2, 20}}) + shared +
                     record({{2, 0}, // no comment
                             {2, 0}, // on the first disk
                             {2, 0}, // no text or binary mark
                             {4, 0}, // no file attributes
                             {4, quint32(output.written())}}) +
                     name;
        output.write(record({{4, kLocalSignature}}) + shared + name);
        output.write(entry.bytes);
    }
    const auto directoryStart = quint32(output.written());
    const auto count = quint32(entries.size());
    output.write(directory);
    output.write(record({{4, kEndSignature},
                         {2, 0},
                         {2, 0},
                         {2, count},
                         {2, count},
                         {4, quint32(directory.size())},
                         {4, directoryStart},
                         {2, 0}}));
    return output.error();
}

} // namespace hobel::io
