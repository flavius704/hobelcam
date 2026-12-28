// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QByteArray>
#include <QFile>
#include <QString>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <variant>

// A file that only grows, record by record, and from which a crash can take at most the end.
// The recovery journal is one (hobel/journal.h).
namespace hobel::io {

struct FileRecord {
    quint32 kind = 0; // at most RecordFile::kMostKind
    QByteArray bytes;
};

class RecordFile {
public:
    enum class Problem {
        Missing,
        Busy, // another process has it open
        Failed
    };
    enum class Read {
        Record,
        End,
        // What follows is not a whole record, and nothing after it is one: the end of a file
        // whose writer was stopped. cut() takes it away.
        Torn,
        // The same, but there are records after it. A crash does not do that.
        Damaged,
        Failed // the disk reported an error
    };

    // A new file that is only for this user and that no other process can open here. Nothing
    // may be there yet.
    static std::variant<std::unique_ptr<RecordFile>, QString> create(const QString& path);
    // One that is there, for reading it from the start. It can be written to after the last
    // record has been read.
    static std::variant<std::unique_ptr<RecordFile>, Problem> open(const QString& path);
    // Only for reading, and nobody is kept from opening it. If another process writes to it
    // meanwhile, the end can look torn. Nothing if it cannot be opened.
    static std::unique_ptr<RecordFile> look(const QString& path);
    // Whether another process has it open for writing. Windows cannot say so: always false there.
    static bool isInUse(const QString& path);

    ~RecordFile();
    RecordFile(const RecordFile&) = delete;
    RecordFile& operator=(const RecordFile&) = delete;

    // Of a record with more than `most` bytes only the kind is given. The rest is checked, but
    // never in the memory as a whole.
    Read read(FileRecord& record, qint64 most = std::numeric_limits<qint64>::max());
    // Whether the file is too short for the record after the last one that was read, so that this
    // one was never written as a whole. False if that cannot be told.
    bool endsInRecord();
    // Everything after the last record that was read. False if it cannot be done.
    bool cut();

    // The system has it when this returns, so it outlives this process. It is on the disk
    // within `kFlushed`, if the disk keeps up. Otherwise the reason why it could not be
    // written, and the file is as before.
    std::optional<QString> append(quint32 kind, QByteArrayView bytes);
    // Waits for the disk to have everything, the name of the file too. False if it reported an
    // error.
    bool sync();
    // Once false, nobody knows what of it is on the disk, and it takes no more records.
    bool isSound() const { return m_isSound; }
    qint64 size() const { return m_end; }

    // Gives it another path in the same folder, in the place of what is there if `replaces`.
    // Otherwise nothing may be there. If this fails it has its old path.
    bool moveTo(const QString& path, bool replaces);
    // Takes it away for good.
    bool remove();

    static constexpr std::chrono::milliseconds kFlushed{800}; // at least once a second
    // Kinds are small, so that numbers in the bytes of a record hardly ever look like a header.
    static constexpr quint32 kMostKind = 255;

private:
    explicit RecordFile(const QString& path);
    bool isFollowedByRecord();
    bool isWhole(qint64 at, qint64 size, quint32 sum);
    void flushNowAndThen();
    bool reopen();

    QString m_path;
    QFile m_file;
    int m_descriptor = -1; // of m_file, for the other thread. -1 while it is closed
    qint64 m_end = 0;      // of the last whole record
    std::atomic<bool> m_isSound = true;

    // Another thread waits for the disk, so that append() does not have to. It starts with the
    // first record that is appended.
    std::thread m_flusher;
    std::mutex m_open;  // keeps the file open and its path as it is
    std::mutex m_mutex; // of what follows. Never held for long
    std::condition_variable m_wake;
    bool m_isDirty = false;
    bool m_isEnding = false;
};

} // namespace hobel::io
