// SPDX-License-Identifier: EUPL-1.2
// Written by the reviewer of M1-73. Journals of other versions: what the list of unsaved projects
// says has to fit what a recovery then does, whatever is in the first record.
#include "hobel/journal.h"
#include "hobel/unsaved.h"
#include "io/record_file.h"
#include "proto/host_finder.h"
#include "support/peer.h"
#include "support/test_main.h"

#include <QCborMap>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>

#include <limits>
#include <memory>

using namespace hobel;
using namespace hobel::proto;
using namespace hobel::test;
using host::Journal;
using host::JournalFolder;

namespace {

QByteArray bytesOf(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("cannot be read");
}

void write(const QString& path, const QByteArray& bytes) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size())
        qFatal("cannot write");
}

std::vector<io::FileRecord> recordsOf(const QString& path) {
    std::vector<io::FileRecord> records;
    auto opened = io::RecordFile::open(path);
    if (opened.index() != 0)
        qFatal("no journal");
    io::FileRecord record;
    while (std::get<0>(opened)->read(record) == io::RecordFile::Read::Record)
        records.push_back(record);
    return records;
}

// An invalid value takes the number away.
void setFormat(const QString& path, const QCborValue& format) {
    std::vector<io::FileRecord> records = recordsOf(path);
    QCborMap first = QCborValue::fromCbor(records.at(0).bytes).toMap();
    if (format.isInvalid())
        first.remove(str("format"));
    else
        first[str("format")] = format;
    records[0].bytes = first.toCborValue().toCbor();
    if (!QFile::remove(path))
        qFatal("cannot remove");
    auto made = io::RecordFile::create(path);
    if (made.index() != 0)
        qFatal("cannot create");
    for (const io::FileRecord& record : records)
        if (std::get<0>(made)->append(record.kind, record.bytes))
            qFatal("cannot append");
}

QString hintOf(const QJsonObject& reply) {
    return reply.value(str("hint")).toString();
}

} // namespace

