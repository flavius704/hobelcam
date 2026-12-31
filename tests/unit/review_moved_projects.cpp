// SPDX-License-Identifier: EUPL-1.2
// Reviewer's checks of what Reopen shows if a host has died at the end of a save-as: when the host
// that is to bring it back dies too, and when an earlier save-as has left such a trace as well.
#include "hobel/journal.h"
#include "proto/registry.h"
#include "shell/main_window.h"
#include "shell/project_client.h"
#include "shell/project_tab.h"
#include "support/peer.h"
#include "support/process_control.h"
#include "support/widget_test_main.h"

#include <QAbstractButton>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <memory>
#include <optional>

using namespace hobel;
using namespace hobel::shell;
using hobel::proto::Mode;
using hobel::proto::ProjectPath;
using hobel::test::obj;
using hobel::test::Process;
using hobel::test::str;

namespace {

using State = ProjectClient::State;

template <typename Condition> bool until(Condition condition, int ms = 20000) {
    return QTest::qWaitFor(condition, ms);
}

int objectsIn(const ProjectClient& client) {
    int n = 0;
    if (client.view())
        for (const auto& sheet : client.view()->sheets)
            for (const auto& layer : sheet.layers)
                n += int(layer.drawables.size());
    return n;
}

} // namespace

class MovedProjectsReview : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;

    QString file(const QString& name) const { return m_dir->path() + u'/' + name; }
    static Hosts hosts(const char* program) {
        return {
            proto::Registry::open().value(), str(program), {.find = hobel::test::patientTimes()}};
    }
    static bool isShown(const ProjectTab* tab) {
        return tab->client().state() == State::Ready && tab->client().view() != nullptr;
    }
    // The code if it was refused, "gone" if the host died.
    static QString run(const ProjectTab* tab, const char* name, const QJsonObject& args) {
        auto& client = const_cast<ProjectClient&>(tab->client());
        std::optional<QString> code;
        client.command(str(name), args, [&code](const ProjectClient::Outcome& outcome) {
            const auto* error = std::get_if<proto::RpcError>(&outcome);
            code = error ? error->code() : QString();
        });
        (void)until([&] { return code.has_value() || client.state() == State::Ended; });
        return code.value_or(str("gone"));
    }
    static bool draw(const ProjectTab* tab) {
        const int before = objectsIn(tab->client());
        return run(tab, "draw.rectangle",
                   obj({{"on", str("l1")},
                        {"corner", QJsonArray{before * 60, 10}},
                        {"size", QJsonArray{50, 30}}}))
                   .isEmpty() &&
               until([&] { return objectsIn(tab->client()) == before + 1; });
    }
    static QString saveAs(const ProjectTab* tab, const QString& path) {
        return run(tab, "project.save-as", obj({{"path", path}}));
    }
    static bool press(const ProjectTab* tab, const char* title) {
        for (QAbstractButton* button : tab->findChildren<QAbstractButton*>())
            if (button->isVisible() && button->text().remove(u'&') == str(title)) {
                button->click();
                return true;
            }
        return false;
    }
    static bool hasStopped(const ProjectTab* tab) {
        return until([&] {
            return tab->findChild<QLabel*>(str("message"))->text() ==
                   u"This project stopped working.";
        });
    }
    static bool killHost(const QString& path) {
        const auto known = ProjectPath::of(path, ProjectPath::For::Existing);
        const auto entry = proto::Registry::open().value().find(known.value());
        return entry && entry.value() && Process(entry.value()->pid).kill();
    }
    // As if the clock had been set back before it was written. True also if there is no such data.
    static bool makeOlder(const QString& path) {
        const auto known = ProjectPath::of(path, ProjectPath::For::Existing);
        if (!known)
            return true;
        QFile journal(hobel::host::JournalFolder::ofUser().file(known.value().key()));
        return !journal.exists() || (journal.open(QFile::ReadWrite) &&
                                     journal.setFileTime(QDateTime::currentDateTime().addDays(-1),
                                                         QFileDevice::FileModificationTime));
    }
    static int linesOf(const QString& path) {
        QFile log(path);
        return log.open(QFile::ReadOnly) ? int(log.readAll().count('\n')) : 0;
    }

