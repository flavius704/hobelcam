// SPDX-License-Identifier: EUPL-1.2
// Review of M1-102: what can happen to a file while a save or an export waits for it.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "hobel/file_writer.h"
#include "hobel/hbl_store.h"
#include "io/disk.h"
#include "io/record_file.h"
#include "io/staged_file.h"
#include "support/links.h"
#include "support/test_main.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <thread>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

using namespace hobel;
using namespace hobel::doc;
using hobel::test::canMakeLinks;
using hobel::test::makeLink;
using namespace std::chrono_literals;
using namespace Qt::StringLiterals;

namespace {

bool put(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

QByteArray content(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray("none");
}

Project sample() {
    Project p = hobel::test::emptyProject();
    p.sheets = {hobel::test::sheet(
        u"s1"_s, u"Front"_s,
        {hobel::test::layer(u"l1"_s, u"Cut"_s, {hobel::test::square(u"v1"_s, 10, 20, 5)})})};
    p.next = {2, 2, 2};
    return p;
}

// `whileWriting` is called when a part of the file has been written.
struct Watch final : RunWatch {
    std::function<void()> whileWriting;
    bool isCancelled() const override {
        if (whileWriting)
            whileWriting();
        return false;
    }
    void progress(std::optional<double>, const QString&) override {}
    std::optional<Error> admit(const Reply&, const Project*) override { return std::nullopt; }
};

// "code argument" or nothing.
QString codeOf(const Result<Reply>& reply) {
    return reply ? QString() : reply.error().code;
}

} // namespace

class ReviewHeldOpen : public QObject {
    Q_OBJECT

    std::optional<QTemporaryDir> m_dir;
    Registry m_commands;

    QString path(const QString& name) const { return m_dir->filePath(name); }
    // As they are on the disk, with a dot or a blank at the end too.
    static QStringList names(const QString& folder) {
#ifdef Q_OS_WIN
        QStringList all;
        WIN32_FIND_DATAW found;
        const std::wstring in =
            (QStringLiteral("\\\\?\\") + QDir::toNativeSeparators(folder) + QStringLiteral("\\*"))
                .toStdWString();
        const HANDLE look = ::FindFirstFileW(in.c_str(), &found);
        if (look == INVALID_HANDLE_VALUE)
            return all;
        do {
            const QString name = QString::fromWCharArray(found.cFileName);
            if (name != u"." && name != u"..")
                all << name;
        } while (::FindNextFileW(look, &found));
        ::FindClose(look);
        all.sort();
        return all;
#else
        return QDir(folder).entryList(
            QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDir::Name);
#endif
    }
    QStringList names() const { return names(m_dir->path()); }
    QString draw(const QString& file, bool mayOverwrite, RunWatch* watch = nullptr) const {
        Session session(m_commands, sample());
        return codeOf(
            session.run(u"view.render"_s,
                        {{u"sheet"_s, u"s1"_s}, {u"file"_s, file}, {u"overwrite"_s, mayOverwrite}},
                        Author::Mcp, 0, watch));
    }

    QString exportTo(const QString& file) const {
        Session session(m_commands, sample());
        return codeOf(session.run(
            u"project.export"_s,
            {{u"sheet"_s, u"s1"_s}, {u"file"_s, file}, {u"format"_s, u"svg"_s}}, Author::Mcp));
    }

private slots:
    void initTestCase() {
        const auto painter = [](const CommandContext&, const Sheet&,
                                const PictureRequest&) -> Result<SheetPicture> {
            return SheetPicture{"picture", 1, 1, {}, 0};
        };
        QVERIFY(addViewCommands(m_commands, painter, host::writeWholeFile));
        QVERIFY(addExportCommand(m_commands, host::writeDrawing));
    }
    void init() {
        m_dir.emplace();
        QVERIFY(m_dir->isValid());
    }

    // A scanner looks at the new file. Until it is done, somebody else makes one of that name,
    // which the person has not agreed to lose.
    void madeWhileAnExportWaits() {
        const QString file = path(u"sign.png"_s);
        std::unique_ptr<QFile> scanner;
        std::jthread other;
        Watch watch;
        watch.whileWriting = [&] {
            const QStringList there = names();
            if (scanner || there.isEmpty())
                return;
            scanner = std::make_unique<QFile>(path(there.first()));
            if (!scanner->open(QIODevice::ReadOnly))
                return;
            other = std::jthread([&] {
                std::this_thread::sleep_for(400ms);
                (void)put(file, "theirs");
                scanner->close();
            });
        };
        const QString code = draw(file, false, &watch);
        if (!other.joinable())
            QSKIP("Nobody can open the new file before it is complete.");
        other.join();
#ifndef Q_OS_WIN
        if (code.isEmpty())
            QSKIP("A file that somebody reads can be renamed here, so nothing waited.");
#endif
        QVERIFY(!code.isEmpty());
        QCOMPARE(content(file), "theirs");
        QCOMPARE(names(), QStringList{u"sign.png"_s});
    }

