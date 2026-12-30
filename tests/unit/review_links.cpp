// SPDX-License-Identifier: EUPL-1.2
// The links that other tests are made with, and what an agent reaches through a junction. That is
// a folder on Windows that stands for another one, and anybody may make it.
#include "hobel/mcp_roots.h"
#include "support/links.h"
#include "support/test_main.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <memory>

using namespace hobel::test;

namespace {

bool write(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}
QByteArray bytesOf(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

} // namespace

class LinksReview : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;
    QString file(const char* name) const { return m_dir->filePath(QString::fromLatin1(name)); }

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        const QDir dir(m_dir->path());
        QVERIFY(dir.mkdir(QStringLiteral("root")) && dir.mkdir(QStringLiteral("wide")));
        QVERIFY(write(file("wide/there"), "1"));
    }

    // A shortcut or a copy would let the other tests pass without a link.
    void theyAreReal() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        QVERIFY(makeLink(file("wide/there"), file("whole")));
        QVERIFY(makeLink(QStringLiteral("../wide/there"), file("root/near")));
        QVERIFY(makeLink(QStringLiteral("../wide"), file("root/folder")));
        QVERIFY(makeLink(file("none"), file("nothing")));
        for (const char* link : {"whole", "root/near", "root/folder", "nothing"})
            QVERIFY2(QFileInfo(file(link)).isSymLink(), link);
        QVERIFY(QFileInfo(file("root/folder")).isDir());
        // Whether QFileInfo finds it there depends on the system.
        QVERIFY(!QFile(file("nothing")).open(QIODevice::ReadOnly));
        for (const char* text : {"22", "333"}) {
            QVERIFY(write(file("wide/there"), text));
            for (const char* link : {"whole", "root/near", "root/folder/there"})
                QCOMPARE(bytesOf(file(link)), QByteArray(text));
        }
        // The link goes, and not what it leads to.
        QVERIFY(QFile::remove(file("whole")));
        QCOMPARE(bytesOf(file("wide/there")), QByteArray("333"));
        // Not over something that is there.
        QVERIFY(!makeLink(file("wide/there"), file("root/near")));
    }

    void secondName() {
        QVERIFY(addName(file("wide/there"), file("second")));
        QVERIFY(!QFileInfo(file("second")).isSymLink());
        QVERIFY(write(file("second"), "22"));
        QCOMPARE(bytesOf(file("wide/there")), QByteArray("22"));
        QVERIFY(!addName(file("none"), file("third")));
    }

    void agentAtAJunction() {
#ifndef Q_OS_WIN
        QSKIP("Only Windows has junctions.");
#else
        QVERIFY(makeJunction(file("wide"), file("root/out")));
        QCOMPARE(bytesOf(file("root/out/there")), QByteArray("1"));
        const auto roots = hobel::mcp::Roots::of({file("root")});
        QVERIFY(roots);
        const auto got = roots.value().inside(QStringLiteral("out/there"));
        QVERIFY(!got);
#endif
    }

    // A server follows the junctions of its own disks itself, and Windows then names the folder as
    // it was asked for. The administrator's share of this computer stands for such a server.
    void onTheNetwork() {
#ifndef Q_OS_WIN
        QSKIP("Only Windows has junctions.");
#else
        const QString here = QDir(m_dir->path()).absolutePath();
        const QString there =
            QStringLiteral("//localhost/%1$").arg(here.front()) + here.sliced(2) + u'/';
        if (here.at(1) != u':' || !QFileInfo(there + QStringLiteral("root")).isDir())
            QSKIP("This user does not reach the own disk over the network.");
        QVERIFY(makeJunction(file("wide"), file("root/out")));
        const auto away = qScopeGuard([&] { (void)QDir().rmdir(file("root/out")); });
        QVERIFY(QFileInfo(there + QStringLiteral("root/out/there")).exists());

        const auto roots = hobel::mcp::Roots::of({there + QStringLiteral("root")});
        QVERIFY(roots);
        QVERIFY(roots.value().inside(QStringLiteral("a.svg")));
        for (const char* path :
             {"out", "out/there", "out/a.svg", "out/new/a.svg", "out::$INDEX_ALLOCATION/there",
              "OUT::$INDEX_ALLOCATION/a.svg", "out::$INDEX_ALLOCATION/new/a.svg"}) {
            const auto got = roots.value().inside(QString::fromLatin1(path));
            QVERIFY2(!got, qPrintable(got ? got.value() : QString()));
        }
#endif
    }

    // The names with a colon above are refused as well where nobody knows them. Here the disk or
    // the server is asked first, and what it does not know is said, for the list of the Windows
    // job.
    void anotherNameOfAJunction_data() {
        QTest::addColumn<bool>("isOnTheNetwork");
        QTest::addColumn<QString>("name");
        for (const bool isOnTheNetwork : {false, true})
            for (const char* name :
                 {"out::$INDEX_ALLOCATION", "OUT::$index_allocation", "out:$I30:$INDEX_ALLOCATION"})
                QTest::addRow("%s %s", isOnTheNetwork ? "network" : "disk", name)
                    << isOnTheNetwork << QString::fromLatin1(name);
    }
    void anotherNameOfAJunction() {
#ifndef Q_OS_WIN
        QSKIP("Only Windows has junctions.");
#else
        QFETCH(const bool, isOnTheNetwork);
        QFETCH(const QString, name);
        const QString here = QDir(m_dir->path()).absolutePath();
        QCOMPARE(here.at(1), u':');
        const QString top =
            isOnTheNetwork ? QStringLiteral("//localhost/%1$").arg(here.front()) + here.sliced(2)
                           : here;
        const QString root = top + QStringLiteral("/root");
        if (!QFileInfo(root).isDir())
            QSKIP("This user does not reach the own disk over the network.");
        QVERIFY(makeJunction(file("wide"), file("root/out")));
        const auto away = qScopeGuard([&] { (void)QDir().rmdir(file("root/out")); });
        if (!QFileInfo(root + u'/' + name + QStringLiteral("/there")).exists())
            QSKIP("This name of a folder is not known there.");

        const auto roots = hobel::mcp::Roots::of({root});
        QVERIFY(roots);
        for (const char* rest : {"/there", "/a.svg", "/new/a.svg"}) {
            const auto got = roots.value().inside(name + QString::fromLatin1(rest));
            QVERIFY2(!got, qPrintable(got ? got.value() : QString()));
        }
        // As the folder of the agent it is the real one or none.
        const auto wide = hobel::mcp::Roots::of({root + u'/' + name});
        if (wide)
            QVERIFY2(wide.value().folders()[0].endsWith(QStringLiteral("/wide")),
                     qPrintable(wide.value().folders()[0]));
#endif
    }

    // Other spellings of places outside. Only asked for, nothing is written there.
    void noWayOut_data() {
        QTest::addColumn<QString>("path"); // %1 is the folder above both, %2 its short name
        for (const char* path :
             {R"(out/a.svg)", R"(OUT/a.svg)", R"(out\a.svg)", R"(out/new/a.svg)",
              R"(new\..\out\a.svg)", R"(sub/..\out/a.svg)", R"(out./a.svg)", R"(out)", R"(out/)",
              R"(out.)", R"(../wide/a.svg)", R"(..\wide\a.svg)",
              // One after the other, and to the folder above.
              R"(twice/a.svg)", R"(in/deep/a.svg)", R"(up/wide/a.svg)", R"(up/a.svg)",
              R"(up/root/out/a.svg)", R"(out/back/out/a.svg)",
              // Whole paths, for the system itself, for a device and on the network.
              R"(%1/wide/a.svg)", R"(%1/root/out/a.svg)", R"(\\?\%1\root\out\a.svg)",
              R"(\\?\%1\wide\a.svg)", R"(//?/%1/root/out/a.svg)", R"(\\.\%1\root\out\a.svg)",
              R"(//./%1/wide/a.svg)", R"(\\?\%1\root\..\wide\a.svg)", R"(\\localhost\none\a.svg)",
              R"(\\?\UNC\localhost\none\a.svg)", R"(%2/root/out/a.svg)", R"(%2/wide/a.svg)",
              R"(%2/ROOT/OUT/a.svg)"})
            QTest::newRow(path) << QString::fromLatin1(path);
    }
    void noWayOut() {
#ifndef Q_OS_WIN
        QSKIP("Only Windows has junctions.");
#else
        QFETCH(QString, path);
        QVERIFY(QDir(m_dir->path()).mkdir(QStringLiteral("root/sub")));
        // Taken away before the folder is, so that nobody deletes through them.
        const char* const junctions[][2] = {{"wide", "root/out"},    {"root/out", "root/twice"},
                                            {"root/sub", "root/in"}, {"wide", "root/sub/deep"},
                                            {".", "root/up"},        {"root", "wide/back"}};
        const auto away = qScopeGuard([&] {
            for (const auto& each : junctions)
                (void)QDir().rmdir(file(each[1]));
        });
        for (const auto& each : junctions)
            QVERIFY2(makeJunction(QDir::cleanPath(file(each[0])), file(each[1])), each[1]);
        const QString whole = QDir::toNativeSeparators(m_dir->path());
        std::vector<wchar_t> brief(1000);
        QVERIFY(::GetShortPathNameW(whole.toStdWString().c_str(), brief.data(), 1000));
        path.replace(QStringLiteral("%1"), whole);
        path.replace(QStringLiteral("%2"), QString::fromWCharArray(brief.data()));
        for (const char* given : {"root", "wide/back", "root/up/ROOT"}) {
            const auto roots = hobel::mcp::Roots::of({file(given)});
            QVERIFY(roots);
            const auto got = roots.value().inside(path);
            QVERIFY2(!got, got ? qPrintable(got.value()) : "");
        }
#endif
    }

    // The person who sets the server up may name the folder in any way that Windows takes, and so
    // may the agent.
    void anyNameOfTheFolder() {
#ifndef Q_OS_WIN
        QSKIP("Only Windows has junctions.");
#else
        QVERIFY(QDir(m_dir->path()).mkdir(QStringLiteral("root/a long name")));
        const auto away = qScopeGuard([&] {
            for (const char* each : {"alias of it", "alias", "root/a long name/out"})
                (void)QDir().rmdir(file(each));
        });
        QVERIFY(makeJunction(file("wide"), file("root/a long name/out")));
        QVERIFY(makeJunction(file("root"), file("alias")));
        QVERIFY(makeJunction(file("alias"), file("alias of it")));
        QVERIFY(write(file("root/a long name/there"), "1"));
        const QString whole = QDir::toNativeSeparators(file("root/a long name"));
        std::vector<wchar_t> brief(1000);
        QVERIFY(::GetShortPathNameW(whole.toStdWString().c_str(), brief.data(), 1000));
        const QStringList names{whole,
                                // Wine tells how a name is spelled only if it is a short one.
                                file("ROOT/a long name"), whole + u'\\',
                                QStringLiteral("\\\\?\\") + whole,
                                QString::fromWCharArray(brief.data()), file("alias/a long name"),
                                file("ALIAS OF IT/a long name")};
        for (const QString& root : names) {
            const auto roots = hobel::mcp::Roots::of({root});
            QVERIFY2(roots, qPrintable(root));
            for (const QString& name : names) {
                const QString said = root + QStringLiteral(" <- ") + name;
                for (const char* each : {"/there", "/new.svg", "/new/a.svg"}) {
                    const auto got = roots.value().inside(name + QString::fromLatin1(each));
                    QVERIFY2(got, qPrintable(said));
                    QCOMPARE(got.value(), roots.value().folders()[0] + QString::fromLatin1(each));
                    // The server asks twice, and the answers have to agree.
                    QCOMPARE(roots.value().inside(got.value()).value(), got.value());
                }
                QVERIFY2(!roots.value().inside(name + QStringLiteral("/out/there")),
                         qPrintable(said));
            }
        }
#endif
    }

    // The answer names the place that was looked at, so turning the junction afterwards does not
    // take the file elsewhere, and a new one is found when it is asked for again.
    void turnedAfterTheCheck() {
#ifndef Q_OS_WIN
        QSKIP("Only Windows has junctions.");
#else
        const QDir dir(m_dir->path());
        QVERIFY(dir.mkdir(QStringLiteral("root/sub")));
        const auto away = qScopeGuard([&] {
            for (const char* each : {"root/j", "root/new"})
                (void)QDir().rmdir(file(each));
        });
        QVERIFY(makeJunction(file("root/sub"), file("root/j")));
        const auto roots = hobel::mcp::Roots::of({file("root")});
        const QString old = roots.value().inside(QStringLiteral("j/a.svg")).value();
        const QString made = roots.value().inside(QStringLiteral("new/a.svg")).value();
        QVERIFY(dir.rmdir(QStringLiteral("root/j")));
        QVERIFY(makeJunction(file("wide"), file("root/j")));
        QVERIFY(old.endsWith(QStringLiteral("/root/sub/a.svg")));
        QCOMPARE(roots.value().inside(old).value(), old);
        QVERIFY(!roots.value().inside(QStringLiteral("j/a.svg")));
        QVERIFY(makeJunction(file("wide"), file("root/new")));
        QVERIFY(!roots.value().inside(made));
#endif
    }
};

HOBEL_TEST_MAIN(LinksReview)
#include "review_links.moc"
