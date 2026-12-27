// SPDX-License-Identifier: EUPL-1.2
// The reviewer's own tests of what the window does with the selection, the lists of sheets and
// layers, imports and exports, while the host is slow or another program works on the same project.
#include "proto/registry.h"
#include "shell/canvas.h"
#include "shell/check_panel.h"
#include "shell/import_dialog.h"
#include "shell/main_window.h"
#include "shell/path_panel.h"
#include "shell/project_client.h"
#include "support/peer.h"
#include "support/widget_test_main.h"

#include <QAbstractButton>
#include <QAction>
#include <QCursor>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QScopeGuard>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>

#include <signal.h>

#include <memory>
#include <random>

using namespace hobel;
using namespace hobel::shell;
using hobel::proto::Mode;
using hobel::proto::ProjectPath;
using hobel::test::doneAt;
using hobel::test::obj;
using hobel::test::Peer;
using hobel::test::str;
using hobel::test::textsOf;

namespace {

using State = ProjectClient::State;

constexpr auto kAll = QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner;
constexpr int kLong = 20000;

template <typename Condition> bool until(Condition condition) {
    return QTest::qWaitFor(condition, kLong);
}

std::size_t objectsIn(const ProjectClient& client) {
    std::size_t n = 0;
    if (client.view())
        for (const auto& sheet : client.view()->sheets)
            for (const auto& layer : sheet.layers)
                n += layer.drawables.size();
    return n;
}

} // namespace

