// SPDX-License-Identifier: EUPL-1.2
#include "io/hbl_format.h"
#include "io/staged_file.h"
#include "support/test_main.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

#include <random>

#ifndef Q_OS_WIN
#include <csignal>
#include <sys/resource.h>
#include <sys/stat.h>
#endif

using namespace hobel::io;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

QByteArray bytesOf(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("cannot be read");
}

// Does not get smaller by compression.
QByteArray noise(qsizetype size) {
    std::mt19937 random(5);
    QByteArray bytes(size, Qt::Uninitialized);
    for (char& c : bytes)
        c = static_cast<char>(random() & 0xffU);
    return bytes;
}

bool goesOn() {
    return false;
}

} // namespace

class StagedFileTest : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;
    QString path() const { return m_dir->filePath(str("job.hbl")); }
    QStringList files() const {
        return QDir(m_dir->path()).entryList(QDir::Files | QDir::Hidden, QDir::Name);
    }

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        QFile old(path());
        QVERIFY(old.open(QIODevice::WriteOnly) && old.write("old") == 3);
    }

    void replaces() {
        const std::vector<ZipEntry> entries{{str("a"), noise(9'000'000)}, {str("b"), "text"}};
        {
            StagedFile staged(path());
            QVERIFY(!staged.write(entries, goesOn));
            QCOMPARE(bytesOf(path()), "old");
            QVERIFY(!staged.replace());
            const QByteArray bytes = bytesOf(path());
            QCOMPARE(staged.hash(), QCryptographicHash::hash(bytes, QCryptographicHash::Sha256));
            QCOMPARE(contentHash(bytes), staged.hash());
            QCOMPARE(fileHash(path()), staged.hash());
        }
        const Unzipped read = readZip(bytesOf(path()), hblLimits());
        QVERIFY(!read.error);
        QCOMPARE(read.entries.size(), std::size_t(2));
        QCOMPARE(read.entries[0].bytes, entries[0].bytes);
        QCOMPARE(files(), QStringList{str("job.hbl")});
    }

    // More than one block, exactly one, and nothing at all.
    void plainBytes() {
        for (const qsizetype size : {qsizetype(9'000'000), qsizetype(4) << 20, qsizetype(0)}) {
            const QByteArray bytes = noise(size);
            StagedFile staged(path());
            QVERIFY(!staged.writeBytes(bytes, goesOn));
            QVERIFY(bytesOf(path()) != bytes);
            QVERIFY(!staged.replace());
            QVERIFY(bytesOf(path()) == bytes);
            QCOMPARE(staged.hash(), contentHash(bytes));
            QCOMPARE(files(), QStringList{str("job.hbl")});
        }
    }

    void plainBytesCancelled() {
        {
            StagedFile staged(path());
            int asked = 0;
            const auto error = staged.writeBytes(noise(20'000'000), [&] { return ++asked > 2; });
            QVERIFY(error);
            QCOMPARE(error->code, str("write_failed"));
            QCOMPARE(asked, 3);
        }
        QCOMPARE(bytesOf(path()), "old");
        QCOMPARE(files(), QStringList{str("job.hbl")});
    }

    void abandoned() {
        {
            StagedFile staged(path());
            QVERIFY(!staged.write({{str("a"), "text"}}, goesOn));
        }
        QCOMPARE(bytesOf(path()), "old");
        QCOMPARE(files(), QStringList{str("job.hbl")});
    }

    void isCancelled() {
        {
            StagedFile staged(path());
            int asked = 0;
            const auto error =
                staged.write({{str("a"), noise(20'000'000)}}, [&] { return ++asked > 2; });
            QVERIFY(error);
            QCOMPARE(error->code, str("write_failed"));
            QCOMPARE(asked, 3);
        }
        QCOMPARE(bytesOf(path()), "old");
        QCOMPARE(files(), QStringList{str("job.hbl")});
    }

    // The limit for the size of one file stands in for the end of the disk.
    void diskIsFull() {
#ifdef Q_OS_WIN
        QSKIP("There is no such limit.");
#else
        const auto before = std::signal(SIGXFSZ, SIG_IGN);
        rlimit limit{};
        QCOMPARE(getrlimit(RLIMIT_FSIZE, &limit), 0);
        const rlim_t was = limit.rlim_cur;
        for (const auto& [most, isZip] :
             {std::pair(rlim_t(0), true), std::pair(rlim_t(1'000), true),
              std::pair(rlim_t(6'000'000), true), std::pair(rlim_t(0), false),
              std::pair(rlim_t(1'000), false), std::pair(rlim_t(6'000'000), false)}) {
            limit.rlim_cur = most;
            QCOMPARE(setrlimit(RLIMIT_FSIZE, &limit), 0);
            std::optional<FileError> error;
            {
                StagedFile staged(path());
                if (isZip)
                    error = staged.write({{str("a"), noise(9'000'000)}}, goesOn);
                else
                    error = staged.writeBytes(noise(9'000'000), goesOn);
            }
            limit.rlim_cur = was;
            QCOMPARE(setrlimit(RLIMIT_FSIZE, &limit), 0);
            QVERIFY(error);
            QCOMPARE(error->code, str("write_failed"));
            QCOMPARE(bytesOf(path()), "old");
            QCOMPARE(files(), QStringList{str("job.hbl")});
        }
        (void)std::signal(SIGXFSZ, before);
#endif
    }

    void noFolder() {
        StagedFile staged(m_dir->filePath(str("nowhere/job.hbl")));
        const auto error = staged.write({{str("a"), "text"}}, goesOn);
        QVERIFY(error);
        QCOMPARE(error->code, str("write_failed"));
        QVERIFY(!fileHash(m_dir->filePath(str("nowhere/job.hbl"))));
        QVERIFY(!fileHash(m_dir->path()));
#ifndef Q_OS_WIN
        // It would wait until somebody writes into it.
        const QString pipe = m_dir->filePath(str("pipe"));
        QCOMPARE(::mkfifo(QFile::encodeName(pipe).constData(), 0600), 0);
        QVERIFY(!fileHash(pipe));
#endif
    }
};

HOBEL_TEST_MAIN(StagedFileTest)
#include "tst_staged_file.moc"
