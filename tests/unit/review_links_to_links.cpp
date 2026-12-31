// SPDX-License-Identifier: EUPL-1.2
// By the reviewer of M1-97. Where a chain of links ends is what the system itself says: it makes a
// file through the same links in a second folder, and StagedFile has to make it in the same place.
#include "io/staged_file.h"
#include "support/test_main.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <filesystem>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <vector>

#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

using hobel::io::StagedFile;
namespace fs = std::filesystem;

class ReviewLinksToLinks : public QObject {
    Q_OBJECT

#ifdef Q_OS_UNIX
    static bool goesOn() { return false; }

    // What is where: "folder", "-> target" or "= content".
    using Tree = std::map<std::string, std::string>;
    static Tree treeOf(const fs::path& in) {
        Tree tree;
        for (const auto& entry : fs::recursive_directory_iterator(in)) {
            const std::string name = entry.path().lexically_relative(in).string();
            if (entry.is_symlink()) {
                // Each folder has links to places in itself.
                std::string to = fs::read_symlink(entry.path()).string();
                if (to.starts_with(in.string()))
                    to = "(here)" + to.substr(in.string().size());
                tree[name] = "-> " + to;
            } else if (entry.is_directory()) {
                tree[name] = "folder";
            } else {
                QFile file(QFile::decodeName(entry.path().c_str()));
                tree[name] = file.open(QFile::ReadOnly) ? "= " + file.readAll().toStdString() : "?";
            }
        }
        return tree;
    }
    static QString shown(const Tree& tree) {
        QString all;
        for (const auto& [name, what] : tree)
            all += QString::fromStdString(name + " " + what + "\n");
        return all;
    }
    static void put(const fs::path& path, const char* bytes) {
        QFile file(QFile::decodeName(path.c_str()));
        QVERIFY(file.open(QFile::WriteOnly) && file.write(bytes) == qint64(qstrlen(bytes)));
    }
    static constexpr int kMany = 50;
    static int linksFrom(fs::path at) {
        std::error_code failed;
        for (int count = 0; count < kMany; ++count) {
            const fs::path to = fs::read_symlink(at, failed);
            if (failed)
                return count;
            at = at.parent_path() / to;
        }
        return kMany;
    }
    static bool systemWrites(const fs::path& path) {
        const int file = ::open(path.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0666);
        if (file < 0)
            return false;
        const bool isWhole = ::write(file, "new", 3) == 3;
        return ::close(file) == 0 && isWhole;
    }
    static bool stagedWrites(const fs::path& path) {
        StagedFile staged(QFile::decodeName(path.c_str()));
        return !staged.writeBytes("new", goesOn) && !staged.replace();
    }
#endif

private slots:
#ifdef Q_OS_UNIX
    void leadWhereTheSystemSays() {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const fs::path top(fs::canonical(dir.path().toStdString()));
        std::mt19937 random(97);
        const auto any = [&](std::size_t count) { return std::size_t(random() % count); };
        const std::vector<std::string> folders{"", "a/", "a/b/", "c/"};
        const std::vector<std::string> names{"p", "q", "r", "s", "t", "u", "v", "w"};
        // Before a name on the way: folders, links to folders, and what is not there.
        const std::vector<std::string> ways{"",   "./",    "../",   "a/",      "a/b/", "c/",
                                            "d/", "../a/", "../c/", "d/../c/", "x/",   "x/../"};
        int written = 0, throughMany = 0, differing = 0;
        for (int round = 0; round < 800; ++round) {
            const fs::path one = top / ("one" + std::to_string(round));
            const fs::path two = top / ("two" + std::to_string(round));
            std::vector<std::pair<std::string, std::string>> links;
            for (const std::string& folder : folders)
                for (const std::string& name : names)
                    if (any(2) == 0) {
                        // One after the other, in the same order with every compiler.
                        const std::string last = names[any(names.size())];
                        std::string to = ways[any(ways.size())] + last;
                        if (any(6) == 0)
                            to = "/" + to; // from the top of the tree
                        if (any(25) == 0)
                            to += "/";
                        links.emplace_back(folder + name, to);
                    }
            QVERIFY(!links.empty());
            const std::string asD = folders[1 + any(3)];
            const std::string asX = any(2) ? "nowhere" : "../c";
            std::vector<std::string> files;
            for (const std::string& folder : folders)
                for (const std::string& name : names)
                    if (any(4) == 0 && std::ranges::none_of(links, [&](const auto& link) {
                            return link.first == folder + name;
                        }))
                        files.push_back(folder + name);
            for (const fs::path& tree : {one, two}) {
                fs::create_directories(tree / "a/b");
                fs::create_directory(tree / "c");
                fs::create_directory_symlink(asD, tree / "d");
                fs::create_directory_symlink(asX, tree / "a/x");
                for (const auto& [name, to] : links)
                    fs::create_symlink(to[0] == '/' ? tree.string() + to : to, tree / name);
                for (const std::string& file : files)
                    put(tree / file, "old");
            }
            const Tree before = treeOf(one);
            QCOMPARE(shown(treeOf(two)), shown(before));
            // Mostly through several links, which is what is new, and not in a circle.
            std::string from;
            bool isLong = false;
            for (int tries = 0; tries < 40 && !isLong; ++tries) {
                from = links[any(links.size())].first;
                const int count = linksFrom(one / from);
                isLong = count > 1 && count < kMany;
                if (round % 4 == 0)
                    break;
            }
            const bool isWritten = stagedWrites(one / from);
            const bool isExpected = systemWrites(two / from);
            const QString what =
                QString::fromStdString(
                    "round " + std::to_string(round) + ": " + from +
                    (isExpected ? ", the system writes\n" : ", the system does not write\n")) +
                shown(before);
            const Tree after = treeOf(one);
            if (isWritten != isExpected) {
                // Told together: another system may differ in more than one way.
                if (++differing <= 5)
                    qInfo().noquote() << what;
                fs::remove_all(one);
                fs::remove_all(two);
                continue;
            }
            QVERIFY2(after == treeOf(two),
                     qPrintable(what + QStringLiteral("---\n") + shown(after)));
            if (!isWritten)
                QVERIFY2(after == before, qPrintable(what)); // nothing is left behind
            written += isWritten;
            throughMany += isWritten && isLong;
            fs::remove_all(one);
            fs::remove_all(two);
        }
        qInfo() << written << "written," << throughMany << "of them through several links";
        QCOMPARE(differing, 0);
        QVERIFY(throughMany > 100);
    }