class ReviewWindowOlder : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;

    QString file(const char* name) const { return m_dir->path() + u'/' + str(name); }
    static QString run(ProjectClient& client, const char* name, const QJsonObject& args = {}) {
        std::optional<QString> code;
        client.command(str(name), args, [&](const ProjectClient::Outcome& outcome) {
            const auto* error = std::get_if<proto::RpcError>(&outcome);
            code = error ? error->code() : QString();
        });
        return until([&] { return code.has_value(); }) ? *code : str("no reply");
    }
    static bool draw(MainWindow& window, int index, double x = 10) {
        auto& c = const_cast<ProjectClient&>(window.project(index)->client());
        const std::size_t before = objectsIn(c);
        return run(c, "draw.rectangle",
                   obj({{"on", str("l1")},
                        {"corner", QJsonArray{x, 10}},
                        {"size", QJsonArray{50, 30}}}))
                   .isEmpty() &&
               until([&] { return objectsIn(c) == before + 1; });
    }
    static Hosts hosts(ClientTimes times = {}) {
        return {proto::Registry::open().value(), str(HOBEL_PROGRAM), times};
    }
    static qint64 pidOf(const QString& shared) {
        const auto path = ProjectPath::readUntitled(shared);
        const auto known =
            path ? *path : ProjectPath::of(shared, ProjectPath::For::Existing).value();
        return proto::Registry::open().value().find(known).value()->pid;
    }
    static std::unique_ptr<Peer> join(const ProjectPath& path, const QString& program = {}) {
        proto::HostFinder finder(proto::Registry::open().value(), path, proto::Role::Mcp,
                                 Mode::Open, program);
        std::unique_ptr<Peer> peer;
        connect(&finder, &proto::HostFinder::found, &finder,
                [&] { peer = std::make_unique<Peer>(finder.take()); });
        finder.start();
        (void)until([&] { return peer != nullptr; });
        return peer;
    }
    static bool shows(const MainWindow& window, int index) {
        return until([&] { return window.project(index)->client().view() != nullptr; });
    }
    static QAction* action(const MainWindow& window, const char* title) {
        const auto plain = [](QString text) { return text.section(u'\t', 0, 0).remove(u'&'); };
        // "Join > With a Line" is the one in that menu.
        const QStringList path = str(title).split(str(" > "));
        for (QAction* a : window.findChildren<QAction*>())
            if (plain(a->text()) == path.last() &&
                (path.size() == 1 ||
                 std::ranges::any_of(window.findChildren<QMenu*>(), [&](const QMenu* menu) {
                     return plain(menu->title()) == path.first() && menu->actions().contains(a);
                 })))
                return a;
        qFatal("There is no %s", title);
    }
    static QMessageBox* question(const MainWindow& window) {
        QMessageBox* found = nullptr;
        (void)until([&] {
            const auto boxes = window.findChildren<QMessageBox*>();
            for (QMessageBox* box : boxes)
                if (box->isVisible())
                    found = box;
            return found != nullptr;
        });
        return found;
    }
    static bool press(QWidget* in, const char* title) {
        if (!in)
            return false;
        const auto buttons = in->findChildren<QAbstractButton*>();
        for (QAbstractButton* button : buttons)
            if (button->text().remove(u'&') == str(title)) {
                button->click();
                return true;
            }
        return false;
    }
    static bool chooseFile(const MainWindow& window, const QString& path) {
        QFileDialog* dialog = nullptr;
        (void)until([&] {
            dialog = window.findChild<QFileDialog*>();
            return dialog && dialog->isVisible();
        });
        if (!dialog)
            return false;
        // A name with the cursor in it is left as it is.
        if (QWidget* name = dialog->focusWidget())
            name->clearFocus();
        dialog->selectFile(path);
        QMetaObject::invokeMethod(dialog, "accept");
        return until([&] { return !window.findChild<QFileDialog*>(); });
    }
    static bool killHost(ProjectTab* tab) {
        const auto pid = static_cast<pid_t>(pidOf(tab->client().path()));
        return ::kill(pid, SIGKILL) == 0 &&
               until([&] { return tab->client().state() == State::Ended; }) && until([&] {
                   return tab->findChild<QLabel*>(str("message"))->text() ==
                          str("This project stopped working.");
               });
    }
    static std::optional<geom::Vec2> placeOf(const proto::ViewPtr& view, const char* id) {
        const proto::Drawable* one = objectIn(view, id);
        if (!one)
            return std::nullopt;
        geom::Bounds bounds;
        for (const geom::Contour& contour : one->contours)
            for (const geom::Segment& segment : contour.segments())
                bounds.include(segment.bounds());
        return bounds.min;
    }
    static const proto::Drawable* objectIn(const proto::ViewPtr& view, const char* id) {
        for (const auto& sheet : view->sheets)
            for (const auto& layer : sheet.layers)
                for (const auto& one : layer.drawables)
                    if (one->id == str(id))
                        return one.get();
        return nullptr;
    }
    struct Workshop {
        MainWindow window{hosts()};
        std::unique_ptr<Peer> agent;
        QStringList messages;

        explicit Workshop(int rectangles) {
            window.resize(1200, 800);
            window.show();
            window.newProject({600, 400});
            if (!shows(window, 0))
                qFatal("No project");
            for (int i = 0; i < rectangles; ++i) // v1 from (10, 10), v2 from (110, 10), ...
                if (!draw(window, 0, 10 + 100 * i))
                    qFatal("No rectangle");
            connect(window.project(0), &ProjectTab::said, &window,
                    [this](const QString& message) { messages << message; });
            agent = join(*ProjectPath::readUntitled(project().path()));
        }
        ProjectClient& project() { return const_cast<ProjectClient&>(window.project(0)->client()); }
        Canvas& canvas() { return window.project(0)->canvas(); }
        QPoint at(geom::Vec2 point) { return canvas().camera().toCanvas(point).toPoint(); }
        void press(geom::Vec2 point, Qt::KeyboardModifiers keys = {}) {
            QTest::mousePress(&canvas(), Qt::LeftButton, keys, at(point));
        }
        void go(geom::Vec2 point) {
            // Nothing is sent if the cursor is there already, as the test before may have left it.
            if (QCursor::pos() == canvas().mapToGlobal(at(point)))
                QTest::mouseMove(&canvas(), at(point) + QPoint(1, 0));
            QTest::mouseMove(&canvas(), at(point));
        }
        void release(geom::Vec2 point) {
            QTest::mouseRelease(&canvas(), Qt::LeftButton, {}, at(point));
        }
        void click(geom::Vec2 point, Qt::KeyboardModifiers keys = {}) {
            press(point, keys);
            release(point);
        }
        void key(Qt::Key which, Qt::KeyboardModifiers keys = {}) {
            QTest::keyClick(&canvas(), which, keys);
        }
        QStringList selected() {
            const IdSet& ids = canvas().selection();
            QStringList all(ids.begin(), ids.end());
            all.sort();
            return all;
        }
        // The host's.
        QStringList known() {
            return textsOf(agent->command("selection.get").value(str("value"))[str("ids")]);
        }
        // By the other program, before the window can read of it.
        bool isDoneUnseen(const char* name, const QJsonObject& args) {
            const std::int64_t id = agent->sendCommand(name, args);
            for (agent->pump(); !agent->replies.contains(id); agent->pump())
                if (!agent->socket().waitForReadyRead(kLong))
                    return false;
            return doneAt(Peer::content(agent->replies.at(id))) > 0;
        }
        // Once everything has been answered.
        bool settles() {
            const auto done = std::make_shared<bool>(false);
            project().command(str("project.info"), {}, [done](const auto&) { *done = true; });
            return until([&] {
                       agent->pump();
                       return *done;
                   }) &&
                   until([&] {
                       agent->pump();
                       return project().view()->revision == project().seen();
                   });
        }
    };
    struct Lists {
        Workshop& shop;

        QTreeWidget& list(const char* name) const {
            return *shop.window.project(0)->findChild<QTreeWidget*>(str(name));
        }
        QStringList names(const char* which) const {
            QStringList all;
            for (int row = 0; row < list(which).topLevelItemCount(); ++row)
                all << list(which).topLevelItem(row)->text(0);
            return all;
        }
        bool become(const char* which, const QStringList& wanted) const {
            const bool are = until([&] {
                shop.agent->pump();
                return names(which) == wanted;
            });
            if (!are)
                qWarning() << which << names(which);
            return are;
        }
        void choose(const char* which, int row) const {
            list(which).setCurrentItem(list(which).topLevelItem(row));
        }
        void type(const char* which, const char* name, bool isDone = true) const {
            QLineEdit* editor = list(which).findChild<QLineEdit*>();
            QVERIFY(editor);
            QTest::keyClicks(editor, str(name));
            if (!isDone)
                return;
            QTest::keyClick(editor, Qt::Key_Return);
            QVERIFY(until([&] { return !list(which).findChild<QLineEdit*>(); }));
        }
        std::vector<proto::ViewSheet> sheets() const { return shop.project().view()->sheets; }
    };

    // Until resumed the host answers nothing, as when it is busy with something long.
    struct Hold {
        pid_t pid;
        explicit Hold(Workshop& shop) : pid(static_cast<pid_t>(pidOf(shop.project().path()))) {
            if (::kill(pid, SIGSTOP) != 0)
                qFatal("not held");
        }
        Hold(const Hold&) = delete;
        Hold& operator=(const Hold&) = delete;
        ~Hold() { ::kill(pid, SIGCONT); }
    };
    void write(const char* name, const QByteArray& bytes) const {
        QFile out(file(name));
        if (!out.open(QFile::WriteOnly) || out.write(bytes) != bytes.size())
            qFatal("%s was not written", name);
    }
    QByteArray contentOf(const char* name) const {
        QFile in(file(name));
        return in.open(QFile::ReadOnly) ? in.readAll() : QByteArray();
    }
    static QByteArray smallDxf() {
        return "0\nSECTION\n2\nHEADER\n9\n$INSUNITS\n70\n4\n0\nENDSEC\n0\nSECTION\n2\n"
               "ENTITIES\n0\nLINE\n8\nPanel\n10\n0\n20\n0\n11\n10\n21\n4\n0\nENDSEC\n0\nEOF\n";
    }
    static QPushButton* importButton(const ImportDialog& dialog) {
        for (QPushButton* one : dialog.findChildren<QPushButton*>())
            if (one->text().remove(u'&') == str("Import"))
                return one;
        return nullptr;
    }

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        QVERIFY(QDir(m_dir->path()).mkdir(str("run")));
        QVERIFY(QFile::setPermissions(file("run"), kAll));
        qputenv("XDG_RUNTIME_DIR", file("run").toUtf8());
    }

    // Two things that both have to be asked about, answered by the host one after the other.
    void bothAreAsked() {
        write("a.svg", "mine");
        write("b.svg", "mine too");
        Workshop shop(1);
        {
            const Hold hold(shop);
            for (const char* name : {"a.svg", "b.svg"}) {
                action(shop.window, "Export Sheet...")->trigger();
                QVERIFY(chooseFile(shop.window, file(name)));
            }
        }
        QStringList asked;
        for (int i = 0; i < 2; ++i) {
            QTest::qWait(500);
            QMessageBox* box = question(shop.window);
            if (!box)
                break;
            asked << box->text();
            QVERIFY(ReviewWindowOlder::press(box, "Overwrite"));
        }
        QVERIFY(shop.settles());
        QTest::qWait(300);
        QVERIFY(contentOf("b.svg").contains("<svg"));
        QVERIFY2(contentOf("a.svg").contains("<svg"), "nobody was asked about the first");
    }

    // Alt+Down twice is two places, also before the answer to the first.
    void movesTwoPlaces() {
        Workshop shop(1);
        for (const char* name : {"B", "C"}) {
            (void)shop.agent->command("sheet.add", obj({{"name", name}}));
            (void)shop.agent->command("layer.add", obj({{"sheet", "s1"}, {"name", name}}));
        }
        const Lists lists{shop};
        QVERIFY(until([&] {
            return lists.names("sheets").size() == 3 && lists.names("layers").size() == 3;
        }));
        QVERIFY(shop.settles());
        const QStringList sheets = lists.names("sheets");
        const QStringList layers = lists.names("layers");
        lists.choose("layers", 0);
        lists.choose("sheets", 0);
        {
            const Hold hold(shop);
            for (const char* which : {"sheets", "layers"})
                for (int i = 0; i < 2; ++i)
                    QTest::keyClick(&lists.list(which), Qt::Key_Down, Qt::AltModifier);
        }
        QVERIFY(shop.settles());
        QCOMPARE(lists.names("sheets").value(2), sheets[0]);
        QCOMPARE(lists.names("layers").value(2), layers[0]);
    }

    // One after the other on the same layer, all before the first answer.
    void ticksInAHurry() {
        Workshop shop(1);
        const Lists lists{shop};
        auto* row = lists.list("layers").topLevelItem(0);
        lists.choose("layers", 0);
        {
            const Hold hold(shop);
            row->setCheckState(3, Qt::Unchecked);
            row->setCheckState(4, Qt::Checked);
            action(shop.window, "Rename Layer")->trigger();
            lists.type("layers", "Kerf");
            row->setCheckState(3, Qt::Checked);
        }
        QVERIFY(shop.settles());
        const auto layer = lists.sheets().front().layers[0];
        QCOMPARE(shop.messages, QStringList());
        QVERIFY(layer.visible);
        QVERIFY(layer.locked);
        QCOMPARE(layer.name, str("Kerf"));
        for (int i = 0; i < 4; ++i)
            action(shop.window, "Undo")->trigger();
        QVERIFY(shop.settles());
        const auto before = lists.sheets().front().layers[0];
        QVERIFY(before.visible && !before.locked && before.name != str("Kerf"));
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
    }

    // A name is being typed for a layer that somebody else removes.
    void layerGoesWhileItIsNamed() {
        Workshop shop(1);
        const Lists lists{shop};
        const QString id =
            shop.agent->command("layer.add", obj({{"sheet", "s1"}, {"name", "Upper"}}))
                .value(str("value"))[str("id")]
                .toString();
        QVERIFY(until([&] { return lists.names("layers").size() == 2; }));
        lists.choose("layers", 0);
        action(shop.window, "Rename Layer")->trigger();
        lists.type("layers", "Mine", false);
        QVERIFY(doneAt(shop.agent->command("layer.remove", obj({{"id", id}}))) > 0);
        QVERIFY(until([&] { return lists.names("layers").size() == 1; }));
        QVERIFY(shop.settles());
        QVERIFY(!lists.list("layers").findChild<QLineEdit*>());
        action(shop.window, "Rename Layer")->trigger();
        lists.type("layers", "Kerf");
        QVERIFY(shop.settles());
        QCOMPARE(lists.names("layers"), QStringList{str("Kerf")});
    }

    // While the mouse has it, another program takes it away in one way or another.
    void takenDuringADrag_data() {
        QTest::addColumn<QString>("how");
        for (const char* how :
             {"delete", "move", "lock", "hide", "layer", "sheet", "undo", "own undo"})
            QTest::newRow(how) << str(how);
    }
    void takenDuringADrag() {
        QFETCH(const QString, how);
        Workshop shop(1);
        const QString sheet =
            shop.agent->command("sheet.add").value(str("value"))[str("id")].toString();
        const QString layer = shop.agent->command("layer.add", obj({{"sheet", "s1"}}))
                                  .value(str("value"))[str("id")]
                                  .toString();
        QVERIFY(draw(shop.window, 0, 110));
        QVERIFY(shop.settles());
        shop.click({110, 25});
        QCOMPARE(shop.selected().size(), 1);
        const QString id = shop.selected().front();
        shop.press({110, 25});
        shop.go({120, 60});
        shop.go({150, 100});
        QJsonObject done{{str("revision"), 1}};
        if (how == str("delete"))
            done = shop.agent->command("arrange.delete", obj({{"objects", id}}));
        else if (how == str("move"))
            done = shop.agent->command("transform.move",
                                       obj({{"objects", id}, {"by", QJsonArray{0, 5}}}));
        else if (how == str("lock"))
            done = shop.agent->command("layer.lock", obj({{"id", "l1"}, {"locked", true}}));
        else if (how == str("hide"))
            done = shop.agent->command("layer.show", obj({{"id", "l1"}, {"visible", false}}));
        else if (how == str("layer"))
            done = shop.agent->command("layer.remove", obj({{"id", "l1"}, {"with_objects", true}}));
        else if (how == str("sheet"))
            done = shop.agent->command("sheet.remove", obj({{"id", "s1"}}));
        else if (how == str("undo"))
            done = shop.agent->command("project.undo");
        else
            action(shop.window, "Undo")->trigger();
        QVERIFY2(doneAt(done) > 0, qPrintable(str(QJsonDocument(done).toJson())));
        QVERIFY(shop.settles());
        QTest::qWait(50);
        shop.go({160, 110});
        shop.release({160, 110});
        QVERIFY(shop.settles());
        QCOMPARE(shop.canvas().view(), shop.project().view());
        const auto place = placeOf(shop.project().view(), qPrintable(id));
        // Never where the hand took it, as the hand did not see what it is now. What is only hidden
        // is still what was seen when the hand took it, so it may go there.
        QVERIFY(!place || place->x == 110.0 || how == str("hide"));
        if (how != str("own undo") && how != str("sheet") && how != str("hide"))
            QCOMPARE(shop.messages.size(), 1);
        // And all goes on.
        shop.key(Qt::Key_Escape);
        QVERIFY(doneAt(shop.agent->command("sheet.add")) > 0);
        QVERIFY(shop.settles());
    }

    // What the dialog of an import is about changes behind it.
    void importMeanwhile_data() {
        QTest::addColumn<QString>("how");
        for (const char* how : {"sheet", "lock", "file", "host"})
            QTest::newRow(how) << str(how);
    }
    void importMeanwhile() {
        QFETCH(const QString, how);
        write("a.dxf", smallDxf());
        Workshop shop(1);
        (void)shop.agent->command("sheet.add");
        const QString panel =
            shop.agent->command("layer.add", obj({{"sheet", "s1"}, {"name", "Panel"}}))
                .value(str("value"))[str("id")]
                .toString();
        QVERIFY(shop.settles());
        action(shop.window, "Import...")->trigger();
        QVERIFY(chooseFile(shop.window, file("a.dxf")));
        QPointer<ImportDialog> dialog = shop.window.findChild<ImportDialog*>();
        QVERIFY(dialog);
        QPushButton* button = importButton(*dialog);
        QVERIFY(until([&] { return button->isEnabled(); }));
        if (how == str("sheet"))
            QVERIFY(doneAt(shop.agent->command("sheet.remove", obj({{"id", "s1"}}))) > 0);
        else if (how == str("lock"))
            QVERIFY(doneAt(shop.agent->command("layer.lock",
                                               obj({{"id", panel}, {"locked", true}}))) > 0);
        else if (how == str("file"))
            QVERIFY(QFile::remove(file("a.dxf")));
        else {
            shop.agent.reset();
            QVERIFY(killHost(shop.window.project(0)));
            QVERIFY(!dialog);
            return;
        }
        QVERIFY(shop.settles());
        QVERIFY(dialog && button->isEnabled());
        button->click();
        QVERIFY(until([&] {
            return dialog && !dialog->findChild<QLabel*>(str("warning"))->text().isEmpty();
        }));
        QVERIFY(dialog->isVisible() && !button->isEnabled());
        dialog->reject();
        QVERIFY(until([&] { return !dialog; }));
        QVERIFY(shop.settles());
    }

    // The host ends while the file is being chosen.
    void hostEndsBehindTheFileDialog_data() {
        QTest::addColumn<QString>("title");
        for (const char* title : {"Import...", "Export Sheet..."})
            QTest::newRow(title) << str(title);
    }
    void hostEndsBehindTheFileDialog() {
        QFETCH(const QString, title);
        write("a.dxf", smallDxf());
        Workshop shop(1);
        action(shop.window, qPrintable(title))->trigger();
        shop.agent.reset();
        QVERIFY(killHost(shop.window.project(0)));
        shop.messages.clear();
        QVERIFY(chooseFile(shop.window, file(title.startsWith(u"I") ? "a.dxf" : "b.svg")));
        QTest::qWait(300);
        // "Exporting..." alone would be a promise.
        QVERIFY(shop.messages.isEmpty() || !shop.messages.last().endsWith(u"..."));
    }

    // Cancel before the host has even looked at the file.
    void cancelsBeforeThePreview() {
        write("a.dxf", smallDxf());
        Workshop shop(1);
        shop.click({10, 25});
        QVERIFY(shop.settles());
        QPointer<ImportDialog> dialog;
        {
            const Hold hold(shop);
            shop.key(Qt::Key_Up);
            action(shop.window, "Import...")->trigger();
            QVERIFY(chooseFile(shop.window, file("a.dxf")));
            dialog = shop.window.findChild<ImportDialog*>();
            QVERIFY(dialog);
            dialog->reject();
            QTRY_VERIFY(!dialog);
        }
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
        QVERIFY(isAtPlace(shop, "v1", {10, 11}));
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.settles());
        QVERIFY(isAtPlace(shop, "v1", {10, 10}));
    }

    // An export that was asked for, and then the project stops.
    void hostEndsDuringAnExport() {
        Workshop shop(1);
        ::kill(static_cast<pid_t>(pidOf(shop.project().path())), SIGSTOP);
        action(shop.window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(shop.window, file("b.svg")));
        QTest::qWait(100);
        shop.agent.reset();
        ::kill(static_cast<pid_t>(pidOf(shop.project().path())), SIGKILL);
        QVERIFY(until([&] { return shop.project().state() != State::Ready; }));
        QTest::qWait(300);
        QVERIFY(!shop.messages.last().endsWith(u"..."));
    }

    // Places where nothing can be written.
    void exportToNowhere_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("read only folder") << str("closed/a.svg");
        QTest::newRow("read only file") << str("fixed.svg");
    }
    void exportToNowhere() {
        QFETCH(const QString, name);
        QVERIFY(QDir(m_dir->path()).mkdir(str("closed")));
        write("fixed.svg", "mine");
        QVERIFY(QFile::setPermissions(file("closed"), QFile::ReadOwner | QFile::ExeOwner));
        QVERIFY(QFile::setPermissions(file("fixed.svg"), QFile::ReadOwner));
        const auto open = qScopeGuard([&] { QFile::setPermissions(file("closed"), kAll); });
        Workshop shop(1);
        action(shop.window, "Export Sheet...")->trigger();
        auto* dialog = shop.window.findChild<QFileDialog*>();
        dialog->selectFile(m_dir->path() + u'/' + name);
        QMetaObject::invokeMethod(dialog, "accept");
        QVERIFY(until([&] { return !shop.window.findChild<QFileDialog*>(); }));
        QMessageBox* box = question(shop.window);
        QVERIFY(box);
        if (ReviewWindowOlder::press(box, "Overwrite")) {
            QTest::qWait(500);
            box = question(shop.window);
            QVERIFY(box);
        }
        QVERIFY(shop.settles());
    }

    // Both hands at once, many times. At the end the window has what the host has, and nothing
    // that was asked for is still on its way.
    void anything_data() {
        QTest::addColumn<unsigned>("seed");
        const int seeds = qEnvironmentVariableIntValue("REVIEW_SEEDS");
        const int from = qEnvironmentVariableIntValue("REVIEW_FROM");
        for (int i = 0; i < (seeds > 0 ? seeds : 4); ++i)
            QTest::addRow("%d", from + i) << unsigned(from + i);
    }
    void anything() {
        QFETCH(const unsigned, seed);
        std::mt19937 random(seed);
        const auto pick = [&](int n) { return static_cast<int>(random() % unsigned(n)); };
        Workshop shop(5);
        const Lists lists{shop};
        QStringList log;
        std::optional<std::int64_t> asked;
        const auto place = [&] { return geom::Vec2{double(pick(560)), double(pick(100))}; };
        const auto someObject = [&]() -> QString {
            QStringList all;
            for (const auto& sheet : shop.project().view()->sheets)
                for (const auto& layer : sheet.layers)
                    for (const auto& one : layer.drawables)
                        all << one->id;
            return all.isEmpty() ? str("v1") : all[pick(int(all.size()))];
        };
        const auto someSheet = [&] {
            const auto& all = shop.project().view()->sheets;
            return all[std::size_t(pick(int(all.size())))];
        };
        const auto someLayer = [&] {
            const auto sheet = someSheet();
            return sheet.layers[std::size_t(pick(int(sheet.layers.size())))].id;
        };
        const auto agent = [&] {
            shop.agent->pump();
            if (asked && !shop.agent->replies.contains(*asked))
                return;
            switch (const int what = pick(14); (what == 5 || what == 6) && pick(4) ? 8 : what) {
            case 0:
                asked = shop.agent->sendCommand("arrange.delete", obj({{"objects", someObject()}}));
                break;
            case 1:
                asked = shop.agent->sendCommand(
                    "transform.move", obj({{"objects", someObject()}, {"by", QJsonArray{0, 3}}}));
                break;
            case 2:
                asked = shop.agent->sendCommand(
                    "layer.lock", obj({{"id", someLayer()}, {"locked", pick(3) == 0}}));
                break;
            case 3:
                asked = shop.agent->sendCommand(
                    "layer.show", obj({{"id", someLayer()}, {"visible", pick(3) != 0}}));
                break;
            case 4:
                asked = shop.agent->sendCommand("layer.add", obj({{"sheet", someSheet().id}}));
                break;
            case 5:
                asked = shop.agent->sendCommand("layer.remove",
                                                obj({{"id", someLayer()}, {"with_objects", true}}));
                break;
            case 6:
                asked = shop.agent->sendCommand("sheet.remove", obj({{"id", someSheet().id}}));
                break;
            case 7:
                asked = shop.agent->sendCommand("project.undo");
                break;
            default:
                asked = shop.agent->sendCommand("draw.rectangle",
                                                obj({{"on", someLayer()},
                                                     {"corner", QJsonArray{pick(500), 10}},
                                                     {"size", QJsonArray{50, 30}}}));
                break;
            }
        };
        static const char* const kMenus[] = {"Undo",
                                             "Redo",
                                             "Delete",
                                             "Select All",
                                             "Bring to Front",
                                             "Send Backward",
                                             "Move to Layer Above",
                                             "Move to Layer Below",
                                             "Add Layer",
                                             "Add Sheet",
                                             "Duplicate Sheet",
                                             "Remove Layer",
                                             "Remove Sheet",
                                             "Merge into the One Below",
                                             "Move Layer Up",
                                             "Move Sheet Down",
                                             "Shown",
                                             "Locked",
                                             "Make Active",
                                             "Check Sheet",
                                             "Unite",
                                             "Duplicate"};
        std::unique_ptr<Hold> hold;
        std::size_t most = 0;
        int held = 0; // how often something was selected
        for (int step = 0; step < 400; ++step) {
            if (pick(3) == 0)
                agent();
            if (hold && pick(4) == 0)
                hold.reset();
            else if (!hold && pick(12) == 0)
                hold = std::make_unique<Hold>(shop);
            const auto boxes = shop.window.findChildren<QMessageBox*>();
            for (QPointer<QMessageBox> box : boxes)
                if (box && box->isVisible() &&
                    !ReviewWindowOlder::press(box, pick(3) ? "Remove" : "Cancel"))
                    box->reject();
            geom::Vec2 at = place();
            switch (pick(8)) {
            case 0:
                if (const auto on = placeOf(shop.project().view(), qPrintable(someObject())))
                    at = {on->x, on->y + 5};
                shop.click(at, pick(2) ? Qt::ShiftModifier : Qt::NoModifier);
                break;
            case 1:
                shop.press(at);
                shop.go(place());
                break;
            case 2:
                shop.release(at);
                break;
            case 3:
                shop.press(at);
                shop.go(place());
                shop.release(at);
                break;
            case 4:
                QTest::keyPress(&shop.canvas(), Qt::Key_Right);
                break;
            case 5:
                QTest::keyRelease(&shop.canvas(), Qt::Key_Right);
                break;
            default: {
                const char* title = pick(4) ? kMenus[pick(int(std::size(kMenus)))] : "Select All";
                log << str(title);
                if (QAction* one = action(shop.window, title); one->isEnabled())
                    one->trigger();
            }
            }
            most = std::max(most, objectsIn(shop.project()));
            held += shop.canvas().selection().isEmpty() ? 0 : 1;
            if (pick(3) == 0)
                QCoreApplication::processEvents();
            if (pick(10) == 0)
                QTest::qWait(20);
            QVERIFY(shop.project().state() == State::Ready);
        }
        hold.reset();
        shop.key(Qt::Key_Escape);
        for (QPointer<QMessageBox> box : shop.window.findChildren<QMessageBox*>())
            if (box)
                box->reject();
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        qInfo() << "revision" << shop.project().view()->revision << "objects"
                << objectsIn(shop.project()) << "most" << most << "selected at" << held
                << "messages" << shop.messages.size()
                << QSet<QString>(shop.messages.begin(), shop.messages.end()).values().mid(0, 6);
        QCOMPARE(shop.canvas().view(), shop.project().view());
        QTRY_VERIFY(shop.selected() == shop.known());
        // The lists show the same.
        QStringList names;
        for (const auto& sheet : lists.sheets())
            names << sheet.name;
        QCOMPARE(lists.names("sheets"), names);
        // And it still works.
        const std::size_t before = objectsIn(shop.project());
        action(shop.window, "Add Sheet")->trigger();
        QVERIFY(shop.settles());
        QCOMPARE(lists.names("sheets").size(), names.size() + 1);
        QCOMPARE(objectsIn(shop.project()), before);
    }

    // Arrow keys, then a command while the key is down and the host has not answered yet.
    // Something that is gone was read then. Last here, as that can end the program.
    void nudgedAgain_data() {
        QTest::addColumn<QString>("title");
        for (const char* title : {"Export Sheet...", "Export Selected...", "Check Sheet"})
            QTest::newRow(title) << str(title);
    }
    void nudgedAgain() {
        QFETCH(const QString, title);
        Workshop shop(3);
        shop.click({10, 25});
        QVERIFY(shop.settles());
        {
            const Hold hold(shop);
            shop.key(Qt::Key_Up);
            QTest::keyPress(&shop.canvas(), Qt::Key_Up);
            action(shop.window, qPrintable(title))->trigger();
            QTest::keyRelease(&shop.canvas(), Qt::Key_Up);
        }
        if (title == str("Check Sheet")) {
            auto* found = shop.window.findChild<CheckPanel*>()->findChild<QLabel*>(str("found"));
            QVERIFY(until([&] { return found->text() != str("Checking..."); }));
            QCOMPARE(found->text(), str("Nothing was found that would go wrong."));
        } else {
            QVERIFY(chooseFile(shop.window, file("a.svg")));
            QVERIFY(until(
                [&] { return contentOf("a.svg").contains("</svg>") || question(shop.window); }));
            QMessageBox* box = question(shop.window);
            QVERIFY2(!box, box ? qPrintable(box->text()) : "");
        }
        QVERIFY(shop.settles());
        QVERIFY(isAtPlace(shop, "v1", {10, 12}));
    }

private:
    static bool isAtPlace(Workshop& shop, const char* id, geom::Vec2 place) {
        const auto is = placeOf(shop.project().view(), id);
        return is && std::hypot(is->x - place.x, is->y - place.y) < 1e-6;
    }
};

HOBEL_WIDGET_TEST_MAIN(ReviewWindowOlder)
#include "review_window_older.moc"