private slots:
    void cleanup() {
        for (const char* name : {"HOBEL_DIE_AT", "HOBEL_DIE_LOG", "HOBEL_TEST_FILES"})
            qunsetenv(name);
    }

    // One function each, so that the parts of this test can share them. Every one of them tries all
    // the places at which a host can die.
    void reopensAfterOneCrash() { reopens(false, false, false); }
    void reopensWhenTheNextHostDiesToo() { reopens(true, false, false); }
    void reopensBesideAnOlderSaveAs() { reopens(false, true, false); }
    void reopensBesideAnOlderSaveAsWithANewerTime() { reopens(false, true, true); }
    void reopensBesideANewerTimeWhenTheNextHostDiesToo() { reopens(true, true, true); }

private:
    void reopens([[maybe_unused]] bool again, [[maybe_unused]] bool isOlderAround,
                 [[maybe_unused]] bool isClockWrong) {
#ifndef HOBEL_DYING_HOST
        QSKIP("Only on Linux.");
#else
        qputenv("HOBEL_TEST_FILES", "1");
        QStringList wrong;
        int followed = 0;
        int first = 1;
        int last = 0;
        for (int point = 0; point <= last; point = std::max(point + 1, first)) {
            m_dir = std::make_unique<QTemporaryDir>();
            const QString a = file(str("a.hbl"));
            // Several, so that some of their recovery data has a name before that of the last.
            if (isOlderAround)
                for (int i = 0; i < 4; ++i) {
                    MainWindow window(hosts(HOBEL_PROGRAM));
                    window.show();
                    i == 0 ? window.newProject({600, 400}) : window.openProject(a);
                    ProjectTab* tab = window.project(0);
                    QVERIFY(until([&] { return isShown(tab); }));
                    if (i == 0)
                        QVERIFY(draw(tab) && saveAs(tab, a).isEmpty());
                    const QString old = file(str("old%1.hbl").arg(i));
                    QCOMPARE(saveAs(tab, old), QString());
                    QVERIFY(killHost(old) && hasStopped(tab));
                }
            const QString log = file(str("calls"));
            qputenv("HOBEL_DIE_AT", QByteArray::number(point));
            if (point == 0)
                qputenv("HOBEL_DIE_LOG", QFile::encodeName(log));
            const auto off = qScopeGuard([] {
                qunsetenv("HOBEL_DIE_AT");
                qunsetenv("HOBEL_DIE_LOG");
            });
            MainWindow window(hosts(HOBEL_DYING_HOST));
            window.show();
            isOlderAround ? window.openProject(a) : window.newProject({600, 400});
            ProjectTab* tab = window.project(0);
            (void)until([&] { return isShown(tab) || tab->client().state() == State::Ended; });
            const bool isReady = isShown(tab) &&
                                 (isOlderAround || (draw(tab) && saveAs(tab, a).isEmpty())) &&
                                 draw(tab) && draw(tab);
            if (point == 0)
                first = std::max(1, linesOf(log) - 3);
            if (!isReady)
                continue;
            const int shown = objectsIn(tab->client());
            const QString code = saveAs(tab, file(str("b.hbl")));
            qunsetenv("HOBEL_DIE_AT");
            qunsetenv("HOBEL_DIE_LOG");
            if (code != u"gone") {
                if (point == 0)
                    last = linesOf(log) + 4;
                (void)killHost(tab->client().path());
                continue;
            }
            const QString where = str("died at %1: ").arg(point);
            QVERIFY(hasStopped(tab));
            if (isClockWrong)
                QVERIFY(makeOlder(file(str("b.hbl"))));
            // Then the host has still told of the new name, and there is nothing to add to that.
            const bool isKnown = tab->client().shownPath().endsWith(u"/b.hbl");
            QVERIFY(press(tab, "Reopen"));
            if (again) {
                // As soon as it is found, which is before it has said anything.
                QVERIFY(until([&] { return tab->client().state() != State::Finding; }));
                if (tab->client().state() != State::Loading ||
                    !killHost(tab->client().path().isEmpty() ? a : tab->client().path())) {
                    wrong << where + str("the second host is not caught");
                    continue;
                }
                QVERIFY2(hasStopped(tab),
                         qPrintable(tab->findChild<QLabel*>(str("message"))->text()));
                QVERIFY(press(tab, "Reopen"));
            }
            (void)until([&] {
                return isShown(tab) || (tab->client().state() == State::Ended &&
                                        tab->client().end() == ProjectClient::End::Crashed);
            });
            const QString path = tab->client().shownPath();
            const bool isNew = path.endsWith(u"/b.hbl");
            followed += isNew;
            const auto labels = tab->findChildren<QLabel*>();
            const bool isTold = std::ranges::any_of(labels, [](const QLabel* label) {
                return label->isVisible() && label->text().contains(str("was saved as b before"));
            });
            if (isNew && !again && isTold == isKnown)
                wrong << where + (isTold ? str("told what was known")
                                         : str("not a word about the other file"));
            if (objectsIn(tab->client()) != shown)
                wrong << where + str("%1 of %2 objects, in %3")
                                     .arg(objectsIn(tab->client()))
                                     .arg(shown)
                                     .arg(path.section(u'/', -1));
            (void)killHost(tab->client().path());
        }
        qInfo("points %d to %d, %d found under the new name", first, last, followed);
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u'\n')));
        QVERIFY(followed > 0);