    // Who has the project's file open is just writing it, so waiting for the end of that is the
    // surest way to lose it.
    void changedWhileASaveWaits() {
        const QString file = path(u"job.hbl"_s);
        const auto load = host::hblLoader(m_commands, {u"HobelCAM"_s, u"0.1.0"_s});
        const auto made = proto::ProjectPath::of(file, proto::ProjectPath::For::New);
        QVERIFY(made);
        Watch watch;
        const Arguments size(QJsonObject{{u"size"_s, QJsonArray{600, 300}}});
        auto loaded = load({proto::Mode::New, made.value(), {}}, size, watch);
        QVERIFY2(loaded, loaded ? "" : qPrintable(loaded.error().message));
        const auto agree = [](const QByteArray&, const QJsonArray&) {
            return std::optional<Error>();
        };
        const auto first = loaded.value().save({file}, sample(), watch, agree);
        QVERIFY2(!first, first ? qPrintable(first->message) : "");

        QFile writer(file);
        std::jthread other;
        const auto start = [&](const QByteArray&, const QJsonArray&) {
            // The last look at the old file is over.
            if (writer.open(QIODevice::ReadWrite))
                other = std::jthread([&] {
                    std::this_thread::sleep_for(400ms);
                    writer.resize(0);
                    writer.write("theirs");
                    writer.close();
                });
            return std::optional<Error>();
        };
        const auto second = loaded.value().save({file}, sample(), watch, start);
        QVERIFY(other.joinable());
        other.join();
#ifdef Q_OS_WIN
        QVERIFY(second);
        QCOMPARE(content(file), "theirs");
#else
        QVERIFY(!second); // theirs went into the old file, which has no name any more
#endif
        QCOMPARE(names(), QStringList{u"job.hbl"_s});
    }

    // Two programs write the same file. The last one wins, and neither is told a riddle.
    void twoAtOnce_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("short") << u"sign.svg"_s;
        QTest::newRow("long") << QString(250, u'x');
    }
    void twoAtOnce() {
        QFETCH(const QString, name);
        io::StagedFile one(path(name));
        io::StagedFile two(path(name));
        const auto goesOn = [] { return false; };
        QVERIFY(!one.writeBytes("one", goesOn));
        QVERIFY(!two.writeBytes("two", goesOn));
        const auto first = one.replace();
        QVERIFY2(!first, first ? qPrintable(first->message) : "");
        QCOMPARE(content(path(name)), "one");
        QVERIFY(!two.replace());
        QCOMPARE(content(path(name)), "two");
        QCOMPARE(names(), QStringList{name});
    }

    // Windows, and Qt with it, takes dots and blanks off the end of a name.
    void namesThatWindowsChanges_data() {
        QTest::addColumn<QString>("typed");
        QTest::newRow("dot") << u"%1/sign.svg."_s;
        QTest::newRow("blank") << u"%1/sign.svg "_s;
        QTest::newRow("device") << u"%1/NUL"_s;
        QTest::newRow("project") << u"%1/job.hbl."_s;
        QTest::newRow("folder with a dot") << u"//?/%1/sub./sign.svg"_s;
    }
    void namesThatWindowsChanges() {
#ifndef Q_OS_WIN
        QSKIP("They are names like others here.");
#else
        QFETCH(const QString, typed);
        for (const wchar_t* name : {L"\\sub", L"\\sub."})
            QVERIFY(::CreateDirectoryW(
                (L"\\\\?\\" + QDir::toNativeSeparators(m_dir->path()).toStdWString() + name)
                    .c_str(),
                nullptr));
        const QString code = exportTo(typed.arg(m_dir->path()));
        const QStringList top = names();
        const QStringList sub = names(m_dir->path() + u"/sub"_s);
        const QStringList dotted = names(m_dir->path() + u"/sub."_s);
        qInfo().noquote() << "code" << code << "top" << top << "sub" << sub << "sub." << dotted;
        // QTemporaryDir cannot reach these.
        const std::wstring odd =
            L"\\\\?\\" + QDir::toNativeSeparators(m_dir->path()).toStdWString() + L"\\";
        for (const QString& name : dotted)
            (void)::DeleteFileW((odd + L"sub.\\" + name.toStdWString()).c_str());
        (void)::RemoveDirectoryW((odd + L"sub.").c_str());
        for (const QString& name : top)
            (void)::DeleteFileW((odd + name.toStdWString()).c_str());
        // Whatever the answer is: nothing under a name that other programs cannot reach, and
        // nothing left behind.
        for (const QString& name : top + sub + dotted)
            if (name != u"sub.")
                QVERIFY2(!name.endsWith(u'.') && !name.endsWith(u' ') && name != u"NUL" &&
                             !name.startsWith(u".hobelcam-"),
                         qPrintable(name));
#endif
    }