class OldJournals : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;

    QString file(const char* name) const { return m_dir->path() + u'/' + str(name); }
    ProjectPath path(const char* name) const {
        return ProjectPath::of(file(name), QFileInfo::exists(file(name))
                                               ? ProjectPath::For::Existing
                                               : ProjectPath::For::New)
            .value();
    }
    static QString journalOf(const ProjectPath& path) {
        return JournalFolder::ofUser().file(path.key());
    }

    struct Started {
        std::unique_ptr<Peer> peer;
        QJsonObject loaded;
    };
    static Started start(const ProjectPath& path, Mode mode,
                         const QString& program = str(HOBEL_SLOW_HOST)) {
        HostFinder finder(Registry::open().value(), path, Role::Gui, mode, program,
                          test::patientTimes());
        Started started;
        bool hasFailed = false;
        connect(&finder, &HostFinder::found, &finder,
                [&] { started.peer = std::make_unique<Peer>(finder.take()); });
        connect(&finder, &HostFinder::failed, &finder, [&] { hasFailed = true; });
        finder.start();
        (void)QTest::qWaitFor([&] { return started.peer || hasFailed; }, test::kPatience);
        if (started.peer)
            started.loaded = started.peer->command(mode == Mode::New    ? "project.new"
                                                   : mode == Mode::Open ? "project.open"
                                                                        : "project.recover");
        return started;
    }
    static std::int64_t draw(Peer& peer) {
        return doneAt(peer.command(
            "draw.rectangle",
            obj({{"on", "l1"}, {"corner", QJsonArray{10, 10}}, {"size", QJsonArray{50, 30}}})));
    }
    static std::int64_t objects(Peer& peer) {
        const QJsonObject all = obj({{"objects", "all"}});
        return peer.command("query.list", all).value(str("value"))[str("total")].toInteger(-1);
    }
    static void kill(Started& started) {
        started.peer->process->kill();
        if (!started.peer->process->waitForFinished(20000))
            qFatal("It cannot be killed.");
        started.peer.reset();
    }
    // "state" of what is listed, or "state untitled".
    static QStringList listed() {
        const char* const names[] = {"unsaved",   "damaged",    "other_version",
                                     "no_folder", "other_file", "unreadable"};
        QStringList all;
        for (const host::UnsavedProject& each :
             host::unsavedProjects(JournalFolder::ofUser(), Registry::open().value()))
            all << str(names[std::size_t(each.state)]) +
                       (each.isUntitled ? str(" untitled") : QString());
        return all;
    }
    static QString codeOfFind(const ProjectPath& path) {
        const doc::Registry none;
        const auto found = Journal::find(JournalFolder::ofUser(), path, none);
        return !found ? found.error().code : found.value() ? str("found") : str("nothing");
    }

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        QVERIFY(QDir(m_dir->path()).mkdir(str("run")));
        QVERIFY(QFile::setPermissions(file("run"),
                                      QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        qputenv("XDG_RUNTIME_DIR", file("run").toUtf8());
        qputenv("XDG_STATE_HOME", file("state").toUtf8());
        qputenv("HOBEL_TEST_FILES", "1");
    }

    void formats_data() {
        QTest::addColumn<QCborValue>("format");
        QTest::addColumn<bool>("isRead");
        QTest::newRow("0") << QCborValue(0) << false;
        QTest::newRow("1") << QCborValue(1) << true;
        QTest::newRow("2") << QCborValue(2) << true;
        QTest::newRow("3") << QCborValue(3) << false;
        QTest::newRow("-1") << QCborValue(-1) << false;
        QTest::newRow("largest") << QCborValue(std::numeric_limits<qint64>::max()) << false;
        QTest::newRow("smallest") << QCborValue(std::numeric_limits<qint64>::min()) << false;
        QTest::newRow("1.5") << QCborValue(1.5) << false;
        QTest::newRow("words") << QCborValue(str("1")) << false;
        QTest::newRow("true") << QCborValue(true) << false;
        QTest::newRow("null") << QCborValue(nullptr) << false;
        QTest::newRow("none") << QCborValue(QCborValue::Invalid) << false;
    }
    // Saved once, never saved, and without a name.
    void formats() {
        QFETCH(QCborValue, format);
        QFETCH(bool, isRead);
        for (const char* which : {"saved", "never saved", "untitled"}) {
            const bool isUntitled = QByteArray(which) == "untitled";
            const ProjectPath where = isUntitled ? ProjectPath::untitled() : path("a.hbl");
            auto gui = start(where, Mode::New);
            QVERIFY(gui.peer && draw(*gui.peer) == 1);
            if (QByteArray(which) == "saved")
                QCOMPARE(doneAt(gui.peer->command("project.save")), 1);
            QCOMPARE(draw(*gui.peer), 2);
            kill(gui);
            const QString at = journalOf(where);
            setFormat(at, format);
            const QByteArray bytes = bytesOf(at);
            QCOMPARE(listed(), QStringList(str(isRead ? "unsaved" : "other_version") +
                                           str(isUntitled ? " untitled" : "")));
            gui = start(where, Mode::Recover);
            if (isRead) {
                QVERIFY2(gui.peer, which);
                QCOMPARE(doneAt(gui.loaded), 2);
                QCOMPARE(objects(*gui.peer), 2);
                QCOMPARE(codeOf(gui.peer->command("project.close", obj({{"discard", true}}))),
                         QString());
                QVERIFY(QTest::qWaitFor([&] { return !QFileInfo::exists(at); }, 20000));
            } else {
                QCOMPARE(gui.peer ? codeOf(gui.loaded) : str("no host"), str("other_version"));
                QCOMPARE(bytesOf(at), bytes);
                gui.peer.reset();
                QVERIFY(QTest::qWaitFor([&] { return !io::RecordFile::isInUse(at); }, 20000));
                QVERIFY(QFile::remove(at));
            }
            QFile::remove(file("a.hbl"));
        }
    }

    // Each byte of the beginning changed, and the file cut at each place.
    void damagedBeginning() {
        const ProjectPath where = ProjectPath::untitled();
        auto gui = start(where, Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1);
        kill(gui);
        const QString at = journalOf(where);
        setFormat(at, 1);
        const QByteArray whole = bytesOf(at);
        const qsizetype first = 64 + recordsOf(at).at(0).bytes.size();
        QVERIFY(first < whole.size());
        QCOMPARE(listed(), QStringList(str("unsaved untitled")));
        for (qsizetype i = 0; i < first; ++i) {
            for (const bool isCut : {false, true}) {
                QByteArray bytes = isCut ? whole.first(i) : whole;
                if (!isCut)
                    bytes[i] = char(bytes[i] ^ 0x5a);
                write(at, bytes);
                const QStringList all = listed();
                const QString found = codeOfFind(where);
                const QByteArray note = QByteArray::number(i) + (isCut ? " cut: " : " changed: ") +
                                        all.join(u',').toUtf8() + " / " + found.toUtf8();
                QVERIFY2(all.size() <= 1, note);
                // What is offered can be recovered, and what can be recovered is offered.
                QVERIFY2(all.startsWith(str("unsaved untitled")) == (found == u"found"), note);
                if (!isCut)
                    QVERIFY2(all.size() == 1, note); // never hidden
            }
        }
        write(at, whole);
        QCOMPARE(codeOfFind(where), str("found"));
    }

    // Work goes on in the journal of the version before, and ends in a crash again.
    void goesOnAfterwards() {
        auto gui = start(path("a.hbl"), Mode::New);
        QVERIFY(gui.peer && draw(*gui.peer) == 1 && draw(*gui.peer) == 2);
        QCOMPARE(doneAt(gui.peer->command("project.undo")), 3);
        const QJsonObject history = gui.peer->command("project.history");
        kill(gui);
        setFormat(journalOf(path("a.hbl")), 1);
        gui = start(path("a.hbl"), Mode::Recover);
        QVERIFY(gui.peer);
        QCOMPARE(gui.peer->command("project.history"), history);
        QCOMPARE(doneAt(gui.peer->command("project.redo")), 4);
        QCOMPARE(draw(*gui.peer), 5);
        kill(gui);
        qInfo() << "format"
                << QCborValue::fromCbor(recordsOf(journalOf(path("a.hbl"))).at(0).bytes)
                       .toMap()[str("format")];
        QCOMPARE(listed(), QStringList(str("unsaved")));
        gui = start(path("a.hbl"), Mode::Recover);
        QVERIFY(gui.peer);
        QCOMPARE(objects(*gui.peer), 3);
        QCOMPARE(doneAt(gui.peer->command("project.save")), 5);
    }

    void hintsOfNoHistory() {
        auto gui = start(path("a.hbl"), Mode::New);
        QVERIFY(gui.peer);
        for (const char* name : {"project.undo", "project.redo"}) {
            const QJsonObject refused = gui.peer->command(name);
            QCOMPARE(codeOf(refused), str("no_history"));
            QVERIFY(hintOf(refused).contains(str("hobel batch")));
        }
        QCOMPARE(draw(*gui.peer), 1);
        const QString redo = hintOf(gui.peer->command("project.redo"));
        QVERIFY(!redo.isEmpty() && !redo.contains(str("batch")));
        QCOMPARE(doneAt(gui.peer->command("project.undo")), 2);
        kill(gui);
        // Recovered with its steps, so the same as if it had stayed open.
        gui = start(path("a.hbl"), Mode::Recover);
        QVERIFY(gui.peer);
        const QJsonObject refused = gui.peer->command("project.undo");
        QCOMPARE(codeOf(refused), str("no_history"));
        QVERIFY(!hintOf(refused).isEmpty() && !hintOf(refused).contains(str("batch")));
        QCOMPARE(doneAt(gui.peer->command("project.redo")), 3);
    }

    // With a journal that another version of the program really wrote: HOBEL_OLD_PROGRAM=.../hobel
    void ofARealOldProgram() {
        const QString old = qEnvironmentVariable("HOBEL_OLD_PROGRAM");
        if (old.isEmpty())
            QSKIP("HOBEL_OLD_PROGRAM names no program of a version before.");
        for (const bool isUntitled : {false, true}) {
            const ProjectPath where = isUntitled ? ProjectPath::untitled() : path("a.hbl");
            auto gui = start(where, Mode::New, old);
            QVERIFY(gui.peer && draw(*gui.peer) == 1 && draw(*gui.peer) == 2);
            QCOMPARE(doneAt(gui.peer->command("project.undo")), 3);
            const QJsonObject history = gui.peer->command("project.history");
            kill(gui);
            qInfo() << "format"
                    << QCborValue::fromCbor(recordsOf(journalOf(where)).at(0).bytes)
                           .toMap()[str("format")];
            QCOMPARE(listed(), QStringList(str(isUntitled ? "unsaved untitled" : "unsaved")));
            gui = start(where, Mode::Recover);
            QVERIFY(gui.peer);
            QCOMPARE(gui.peer->command("project.history"), history);
            QCOMPARE(objects(*gui.peer), 1);
            // Once something is added, the old program must leave it alone instead of taking it
            // for damaged.
            QVERIFY(draw(*gui.peer) > 0);
            const QJsonObject longer = gui.peer->command("project.history");
            kill(gui);
            const auto all = recordsOf(journalOf(where));
            {
                auto older = start(where, Mode::Recover, old);
                QCOMPARE(older.peer ? codeOf(older.loaded) : str("no host"), str("other_version"));
                kill(older);
            }
            QCOMPARE(recordsOf(journalOf(where)).size(), all.size());
            gui = start(where, Mode::Recover);
            QVERIFY(gui.peer);
            QCOMPARE(gui.peer->command("project.history"), longer);
            QCOMPARE(objects(*gui.peer), 2);
            QCOMPARE(codeOf(gui.peer->command("project.close", obj({{"discard", true}}))),
                     QString());
            QVERIFY(QTest::qWaitFor([&] { return !QFileInfo::exists(journalOf(where)); }, 20000));
        }
    }
};

HOBEL_TEST_MAIN(OldJournals)
#include "review_old_journals.moc"