#endif
    }

private slots:
    // The disk with the new file is taken out before Reopen. Where the changes went is said then,
    // and neither the old file without them nor an older copy is shown in their place.
    void reopensWithoutTheOtherFile_data() {
        QTest::addColumn<bool>("isLinked");
        QTest::newRow("a folder") << false;
        QTest::newRow("a folder behind a link") << true;
    }
    void reopensWithoutTheOtherFile() {
#ifndef HOBEL_DYING_HOST
        QSKIP("Only on Linux.");
#else
        QFETCH(const bool, isLinked);
        qputenv("HOBEL_TEST_FILES", "1");
        QStringList wrong;
        QStringList went;
        int first = 1;
        int last = 0;
        for (int point = 0; point <= last; point = std::max(point + 1, first)) {
            m_dir = std::make_unique<QTemporaryDir>();
            const QString a = file(str("a.hbl"));
            QVERIFY(QDir().mkdir(file(str("disk"))));
            QVERIFY(QFile::link(file(str("disk")), file(str("link"))));
            const QString b = file(isLinked ? str("link/b.hbl") : str("disk/b.hbl"));
            {
                MainWindow window(hosts(HOBEL_PROGRAM));
                window.show();
                window.newProject({600, 400});
                ProjectTab* tab = window.project(0);
                QVERIFY(until([&] { return isShown(tab); }));
                QVERIFY(draw(tab) && saveAs(tab, a).isEmpty());
                const QString old = file(str("old.hbl"));
                QVERIFY(draw(tab) && saveAs(tab, old).isEmpty());
                QVERIFY(killHost(old) && hasStopped(tab));
            }
            const QString log = file(str("calls"));
            qputenv("HOBEL_DIE_AT", QByteArray::number(point));
            if (point == 0)
                qputenv("HOBEL_DIE_LOG", QFile::encodeName(log));
            const auto off = qScopeGuard([] {
                qunsetenv("HOBEL_DIE_AT");
                qunsetenv("HOBEL_DIE_LOG");
            });
            MainWindow window(hosts(HOBEL_DYING_HOST));
            window.show();
            window.openProject(a);
            ProjectTab* tab = window.project(0);
            (void)until([&] { return isShown(tab) || tab->client().state() == State::Ended; });
            const bool isReady = isShown(tab) && draw(tab);
            if (point == 0)
                first = std::max(1, linesOf(log) - 1);
            if (!isReady)
                continue;
            const int shown = objectsIn(tab->client());
            const QString code = saveAs(tab, b);
            qunsetenv("HOBEL_DIE_AT");
            qunsetenv("HOBEL_DIE_LOG");
            if (code != u"gone") {
                if (point == 0)
                    last = linesOf(log) + 2;
                (void)killHost(tab->client().path());
                continue;
            }
            QVERIFY(hasStopped(tab));
            if (QFileInfo::exists(b))
                QVERIFY(QFile::rename(b, file(str("elsewhere"))));
            QVERIFY(press(tab, "Reopen"));
            const auto* message = tab->findChild<QLabel*>(str("message"));
            QVERIFY(until([&] {
                return isShown(tab) ||
                       (tab->client().state() == State::Ended &&
                        tab->client().end() == ProjectClient::End::Failed && message->isVisible() &&
                        message->text().contains(str("could not be recovered")));
            }));
            if (!isShown(tab)) {
                went << str("%1:said").arg(point);
                if (const auto labels = tab->findChildren<QLabel*>();
                    std::ranges::none_of(labels, [](const QLabel* label) {
                        return label->isVisible() && label->text().contains(str("b.hbl"));
                    })) {
                    QStringList texts;
                    for (const QLabel* label : labels)
                        if (label->isVisible())
                            texts << label->text();
                    wrong << str("died at %1: the new file is not named: %2")
                                 .arg(point)
                                 .arg(texts.join(u'|'));
                }
                continue;
            }
            const QString name = tab->client().shownPath().section(u'/', -1);
            went << str("%1:%2").arg(point).arg(name);
            if (name != u"a.hbl" || objectsIn(tab->client()) != shown)
                wrong << str("died at %1: %2 of %3 objects, in %4")
                             .arg(point)
                             .arg(objectsIn(tab->client()))
                             .arg(shown)
                             .arg(name);
            (void)killHost(tab->client().path());
        }
        qInfo("points %d to %d, %s", first, last, qPrintable(went.join(u' ')));
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u'\n')));
        QVERIFY(went.join(u' ').contains(u":said"));