    // The person waits for all of this, and the end of a host has five seconds in all.
    void heldForLong_data() {
        QTest::addColumn<QString>("held");
        QTest::newRow("old file") << u"old"_s;
        QTest::newRow("new file") << u"new"_s;
        QTest::newRow("folder in its place") << u"folder"_s;
        QTest::newRow("move to a name that is taken") << u"move"_s;
    }
    void heldForLong() {
#ifndef Q_OS_WIN
        QSKIP("An open file can be replaced here.");
#else
        QFETCH(const QString, held);
        const QString file = path(u"sign.svg"_s);
        if (held == u"folder")
            QVERIFY(QDir().mkdir(file));
        else
            QVERIFY(put(file, "old"));
        QElapsedTimer time;
        QFile reader(file);
        if (held == u"move") {
            QVERIFY(reader.open(QIODevice::ReadOnly));
            QVERIFY(put(path(u"taken"_s), "taken"));
            time.start();
            QVERIFY(!io::moveToFreeName(file, path(u"taken"_s)));
            QCOMPARE(content(path(u"taken"_s)), "taken");
        } else {
            io::StagedFile staged(file);
            QVERIFY(!staged.writeBytes("new", [] { return false; }));
            if (held == u"new")
                for (const QString& name : names())
                    if (name != u"sign.svg")
                        reader.setFileName(path(name));
            if (held != u"folder")
                QVERIFY(reader.open(QIODevice::ReadOnly));
            time.start();
            const auto error = staged.replace();
            QVERIFY(error);
            qInfo().noquote() << error->message << time.elapsed() << "ms";
        }
        const qint64 all = time.elapsed();
        qInfo() << "in all" << all << "ms";
        reader.close();
        if (held == u"folder")
            QVERIFY(QFileInfo(file).isDir());
        else
            QCOMPARE(content(file), "old");
        QVERIFY2(all < 3500, qPrintable(QString::number(all)));
#endif
    }

    // Paths without any name in them.
    void nothingButSeparators_data() {
        QTest::addColumn<QString>("typed");
        QTest::newRow("one") << u"/"_s;
        QTest::newRow("two") << u"//"_s;
        QTest::newRow("three") << u"///"_s;
        QTest::newRow("backslashes") << u"\\\\"_s;
        QTest::newRow("disk") << u"C:/"_s;
        QTest::newRow("long") << u"//?/"_s;
    }
    void nothingButSeparators() {
        QFETCH(const QString, typed);
        QVERIFY(!exportTo(typed).isEmpty());
    }

    // Other paths without the name of a file on a disk. The reason matters, too: a person who
    // reads it has to find out what is wrong.
    void noPlaceForAFile_data() {
        QTest::addColumn<QString>("typed");
        QTest::addColumn<QString>("code");
#ifdef Q_OS_WIN
        // They name no drive, so which place that is depends on the program.
        QTest::newRow("separators") << u"/"_s << u"invalid_format"_s;
        QTest::newRow("backslash") << u"\\"_s << u"invalid_format"_s;
        QTest::newRow("drive") << u"C:/"_s << u"not_a_file"_s;
        QTest::newRow("device") << u"//./NUL"_s << u"invalid_path"_s;
        QTest::newRow("device, backslashes") << u"\\\\.\\NUL"_s << u"invalid_path"_s;
        QTest::newRow("disk") << u"//./C:"_s << u"invalid_path"_s;
        QTest::newRow("server, dot") << u"//none.invalid/share/a.svg."_s << u"invalid_path"_s;
        QTest::newRow("server, folder with a dot")
            << u"//none.invalid/share/sub./a.svg"_s << u"invalid_path"_s;
#else
        QTest::newRow("separators") << u"/"_s << u"not_a_file"_s;
#endif
        // No code: any will do.
        QTest::newRow("two") << u"//"_s << QString();
        QTest::newRow("server") << u"//none.invalid"_s << QString();
        QTest::newRow("server and share") << u"//none.invalid/share"_s << QString();
        QTest::newRow("on a server") << u"//none.invalid/share/a.svg"_s << QString();
        QTest::newRow("long, on a server") << u"//?/UNC/none.invalid/share/a.svg"_s << QString();
    }
    void noPlaceForAFile() {
        QFETCH(const QString, typed);
        QFETCH(const QString, code);
        const QString answer = exportTo(typed);
        qInfo().noquote() << answer;
        QVERIFY(!answer.isEmpty());
        if (!code.isEmpty())
            QCOMPARE(answer, code);
    }

