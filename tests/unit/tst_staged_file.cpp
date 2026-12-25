// SPDX-License-Identifier: EUPL-1.2
#include "io/hbl_format.h"
#include "io/staged_file.h"
#include "support/test_main.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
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

    // Most disks take names of up to 255 bytes, and the new file needs one beside the old.
    void longNames_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("248") << QString(248, u'x');
        QTest::newRow("249") << QString(249, u'x');
        QTest::newRow("255") << QString(255, u'x');
        QTest::newRow("254 in two bytes each") << QString(127, QChar(0x17e));
    }

    void longNames() {
        QFETCH(const QString, name);
        QVERIFY(QFile::remove(path()));
        const QString file = m_dir->filePath(name);
        for (const char* text : {"first", "second"}) {
            const QByteArray before = bytesOf(file);
            StagedFile staged(file);
            QVERIFY(!staged.writeBytes(text, goesOn));
            QCOMPARE(bytesOf(file), before);
            QVERIFY(!staged.replace());
            QCOMPARE(bytesOf(file), text);
            QCOMPARE(files(), QStringList{name});
        }
        {
            StagedFile staged(file);
            QVERIFY(!staged.writeBytes("third", goesOn));
        }
        QCOMPARE(bytesOf(file), "second");
        QCOMPARE(files(), QStringList{name});
#ifndef Q_OS_WIN
        const auto kept = QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadGroup;
        QVERIFY(QFile::setPermissions(file, kept));
        // A link stays one, and what it leads to is replaced.
        const QString link = m_dir->filePath(str("link"));
        QVERIFY(QFile::link(file, link));
        StagedFile staged(link);
        QVERIFY(!staged.writeBytes("fourth", goesOn));
        QVERIFY(!staged.replace());
        QVERIFY(QFileInfo(link).isSymLink());
        QCOMPARE(bytesOf(file), "fourth");
        QCOMPARE(QFile::permissions(file) & ~(QFile::ReadUser | QFile::WriteUser | QFile::ExeUser),
                 kept);
        QCOMPARE(files().size(), 2);

        QVERIFY(QFile::setPermissions(file, QFile::ReadOwner));
        if (QFileInfo(file).isWritable())
            QSKIP("Nothing is write-protected for this user.");
        StagedFile refused(file);
        const auto error = refused.writeBytes("fifth", goesOn);
        QVERIFY(error);
        QCOMPARE(error->code, str("write_failed"));
        QCOMPARE(bytesOf(file), "fourth");
        QCOMPARE(files().size(), 2);
#endif
    }

    // Something else has the name by the time of the replacing.
    void longNameOfAFolder() {
        const QString file = m_dir->filePath(QString(255, u'x'));
        StagedFile staged(file);
        QVERIFY(!staged.writeBytes("text", goesOn));
        QVERIFY(QDir().mkdir(file) && QDir().mkdir(file + str("/inside")));
        const auto error = staged.replace();
        QVERIFY(error);
        QCOMPARE(error->code, str("write_failed"));
        QVERIFY(QFileInfo(file + str("/inside")).isDir());
        QCOMPARE(files(), QStringList{str("job.hbl")});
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