#endif
    }

    // A project that nobody has changed since it was opened has no recovery data. If the host dies
    // before the new file is there, nothing has moved, and what an earlier crash has left of the
    // same project is about another day.
    void reopensWithoutChanges_data() {
        QTest::addColumn<bool>("isOlderAround");
        QTest::newRow("no older save-as") << false;
        QTest::newRow("an older save-as") << true;
    }
    void reopensWithoutChanges() {
#ifndef HOBEL_DYING_HOST
        QSKIP("Only on Linux.");
#else
        QFETCH(const bool, isOlderAround);
        qputenv("HOBEL_TEST_FILES", "1");
        QStringList wrong;
        QStringList went;
        int first = 1;
        int last = 0;
        for (int point = 0; point <= last; point = std::max(point + 1, first)) {
            m_dir = std::make_unique<QTemporaryDir>();
            const QString a = file(str("a.hbl"));
            for (int i = 0; i < 2; ++i) {
                MainWindow window(hosts(HOBEL_PROGRAM));
                window.show();
                i == 0 ? window.newProject({600, 400}) : window.openProject(a);
                ProjectTab* tab = window.project(0);
                QVERIFY(until([&] { return isShown(tab); }));
                if (i == 0) {
                    QVERIFY(draw(tab) && saveAs(tab, a).isEmpty());
                    QVERIFY(killHost(a) && hasStopped(tab));
                } else if (isOlderAround) {
                    const QString old = file(str("old.hbl"));
                    QVERIFY(draw(tab));
                    QCOMPARE(saveAs(tab, old), QString());
                    QVERIFY(killHost(old) && hasStopped(tab));
                    const auto known = ProjectPath::of(a, ProjectPath::For::Existing);
                    QVERIFY(known);
                    QCOMPARE(hobel::host::Journal::movedFrom(hobel::host::JournalFolder::ofUser(),
                                                             known.value())
                                 .size(),
                             1);
                }
            }
            const QString log = file(str("calls"));
            qputenv("HOBEL_DIE_AT", QByteArray::number(point));
            if (point == 0)
                qputenv("HOBEL_DIE_LOG", QFile::encodeName(log));
            const auto off = qScopeGuard([] {
                qunsetenv("HOBEL_DIE_AT");
                qunsetenv("HOBEL_DIE_LOG");
            });
            MainWindow window(hosts(HOBEL_DYING_HOST));
            window.show();
            window.openProject(a);
            ProjectTab* tab = window.project(0);
            (void)until([&] { return isShown(tab) || tab->client().state() == State::Ended; });
            if (point == 0)
                first = std::max(1, linesOf(log) - 1);
            if (!isShown(tab))
                continue;
            const QString code = saveAs(tab, file(str("b.hbl")));
            qunsetenv("HOBEL_DIE_AT");
            qunsetenv("HOBEL_DIE_LOG");
            if (code != u"gone") {
                if (point == 0)
                    last = linesOf(log) + 2;
                (void)killHost(tab->client().path());
                continue;
            }
            QVERIFY(hasStopped(tab));
            const bool isWritten = QFileInfo::exists(file(str("b.hbl")));
            QVERIFY(press(tab, "Reopen"));
            // It first ends once more, as there is nothing to recover.
            (void)until([&] { return isShown(tab); }, 8000);
            const QString name = tab->client().shownPath().section(u'/', -1);
            went << str("%1%2:%3").arg(point).arg(isWritten ? str("+") : QString(), name);
            if (!isShown(tab))
                wrong << str("died at %1: not open again, %2")
                             .arg(point)
                             .arg(tab->findChild<QLabel*>(str("message"))->text());
            else if (name != u"b.hbl" && name != u"a.hbl") // the same is in both
                wrong << str("died at %1: %2 is shown").arg(point).arg(name);
            (void)killHost(tab->client().path());
        }
        qInfo("points %d to %d, %s", first, last, qPrintable(went.join(u' ')));
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u'\n')));
        QVERIFY(!went.isEmpty());
#endif
    }
};

HOBEL_WIDGET_TEST_MAIN(MovedProjectsReview)
#include "review_moved_projects.moc"