    // Either it has moved, or nothing has changed at both names.
    void toAFreeName_data() {
        QTest::addColumn<QString>("there");
        for (const char* there : {"nothing", "file", "folder", "full folder", "no source"})
            QTest::newRow(there) << QString::fromLatin1(there);
        QTest::newRow("link") << u"link"_s;
        QTest::newRow("link to nothing") << u"link to nothing"_s;
        QTest::newRow("link to a folder") << u"link to a folder"_s;
#ifndef Q_OS_WIN
        QTest::newRow("itself") << u"itself"_s;
#endif
    }
    void toAFreeName() {
        QFETCH(const QString, there);
        if (there.startsWith(u"link") && !canMakeLinks())
            QSKIP("This user may not make links.");
        const QString from = path(u"from"_s);
        const QString to = there == u"itself" ? from : path(u"to"_s);
        const QString other = path(u"other"_s);
        if (there != u"no source")
            QVERIFY(put(from, "journal"));
        if (there == u"file")
            QVERIFY(put(to, "taken"));
        if (there.endsWith(u"folder"))
            QVERIFY(QDir().mkdir(there == u"link to a folder" ? other : to));
        if (there == u"full folder")
            QVERIFY(put(to + u"/in"_s, "taken"));
        if (there == u"link")
            QVERIFY(put(other, "taken"));
        if (there.startsWith(u"link"))
            QVERIFY(makeLink(other, to));
        const QStringList before = names();
        const bool isMoved = io::moveToFreeName(from, to);
        QCOMPARE(isMoved, there == u"nothing");
        if (isMoved) {
            QCOMPARE(names(), QStringList{u"to"_s});
            QCOMPARE(content(to), "journal");
            return;
        }
        QCOMPARE(names(), before);
        if (there != u"no source")
            QCOMPARE(content(from), "journal");
        if (there == u"file" || there == u"link")
            QCOMPARE(content(to), "taken");
        if (there == u"full folder")
            QCOMPARE(content(to + u"/in"_s), "taken");
        if (there.startsWith(u"link"))
            QVERIFY(QFileInfo(to).isSymLink());
    }

    // Folders that are written in another way, but are the same.
    void sameFolder_data() {
        QTest::addColumn<QString>("typed");
        QTest::newRow("up") << u"%1/sub/../sign.svg"_s;
        QTest::newRow("here") << u"%1/./sign.svg"_s;
        QTest::newRow("twice") << u"%1//sign.svg"_s;
#ifdef Q_OS_WIN
        QTest::newRow("long") << u"//?/%1/sign.svg"_s;
#endif
    }
    void sameFolder() {
        QFETCH(const QString, typed);
        QVERIFY(QDir(m_dir->path()).mkdir(u"sub"_s));
        QCOMPARE(exportTo(typed.arg(m_dir->path())), QString());
        QCOMPARE(names(), (QStringList{u"sign.svg"_s, u"sub"_s}));
    }

    // One that waits for its place is closed, so another save of the same file could delete it.
    void secondSaveWhileTheFirstWaits_data() { twoAtOnce_data(); }
    void secondSaveWhileTheFirstWaits() {
        QFETCH(const QString, name);
        QVERIFY(put(path(name), "old"));
        const auto goesOn = [] { return false; };
        io::StagedFile one(path(name));
        QVERIFY(!one.writeBytes("one", goesOn));
        QFile reader(path(name));
        QVERIFY(reader.open(QIODevice::ReadOnly));
        std::optional<io::FileError> second;
        {
            const std::jthread other([&] {
                std::this_thread::sleep_for(300ms);
                {
                    io::StagedFile two(path(name));
                    second = two.writeBytes("two", goesOn);
                }
                reader.close();
            });
            const auto first = one.replace();
            QVERIFY2(!first, first ? qPrintable(first->message) : "");
        }
        QVERIFY(!second);
        QCOMPARE(content(path(name)), "one");
        QCOMPARE(names(), QStringList{name});
    }