    // An existing file behind several links is replaced where it is, with its rights.
    void replacesTheFileAtTheEnd() {
        const QTemporaryDir dir;
        const fs::path in(fs::canonical(dir.path().toStdString()));
        fs::create_directory(in / "sub");
        put(in / "sub/file", "old");
        QCOMPARE(::chmod((in / "sub/file").c_str(), 0640), 0);
        fs::create_symlink("../third", in / "sub/second");
        fs::create_symlink("sub/file", in / "third");
        fs::create_symlink("sub/second", in / "first");
        Tree wanted = treeOf(in);
        wanted["sub/file"] = "= new";
        QVERIFY(stagedWrites(in / "first"));
        QCOMPARE(shown(treeOf(in)), shown(wanted));
        struct stat is{};
        QCOMPARE(::stat((in / "sub/file").c_str(), &is), 0);
        QCOMPARE(int(is.st_mode & 0777), 0640);
    }

    // A name that needs a short one while it is written is long at the end of the chain only.
    void longNameAtTheEnd() {
        const QTemporaryDir dir;
        const fs::path in(fs::canonical(dir.path().toStdString()));
        fs::create_directory(in / "sub");
        const std::string name(250, 'n');
        fs::create_symlink("sub/second", in / "first");
        fs::create_symlink(name, in / "sub/second");
        Tree wanted = treeOf(in);
        wanted["sub/" + name] = "= new";
        QVERIFY(stagedWrites(in / "first"));
        QCOMPARE(shown(treeOf(in)), shown(wanted));
    }

    // What was found at first stays the place, whatever becomes of the links.
    void linksThatChangeMeanwhile_data() {
        QTest::addColumn<bool>("isBegun");
        QTest::addColumn<QString>("to");
        for (const bool isBegun : {false, true})
            for (const char* to : {"other", "second", "nothing"})
                QTest::addRow("%s, %s", isBegun ? "written" : "not yet", to)
                    << isBegun << QString::fromLatin1(to);
    }
    void linksThatChangeMeanwhile() {
        QFETCH(const bool, isBegun);
        QFETCH(const QString, to);
        const QTemporaryDir dir;
        const fs::path in(fs::canonical(dir.path().toStdString()));
        put(in / "other", "old");
        fs::create_symlink("second", in / "first");
        fs::create_symlink("end", in / "second");
        const auto change = [&] {
            fs::remove(in / "second");
            fs::create_symlink(to.toStdString(), in / "second");
        };
        StagedFile staged(QFile::decodeName((in / "first").c_str()));
        if (!isBegun)
            change();
        QVERIFY(!staged.writeBytes("new", goesOn));
        if (isBegun)
            change();
        Tree wanted{{"other", "= old"},
                    {"first", "-> second"},
                    {"second", "-> " + to.toStdString()},
                    {"end", "= new"}};
        QVERIFY(!staged.replace());
        QCOMPARE(shown(treeOf(in)), shown(wanted));
    }

    // Rights are missing on the way: nothing is known about the end, and nothing is written.
    void folderWithoutRights() {
        if (::geteuid() == 0)
            QSKIP("root may do everything");
        const QTemporaryDir dir;
        const fs::path in(fs::canonical(dir.path().toStdString()));
        fs::create_directory(in / "shut");
        fs::create_symlink("shut/second", in / "first");
        fs::create_symlink("../end", in / "shut/second");
        const Tree before = treeOf(in);
        QCOMPARE(::chmod((in / "shut").c_str(), 0), 0);
        const bool isWritten = stagedWrites(in / "first");
        QCOMPARE(::chmod((in / "shut").c_str(), 0700), 0);
        QVERIFY(!isWritten);
        QCOMPARE(shown(treeOf(in)), shown(before));
    }

    // As many as the system follows, less one that nobody will miss.
    void longChains_data() {
        QTest::addColumn<int>("count");
        QTest::addColumn<bool>("isWritten");
        QTest::newRow("39") << 39 << true;
        QTest::newRow("41") << 41 << false;
        QTest::newRow("400") << 400 << false;
    }
    void longChains() {
        QFETCH(const int, count);
        QFETCH(const bool, isWritten);
        const QTemporaryDir dir;
        const fs::path in(fs::canonical(dir.path().toStdString()));
        for (int i = 0; i < count; ++i)
            fs::create_symlink("l" + std::to_string(i + 1), in / ("l" + std::to_string(i)));
        Tree wanted = treeOf(in);
        if (isWritten)
            wanted["l" + std::to_string(count)] = "= new";
        QCOMPARE(stagedWrites(in / "l0"), isWritten);
        QCOMPARE(shown(treeOf(in)), shown(wanted));
    }
#else
    void onlyOnUnix() { QSKIP("Links are followed by Windows itself"); }
#endif
};

HOBEL_TEST_MAIN(ReviewLinksToLinks)
#include "review_links_to_links.moc"
