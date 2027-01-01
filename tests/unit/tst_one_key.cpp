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

#include <array>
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

    // A disk that is mounted in a folder looks like a junction, and may have no other way to it.
    void mountedDisk() {
#ifndef Q_OS_WIN
        QSKIP("Only Windows has junctions.");
#else
        const std::wstring top = QDir::toNativeSeparators(m_dir->path().first(3)).toStdWString();
        std::array<wchar_t, 100> name{};
        if (!::GetVolumeNameForVolumeMountPointW(top.c_str(), name.data(), DWORD(name.size())))
            QSKIP("This disk has no name of its own.");
        const QString disk = QString::fromWCharArray(name.data()).sliced(4); // without "\\?\"
        QVERIFY2(disk.startsWith(QStringLiteral("Volume{")), qPrintable(disk));
        const auto away = qScopeGuard([&] {
            for (const char* each : {"disk", "folder"})
                (void)QDir().rmdir(file(each));
        });
        if (!hobel::test::makeJunction(disk, file("disk")))
            QSKIP("This user may not mount disks.");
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
            if (got) {
                QCOMPARE(got.value().file(), expected.value().file());
                ++found;
            } else {
                QVERIFY(got.error().code != QStringLiteral("several_names"));
            }
        }
        QVERIFY(saved > 0);
        QVERIFY(found > 0);
#endif
    }
};

HOBEL_TEST_MAIN(TestOneKey)
#include "tst_one_key.moc"