    // On Windows a young one may belong to a save that is going on.
    void ageOfLeftOvers_data() {
        QTest::addColumn<int>("age");
        QTest::addColumn<bool>("stays");
#ifdef Q_OS_WIN
        constexpr bool kStays = true;
#else
        constexpr bool kStays = false;
#endif
        QTest::newRow("new") << 0 << kStays;
        QTest::newRow("half a minute") << 30 << kStays;
        QTest::newRow("two minutes") << 120 << false;
    }
    void ageOfLeftOvers() {
        QFETCH(const int, age);
        QFETCH(const bool, stays);
        const QString name(250, u'x');
        const QString left = u".hobelcam-"_s +
                             QString::fromLatin1(io::contentHash(name.toUtf8()).toHex().first(16)) +
                             u"0123456789abcdef"_s;
        {
            QFile file(path(left));
            QVERIFY(file.open(QIODevice::WriteOnly));
            QVERIFY(file.setFileTime(QDateTime::currentDateTime().addSecs(-age),
                                     QFileDevice::FileModificationTime));
        }
        io::StagedFile staged(path(name));
        QVERIFY(!staged.writeBytes("new", [] { return false; }));
        QVERIFY(!staged.replace());
        QCOMPARE(content(path(name)), "new");
        QCOMPARE(names().contains(left), stays);
    }

    // The journal goes on in the file that it has open. If that is copied instead of renamed,
    // everything after it is lost, and nobody is told.
    void journalToALinkToNothing() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        const QString from = path(u"a.journal"_s);
        const QString to = path(u"b.journal"_s);
        QVERIFY(makeLink(path(u"nothing"_s), to));
        auto made = io::RecordFile::create(from);
        QVERIFY(std::holds_alternative<std::unique_ptr<io::RecordFile>>(made));
        auto journal = std::get<0>(std::move(made));
        QVERIFY(!journal->append(1, "first"));
        const bool isMoved = journal->moveTo(to, false);
        QVERIFY(!journal->append(2, "second"));
        QVERIFY(journal->sync());
        journal.reset();
        const auto back = io::RecordFile::look(isMoved ? to : from);
        QVERIFY(back);
        io::FileRecord record;
        QCOMPARE(back->read(record, 100), io::RecordFile::Read::Record);
        QCOMPARE(back->read(record, 100), io::RecordFile::Read::Record);
        QCOMPARE(record.bytes, "second");
    }

    // The journal on Windows is closed while it is moved. It has to go on afterwards.
    void journalHeld_data() {
        QTest::addColumn<bool>("isTarget");
        QTest::addColumn<int>("ms");
        QTest::newRow("target for a moment") << true << 400;
        QTest::newRow("itself for a moment") << false << 400;
        QTest::newRow("target for long") << true << 4000;
        QTest::newRow("itself for long") << false << 4000;
    }
    void journalHeld() {
        QFETCH(const bool, isTarget);
        QFETCH(const int, ms);
        const QString from = path(u"a.journal.new"_s);
        const QString to = path(u"a.journal"_s);
        QVERIFY(put(to, "old"));
        auto made = io::RecordFile::create(from);
        QVERIFY(std::holds_alternative<std::unique_ptr<io::RecordFile>>(made));
        auto journal = std::get<0>(std::move(made));
        QVERIFY(!journal->append(1, "first"));
        QFile reader(isTarget ? to : from);
        QVERIFY(reader.open(QIODevice::ReadOnly));
        bool isMoved = false;
        QElapsedTimer time;
        time.start();
        {
            const std::jthread closing([&] {
                std::this_thread::sleep_for(std::chrono::milliseconds(ms));
                reader.close();
            });
            isMoved = journal->moveTo(to, true);
            QVERIFY2(time.elapsed() < 3500, qPrintable(QString::number(time.elapsed())));
        }
#ifdef Q_OS_WIN
        QCOMPARE(isMoved, ms < 2000);
#else
        QVERIFY(isMoved);
#endif
        QVERIFY(journal->isSound());
        QVERIFY(!journal->append(2, "second"));
        QVERIFY(journal->sync());
        QCOMPARE(names(), isMoved ? QStringList{u"a.journal"_s}
                                  : (QStringList{u"a.journal"_s, u"a.journal.new"_s}));
        if (!isMoved)
            QCOMPARE(content(to), "old");
        journal.reset();
        const auto back = io::RecordFile::look(isMoved ? to : from);
        QVERIFY(back);
        io::FileRecord record;
        QCOMPARE(back->read(record, 100), io::RecordFile::Read::Record);
        QCOMPARE(record.bytes, "first");
        QCOMPARE(back->read(record, 100), io::RecordFile::Read::Record);
        QCOMPARE(record.bytes, "second");
        QCOMPARE(back->read(record, 100), io::RecordFile::Read::End);
    }
};

HOBEL_TEST_MAIN(ReviewHeldOpen)
#include "review_held_open.moc"
