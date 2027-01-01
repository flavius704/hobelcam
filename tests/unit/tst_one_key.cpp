// SPDX-License-Identifier: EUPL-1.2
// A project has one key, whatever way leads to it: two hosts would open it twice otherwise. On
// Windows a folder can stand for another one without being a link, and there are disks and servers
// for which Windows does not say where a file is. Then only one of the ways may be taken.
#include "doc/system_path.h"
#include "proto/private_dir.h"
#include "proto/project_path.h"
#include "support/links.h"
#include "support/test_main.h"

#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QTemporaryDir>

#include <atomic>
#include <memory>
#include <thread>
#include <utility>

using hobel::proto::ProjectPath;
using For = ProjectPath::For;

namespace {

bool write(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write("1") == 1;
}

} // namespace

class TestOneKey : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;
    QString file(const char* name) const { return m_dir->filePath(QString::fromLatin1(name)); }

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(QDir(m_dir->path()).mkdir(QStringLiteral("real")));
        QVERIFY(write(file("real/job.hbl")));
    }

    // Windows says where it is, and both ways are open.
    void onTheOwnDisk() {
#ifndef Q_OS_WIN
        QSKIP("Only Windows has junctions.");
#else
        QVERIFY(hobel::test::makeJunction(file("real"), file("other")));
        const auto away = qScopeGuard([&] { (void)QDir().rmdir(file("other")); });
        QVERIFY(hobel::proto::isJunction(hobel::doc::systemPath(file("other"))));
        QVERIFY(!hobel::proto::isJunction(hobel::doc::systemPath(file("real"))));
        QVERIFY(!hobel::proto::isJunction(hobel::doc::systemPath(file("real/job.hbl"))));
        QVERIFY(!hobel::proto::isJunction(hobel::doc::systemPath(file("none"))));
        for (const auto& [name, use] :
             {std::pair("job.hbl", For::Existing), {"new.hbl", For::New}}) {
            const QString rest = u'/' + QString::fromLatin1(name);
            const auto one = ProjectPath::of(file("real") + rest, use);
            const auto two = ProjectPath::of(file("other") + rest, use);
            QVERIFY(one && two);
            QCOMPARE(two.value().key(), one.value().key());
        }
#endif
    }

    // Most disks give a long name a short one too, and both are the same project.
    void shortNames() {
#ifndef Q_OS_WIN
        QSKIP("Only Windows has short names.");
#else
        QVERIFY(QDir().mkpath(file("a folder with a long name")));
        QVERIFY(write(file("a folder with a long name/a long name.hbl")));
        const QString whole = file("a folder with a long name/a long name.hbl");
        wchar_t text[1024];
        const DWORD size = ::GetShortPathNameW(
            reinterpret_cast<const wchar_t*>(QDir::toNativeSeparators(whole).utf16()), text, 1024);
        QVERIFY(size > 0 && size < 1024);
        const QString small =
            QDir::fromNativeSeparators(QString::fromWCharArray(text, qsizetype(size)));
        if (!small.contains(u'~') || small.endsWith(QStringLiteral("a long name.hbl")))
            QSKIP("This disk gives no short names.");
        QVERIFY(small != whole);
        const auto one = ProjectPath::of(whole, For::Existing);
        const auto two = ProjectPath::of(small, For::Existing);
        QVERIFY2(one, one ? "" : qPrintable(one.error().message));
        QVERIFY2(two, two ? "" : qPrintable(two.error().message));
        QCOMPARE(two.value().key(), one.value().key());
#endif
    }

    // The administrator's share of this computer stands for a server, which follows the junctions
    // on its disks itself.
    void onAServer() {
#ifndef Q_OS_WIN
        QSKIP("Only Windows has junctions.");
#else
        const QString here = QDir(m_dir->path()).absolutePath();
        const QString there =
            QStringLiteral("//localhost/%1$").arg(here.front()) + here.sliced(2) + u'/';
        if (here.at(1) != u':' || !QFileInfo(there + QStringLiteral("real/job.hbl")).isFile())
            QSKIP("This user does not reach the own disk over the network.");
        QVERIFY(hobel::test::makeJunction(file("real"), file("other")));
        const auto away = qScopeGuard([&] { (void)QDir().rmdir(file("other")); });
        QVERIFY(QFileInfo(there + QStringLiteral("other/job.hbl")).isFile());

        for (const auto& [name, use] :
             {std::pair("job.hbl", For::Existing), {"new.hbl", For::New}}) {
            const QString rest = QString::fromLatin1(name);
            // Who works on a server without such a folder is not shut out.
            const auto one = ProjectPath::of(there + QStringLiteral("real/") + rest, use);
            QVERIFY2(one, one ? "" : qPrintable(one.error().message));
            const auto two = ProjectPath::of(there + QStringLiteral("other/") + rest, use);
            if (two) { // a server that says where it is
                QCOMPARE(two.value().key(), one.value().key());
                continue;
            }
            QCOMPARE(two.error().code, QStringLiteral("several_names"));
            QVERIFY(!two.error().hint.isEmpty());
        }
#endif
    }

    // There is no folder above the top of a share, so looking for one has to end there.
    void topOfAShare() {
#ifndef Q_OS_WIN
        QSKIP("Only Windows has shares.");
#else
        const QString here = QDir(m_dir->path()).absolutePath();
        const QString top = QStringLiteral("//localhost/%1$/").arg(here.front());
        if (here.at(1) != u':' || !QFileInfo(top).isDir())
            QSKIP("This user does not reach the own disk over the network.");
        // Only asked for, not made. Not everybody may write there.
        const auto got = ProjectPath::of(top + QStringLiteral("hobelcam one key.hbl"), For::New);
        QVERIFY2(got || got.error().code == QStringLiteral("cannot_write"),
                 got ? "" : qPrintable(got.error().message));
#endif
    }

    // A disk that is mounted in a folder looks like a junction, and may have no other way to it.
    void mountedDisk() {
#ifndef Q_OS_WIN
        QSKIP("Only Windows has junctions.");
#else
        // No real one: who clears the folder of this test away might go through the junction.
        const QString disk = QStringLiteral("Volume{12345678-0000-4000-8000-123456789abc}\\");
        const auto away = qScopeGuard([&] {
            for (const char* each : {"disk", "folder"})
                (void)QDir().rmdir(file(each));
        });
        QVERIFY(hobel::test::makeJunction(disk, file("disk")));
        QVERIFY(!hobel::proto::isJunction(hobel::doc::systemPath(file("disk"))));
        // A folder on that disk is another matter.
        QVERIFY(hobel::test::makeJunction(disk + QStringLiteral("a/b"), file("folder")));
        QVERIFY(hobel::proto::isJunction(hobel::doc::systemPath(file("folder"))));
#endif
    }

    // Somebody saves while the key is asked for: what was opened has no name then.
    void whileItIsSaved() {
#ifndef Q_OS_WIN
        QSKIP("Only Windows has junctions.");
#else
        QVERIFY(hobel::test::makeJunction(file("real"), file("other")));
        const auto away = qScopeGuard([&] { (void)QDir().rmdir(file("other")); });
        const auto expected = ProjectPath::of(file("real/job.hbl"), For::Existing);
        QVERIFY(expected);
        const std::wstring to = file("real/job.hbl").toStdWString();
        const std::wstring from = file("real/next").toStdWString();
        std::atomic<bool> isOver = false;
        std::atomic<int> saved = 0;
        std::thread saving([&] {
            while (!isOver)
                if (write(file("real/next")) &&
                    ::MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING))
                    ++saved;
        });
        const auto stop = qScopeGuard([&] {
            isOver = true;
            saving.join();
        });
        int found = 0;
        const QDeadlineTimer end(3000);
        for (int i = 0; i < 2000 && !end.hasExpired(); ++i) {
            const auto got = ProjectPath::of(file("other/job.hbl"), For::Existing);
            QVERIFY2(got, got ? "" : qPrintable(got.error().message));
            QCOMPARE(got.value().file(), expected.value().file());
            ++found;
        }
        QVERIFY(saved > 0);
        QVERIFY(found > 0);
#endif
    }
};

HOBEL_TEST_MAIN(TestOneKey)
#include "tst_one_key.moc"
