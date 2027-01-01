// SPDX-License-Identifier: EUPL-1.2
// The reviewer's own tests of what the window does with the selection, the lists of sheets and
// layers, imports and exports, while the host is slow or another program works on the same project.
#include "proto/registry.h"
#include "shell/canvas.h"
#include "shell/check_panel.h"
#include "shell/draw_tool.h"
#include "shell/import_dialog.h"
#include "shell/main_window.h"
#include "shell/path_panel.h"
#include "shell/project_client.h"
#include "shell/shape_panel.h"
#include "support/peer.h"
#include "support/process_control.h"
#include "support/shown.h"
#include "support/widget_test_main.h"

#include <QAbstractButton>
#include <QAction>
#include <QComboBox>
#include <QCursor>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScopeGuard>
#include <QSet>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QWheelEvent>

#include <cstdint>
#include <memory>
#include <optional>
#include <random>

using namespace hobel;
using namespace hobel::shell;
using hobel::proto::Mode;
using hobel::proto::ProjectPath;
using hobel::test::doneAt;
using hobel::test::obj;
using hobel::test::Peer;
using hobel::test::Process;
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
        if (!until([&] { return code.has_value(); }))
            return str("no reply");
        // The window hears of the new name behind the answer. Until then Save would ask for one.
        if (code->isEmpty() && str(name) == str("project.save-as"))
            (void)until([&] {
                return !client.mayHaveMoved() || client.state() == ProjectClient::State::Ended;
            });
        return *code;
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
    static Hosts hosts(ClientTimes times = {.find = hobel::test::patientTimes()}) {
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
    // What is asked now, or null.
    static QMessageBox* openQuestion(const MainWindow& window) {
        QMessageBox* found = nullptr;
        const auto boxes = window.findChildren<QMessageBox*>();
        for (QMessageBox* box : boxes)
            if (box->isVisible())
                found = box;
        return found;
    }
    // Waits for it, so where none is expected this takes very long.
    static QMessageBox* question(const MainWindow& window) {
        QMessageBox* found = nullptr;
        (void)until([&] { return (found = openQuestion(window)) != nullptr; });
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
        const Process host(pidOf(tab->client().path()));
        return host.kill() && until([&] { return tab->client().state() == State::Ended; }) &&
               until([&] {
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
        // Once everything has been answered. An order may wait for the picture of the one before
        // it, so this takes as long as there comes something new.
        bool settles() {
            const auto comes = [&](const std::function<bool()>& is) {
                return until([&] {
                    if (agent)
                        agent->pump();
                    return is();
                });
            };
            for (int quiet = 0; quiet < 2; ++quiet) {
                const std::int64_t before = project().seen();
                const hobel::test::UpToDate all(project());
                if (!comes([&] { return all.isAnswered(); }) ||
                    !comes([&] { return all.isShownBy(project()); }))
                    return false;
                if (project().seen() != before)
                    quiet = -1;
            }
            return true;
        }
    };
    // Recovers or reopens it, whichever is offered.
    static bool comesBack(Workshop& shop) {
        auto* again = shop.window.project(0)->findChild<QPushButton*>(str("again"));
        if (!again || again->isHidden())
            return false;
        again->click();
        return until([&] {
            return shop.window.project(0)->client().state() == State::Ready &&
                   shop.window.project(0)->client().view();
        });
    }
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
        Process host;
        explicit Hold(Workshop& shop) : host(pidOf(shop.project().path())) {
            if (!host.hold())
                qFatal("not held");
        }
        Hold(const Hold&) = delete;
        Hold& operator=(const Hold&) = delete;
        ~Hold() { (void)host.goOn(); }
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

    // Whoever changed the project is gone when "Don't Save" is pressed. It must not throw away
    // what the question has not told of, or only in that moment.
    void dontSaveAfterAVisitor_data() {
        QTest::addColumn<bool>("isNamed");
        QTest::addColumn<bool>("isSeen");
        QTest::newRow("there when it was asked") << true << true;
        QTest::newRow("came later, and the change is not shown yet") << false << false;
    }
    void dontSaveAfterAVisitor() {
        QFETCH(const bool, isNamed);
        QFETCH(const bool, isSeen);
        Workshop shop(1);
        const auto path = *ProjectPath::readUntitled(shop.project().path());
        const auto isAlone = [&] { return shop.project().others().empty(); };
        QVERIFY(until([&] { return !isAlone(); }));
        if (!isNamed) {
            shop.agent.reset();
            QVERIFY(until(isAlone));
        }
        action(shop.window, "Close Project")->trigger();
        const QPointer<QMessageBox> first = question(shop.window);
        QVERIFY(first);
        QCOMPARE(first->text().contains(str("an agent")), isNamed);
        if (!isNamed)
            shop.agent = join(path);
        QVERIFY(shop.agent);
        QVERIFY(shop.isDoneUnseen(
            "draw.rectangle",
            obj({{"on", "l1"}, {"corner", QJsonArray{200, 10}}, {"size", QJsonArray{50, 30}}})));
        shop.agent.reset();
        if (isSeen)
            QVERIFY(until([&] { return objectsIn(shop.project()) == 2 && isAlone(); }));
        else
            QTest::qSleep(200); // the window reads nothing of it
        QVERIFY(ReviewWindowOlder::press(first, "Don't Save"));
        QVERIFY(until([&] { return !shop.window.project(0) || !first; }));
        QTest::qWait(500);
        QVERIFY2(shop.window.project(0), "Closed, and the change is thrown away");
        QVERIFY(question(shop.window)->text().contains(str("has been changed since")));
        QCOMPARE(objectsIn(shop.project()), std::size_t(2));
    }

    // It asks again each time, but nobody is caught in it.
    void changedAgainAndAgainWhileTheClosingAsks_data() {
        QTest::addColumn<QString>("way");
        for (const char* way : {"Cancel", "Don't Save"})
            QTest::newRow(way) << str(way);
    }
    void changedAgainAndAgainWhileTheClosingAsks() {
        QFETCH(const QString, way);
        Workshop shop(1);
        const auto path = *ProjectPath::readUntitled(shop.project().path());
        shop.agent.reset();
        QVERIFY(until([&] { return shop.project().others().empty(); }));
        action(shop.window, "Close Project")->trigger();
        for (std::size_t n = 2; n < 6; ++n) {
            QVERIFY(question(shop.window));
            shop.agent = join(path);
            QVERIFY(shop.agent);
            QVERIFY(shop.isDoneUnseen("draw.rectangle", obj({{"on", "l1"},
                                                             {"corner", QJsonArray{200, 10}},
                                                             {"size", QJsonArray{50, 30}}})));
            shop.agent.reset();
            QVERIFY(until(
                [&] { return objectsIn(shop.project()) == n && shop.project().others().empty(); }));
            const QPointer<QMessageBox> box = question(shop.window);
            QVERIFY(ReviewWindowOlder::press(box, "Don't Save"));
            QVERIFY(until([&] { return !box; }));
            QVERIFY(shop.window.project(0));
        }
        QMessageBox* const last = question(shop.window);
        QVERIFY(last);
        QTest::qWait(1200);
        QVERIFY(ReviewWindowOlder::press(last, qPrintable(way)));
        if (way == u"Cancel") {
            QVERIFY(shop.settles());
            QCOMPARE(objectsIn(shop.project()), std::size_t(5));
            QVERIFY(draw(shop.window, 0, 300));
        } else {
            QVERIFY(until([&] { return !shop.window.project(0); }));
        }
    }

    // An agent that works without a pause must not keep the person from throwing it all away,
    // also if there was nothing to save yet when it was first asked.
    void dontSaveWithABusyAgent_data() {
        QTest::addColumn<bool>("isSaved");
        QTest::newRow("all was saved") << true;
        QTest::newRow("something was not") << false;
    }
    void dontSaveWithABusyAgent() {
        QFETCH(const bool, isSaved);
        Workshop shop(1);
        if (isSaved)
            QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("p.hbl")}})),
                     QString());
        QVERIFY(shop.settles());
        action(shop.window, "Close Project")->trigger();
        QVERIFY(question(shop.window));
        const auto change = [&] {
            shop.agent->sendCommand(
                "draw.rectangle",
                obj({{"on", "l1"}, {"corner", QJsonArray{200, 10}}, {"size", QJsonArray{50, 30}}}));
            shop.agent->pump();
        };
        const std::size_t before = objectsIn(shop.project());
        change();
        QVERIFY(until([&] { return objectsIn(shop.project()) > before; }));
        QTimer busy;
        connect(&busy, &QTimer::timeout, &busy, change);
        busy.start(200);
        if (isSaved)
            QVERIFY(ReviewWindowOlder::press(question(shop.window), "Close"));
        for (int i = 0; i < 4 && shop.window.project(0); ++i) {
            QTest::qWait(1300);
            if (!shop.window.project(0))
                break;
            QMessageBox* const box = question(shop.window);
            QVERIFY(box);
            QVERIFY2(box->text().contains(str("an agent")), qPrintable(box->text()));
            QVERIFY(ReviewWindowOlder::press(box, "Don't Save"));
            (void)QTest::qWaitFor([&] { return !shop.window.project(0); }, 4000);
        }
        QVERIFY2(!shop.window.project(0), "It asks for ever");
    }

    // The question has just begun to speak of others when the button is pressed.
    void dontSaveAsAnotherVisitorComes() {
        Workshop shop(1);
        const auto path = *ProjectPath::readUntitled(shop.project().path());
        QVERIFY(until([&] { return !shop.project().others().empty(); }));
        action(shop.window, "Close Project")->trigger();
        const QPointer<QMessageBox> box = question(shop.window);
        QVERIFY(box);
        shop.agent.reset();
        QVERIFY(until([&] { return shop.project().others().empty(); }));
        QTest::qWait(1200);
        QVERIFY(!box->text().contains(str("an agent")));
        shop.agent = join(path);
        QVERIFY(shop.agent);
        QVERIFY(shop.isDoneUnseen(
            "draw.rectangle",
            obj({{"on", "l1"}, {"corner", QJsonArray{200, 10}}, {"size", QJsonArray{50, 30}}})));
        QVERIFY(until([&] { return objectsIn(shop.project()) == 2; }));
        QVERIFY(ReviewWindowOlder::press(box, "Don't Save"));
        // The host gives the agent some time to go.
        QVERIFY2(!QTest::qWaitFor([&] { return !shop.window.project(0); }, 4000),
                 "Closed, and the change is thrown away");
        QVERIFY(question(shop.window));
    }

    // "Close Without Waiting" was about what waited then, and not about what is done later.
    void orderBehindTheCloseWithoutWaiting() {
        Workshop shop(1);
        shop.agent.reset();
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("p.hbl")}})), QString());
        QVERIFY(draw(shop.window, 0, 300));
        QVERIFY(shop.settles());
        const Lists lists{shop};
        const auto rename = [&](const char* name) {
            lists.list("layers").editItem(lists.list("layers").topLevelItem(0), 0);
            lists.type("layers", name);
        };
        {
            const Hold hold(shop);
            rename("First");
            action(shop.window, "Close Project")->trigger();
            QVERIFY(ReviewWindowOlder::press(question(shop.window), "Close Without Waiting"));
        }
        QMessageBox* const save = question(shop.window);
        QVERIFY(save);
        {
            const Hold hold(shop);
            QVERIFY(ReviewWindowOlder::press(save, "Save"));
            QVERIFY(until([&] { return shop.project().state() == ProjectClient::State::Closing; }));
            rename("Second");
        }
        QVERIFY(until([&] { return !shop.window.project(0) || openQuestion(shop.window); }));
        QVERIFY2(shop.window.project(0), "It closed, and nobody was asked about the second name");
    }

    // One drag draws it, so it is never half done.
    void shapeDrawnBehindTheClose_data() {
        QTest::addColumn<bool>("isSaved");
        QTest::newRow("the host closes") << true;
        QTest::newRow("the host refuses") << false;
    }
    void shapeDrawnBehindTheClose() {
        QFETCH(const bool, isSaved);
        Workshop shop(1);
        shop.agent.reset();
        if (isSaved)
            QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("p.hbl")}})),
                     QString());
        QVERIFY(shop.settles());
        action(shop.window, "Rectangle")->trigger();
        QTest::qWait(200);
        {
            const Hold hold(shop);
            action(shop.window, "Close Project")->trigger();
            QVERIFY(until([&] { return shop.project().state() == ProjectClient::State::Closing; }));
            shop.press({100, 200});
            shop.go({130, 230});
            shop.go({160, 260});
            shop.release({160, 260});
        }
        QVERIFY(until([&] { return !shop.window.project(0) || openQuestion(shop.window); }));
        QVERIFY2(shop.window.project(0), "It closed, and nobody was asked about the rectangle");
        if (isSaved)
            return;
        QVERIFY(ReviewWindowOlder::press(question(shop.window), "Cancel"));
        QVERIFY(shop.settles());
        QVERIFY2(objectsIn(shop.project()) == 2, qPrintable(shop.messages.join(u' ')));
    }

    // The button or the key comes up when the host has closed already.
    void stillHeldAsTheHostCloses_data() {
        QTest::addColumn<QString>("what");
        for (const char* what : {"a rectangle", "an object", "an arrow key", "nothing"})
            QTest::newRow(what) << QString::fromLatin1(what);
    }
    void stillHeldAsTheHostCloses() {
        QFETCH(const QString, what);
        Workshop shop(1);
        shop.agent.reset();
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("p.hbl")}})), QString());
        if (what != u"a rectangle") {
            shop.click({10, 25});
            QCOMPARE(shop.selected(), QStringList{str("v1")});
        } else {
            action(shop.window, "Rectangle")->trigger();
        }
        QVERIFY(shop.settles());
        QTest::qWait(300);
        {
            const Hold hold(shop);
            action(shop.window, "Close Project")->trigger();
            QVERIFY(until([&] { return shop.project().state() == ProjectClient::State::Closing; }));
            if (what == u"an arrow key") {
                QTest::keyPress(&shop.canvas(), Qt::Key_Right);
            } else {
                shop.press({10, 25});
                if (what != u"nothing") {
                    shop.go({40, 60});
                    shop.go({70, 90});
                }
            }
        }
        QVERIFY(until([&] { return !shop.window.project(0) || openQuestion(shop.window); }));
        if (what == u"nothing") {
            QVERIFY(!shop.window.project(0));
            return;
        }
        QVERIFY2(shop.window.project(0), "It closed, and nobody was asked about it");
        QMessageBox* const box = question(shop.window);
        QVERIFY(box);
        QVERIFY2(box->text().contains(str("came too late")), qPrintable(box->text()));
        QVERIFY(ReviewWindowOlder::press(box, "Cancel"));
        QVERIFY(until([&] {
            return shop.window.project(0) &&
                   shop.project().state() == ProjectClient::State::Ready && shop.project().view();
        }));
        // Nothing goes on that began before.
        shop.go({120, 120});
        QTest::qWait(300);
        QVERIFY(!shop.canvas().isChanging());
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
    }

    // The nodes have a hand of their own, with keys and drags of its own.
    void nodesStillHeldAsTheHostCloses_data() {
        QTest::addColumn<QString>("what");
        QTest::addColumn<bool>("asks");
        QTest::newRow("a node with the mouse") << str("drag") << true;
        QTest::newRow("a node with an arrow key") << str("key") << true;
        QTest::newRow("a key that is up again") << str("click") << true;
        QTest::newRow("a node that was let go again") << str("drop") << true;
        QTest::newRow("a node removed with its key") << str("remove") << true;
        QTest::newRow("nothing") << str("nothing") << false;
    }
    void nodesStillHeldAsTheHostCloses() {
        QFETCH(const QString, what);
        QFETCH(const bool, asks);
        Workshop shop(1);
        shop.agent.reset();
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("p.hbl")}})), QString());
        shop.click({10, 25});
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        action(shop.window, "Edit Nodes")->trigger();
        QVERIFY(shop.settles());
        shop.click({10, 10});
        QVERIFY(shop.settles());
        QTest::qWait(300);
        // The keys move it.
        const std::int64_t before = shop.project().seen();
        shop.key(Qt::Key_Left);
        QVERIFY(until([&] { return shop.project().seen() > before; }));
        QCOMPARE(run(shop.project(), "project.save"), QString());
        QVERIFY(shop.settles());
        QVERIFY(!shop.project().hasUnsaved());
        QTest::qWait(300);
        {
            const Hold hold(shop);
            action(shop.window, "Close Project")->trigger();
            QVERIFY(until([&] { return shop.project().state() == ProjectClient::State::Closing; }));
            if (what == u"key") {
                QTest::keyPress(&shop.canvas(), Qt::Key_Left);
            } else if (what == u"click") {
                QTest::keyClick(&shop.canvas(), Qt::Key_Left);
            } else if (what == u"remove") {
                QTest::keyClick(&shop.canvas(), Qt::Key_Backspace);
            } else if (what != u"nothing") {
                shop.press({10, 10});
                shop.go({5, 30});
                shop.go({5, 60});
                if (what == u"drop")
                    shop.release({5, 60});
            }
        }
        QVERIFY(until([&] { return !shop.window.project(0) || openQuestion(shop.window); }));
        QCOMPARE(shop.window.project(0) != nullptr, asks);
    }

    // The project was to be closed and then stays. What was done in between is the same as if it
    // had never been asked.
    void doneBehindACloseThatIsCancelled_data() {
        QTest::addColumn<QString>("tool");
        QTest::addColumn<QString>("what");
        QTest::newRow("nodes, one key") << str("Edit Nodes") << str("key");
        QTest::newRow("nodes, two keys") << str("Edit Nodes") << str("keys");
        QTest::newRow("nodes, removed and then a key") << str("Edit Nodes") << str("remove, key");
        QTest::newRow("nodes, a drag") << str("Edit Nodes") << str("drag");
        QTest::newRow("nodes, a drag and then a key") << str("Edit Nodes") << str("drag, key");
        QTest::newRow("nodes, two drags") << str("Edit Nodes") << str("drag, again");
        QTest::newRow("nodes, a key and then a drag") << str("Edit Nodes") << str("key, again");
        QTest::newRow("nodes, a key that is held") << str("Edit Nodes") << str("hold");
        QTest::newRow("nodes, cut") << str("Edit Nodes") << str("divide");
        QTest::newRow("numbers") << str("Transform Tool") << str("mirror");
        QTest::newRow("numbers, twice") << str("Transform Tool") << str("mirror, turn");
        QTest::newRow("scissors, a piece") << str("Scissors") << str("cut piece");
        QTest::newRow("scissors, two pieces") << str("Scissors") << str("cut piece, cut other");
        QTest::newRow("scissors, an object") << str("Scissors") << str("cut object");
        QTest::newRow("a corner") << str("Bevel Corners...") << str("corner");
        QTest::newRow("two corners") << str("Bevel Corners...") << str("corner, other corner");
        QTest::newRow("a command without numbers")
            << str("Break Apart into Lines and Curves") << str("run");
    }
    void doneBehindACloseThatIsCancelled() {
        QFETCH(const QString, tool);
        QFETCH(const QString, what);
        QString said;
        const auto shapes = [&](bool isClosing) {
            std::vector<geom::Contour> all;
            Workshop shop(3);
            // v2 lies across v1 then, and v3 stays alone.
            if (!run(shop.project(), "transform.move",
                     obj({{"objects", "v2"}, {"by", QJsonArray{-75, 10}}}))
                     .isEmpty() ||
                !shop.settles())
                return all;
            // From one side of v3 to the other: it meets something at its ends only.
            if (what == u"cut object" && !run(shop.project(), "draw.line",
                                              obj({{"on", "l1"},
                                                   {"from", QJsonArray{210, 25}},
                                                   {"to", QJsonArray{260, 25}}}))
                                              .isEmpty())
                return all;
            shop.click({10, 25});
            if (what != u"run")
                action(shop.window, tool.toUtf8().constData())->trigger();
            if (!shop.settles())
                return all;
            if (tool == u"Edit Nodes")
                shop.click({10, 10});
            if (!shop.settles())
                return all;
            QTest::qWait(100);
            const auto act = [&] {
                if (what.contains(u"remove"))
                    shop.key(Qt::Key_Backspace);
                if (what.contains(u"key") && !what.startsWith(u"drag"))
                    shop.key(Qt::Key_Left);
                if (what == u"keys")
                    shop.key(Qt::Key_Down);
                if (what == u"hold")
                    QTest::keyPress(&shop.canvas(), Qt::Key_Left);
                if (what == u"divide")
                    shop.key(Qt::Key_C);
                if (what.startsWith(u"drag")) {
                    shop.press({10, 10});
                    shop.go({5, 30});
                    shop.go({5, 60});
                    shop.release({5, 60});
                }
                if (what == u"drag, key") {
                    if (!isClosing && !shop.settles())
                        return;
                    shop.key(Qt::Key_Down);
                }
                // From where it is seen now, or was before the key.
                if (what.endsWith(u"again")) {
                    if (!isClosing && !shop.settles())
                        return;
                    shop.press(what.startsWith(u"drag") ? geom::Vec2{60, 40} : geom::Vec2{10, 40});
                    shop.go({80, 50});
                    shop.go({90, 70});
                    shop.release({90, 70});
                }
                if (what.startsWith(u"mirror"))
                    shop.window.project(0)->findChild<QPushButton*>(str("mirrorSides"))->click();
                if (what == u"mirror, turn")
                    shop.window.project(0)->findChild<QPushButton*>(str("mirrorSides"))->click();
                if (what.startsWith(u"cut piece"))
                    shop.click({50, 40});
                if (what.endsWith(u"cut other")) {
                    if (!isClosing && !shop.settles())
                        return;
                    shop.click({10, 25});
                }
                if (what == u"cut object")
                    shop.click({230, 25});
                if (what.startsWith(u"corner"))
                    shop.click({12, 12});
                if (what.endsWith(u"other corner")) {
                    if (!isClosing && !shop.settles())
                        return;
                    shop.click({58, 38});
                }
                if (what == u"run")
                    action(shop.window, tool.toUtf8().constData())->trigger();
            };
            const std::int64_t before = shop.project().seen();
            shop.messages.clear();
            if (isClosing) {
                {
                    const Hold hold(shop);
                    action(shop.window, "Close Project")->trigger();
                    if (!until([&] {
                            return shop.project().state() == ProjectClient::State::Closing;
                        }))
                        return all;
                    act();
                }
                QMessageBox* box = question(shop.window);
                if (!box || !ReviewWindowOlder::press(box, "Cancel"))
                    return all;
            } else {
                act();
            }
            if (what == u"hold")
                QTest::keyRelease(&shop.canvas(), Qt::Key_Left);
            const bool isDone = until([&] { return shop.project().seen() > before; });
            said = shop.messages.join(u'|');
            if (!isDone || !shop.settles())
                return all;
            QTest::qWait(300);
            shop.settles();
            for (const proto::ViewSheet& sheet : shop.project().view()->sheets)
                for (const proto::ViewLayer& layer : sheet.layers)
                    for (const proto::DrawablePtr& each : layer.drawables)
                        all.insert(all.end(), each->contours.begin(), each->contours.end());
            return all;
        };
        const std::vector<geom::Contour> expected = shapes(false);
        QVERIFY2(!expected.empty(), qPrintable(said));
        const std::vector<geom::Contour> done = shapes(true);
        const auto told = [](const std::vector<geom::Contour>& all) {
            QString text;
            for (const geom::Contour& each : all) {
                const geom::Bounds box = each.bounds();
                text += str("[%1 pieces, %2 %3 to %4 %5] ")
                            .arg(each.segments().size())
                            .arg(box.min.x)
                            .arg(box.min.y)
                            .arg(box.max.x)
                            .arg(box.max.y);
            }
            return text;
        };
        QVERIFY2(done == expected,
                 qPrintable(str("%1 | %2| %3").arg(said, told(expected), told(done))));
    }

private:
    static constexpr int kSeveralShares = 8;

    // Several things done before the host answers come to the same as one after the other, or the
    // window says what was left out. While it closes, and while only the picture is behind.
    // Each function takes every eighth: together they last minutes, and a part of a test program
    // is made of whole functions.
    void addSeveral(int share) {
        int number = 0;
        QTest::addColumn<QString>("tool");
        QTest::addColumn<QString>("steps");
        QTest::addColumn<bool>("isClosing");
        const auto add = [&](const char* name, const char* tool, const char* steps) {
            // While it closes, the menu may offer neither Undo nor another tool.
            const bool needsMenu = str(steps).contains(u"undo") || str(steps).contains(u"tool ");
            for (const bool isClosing : {true, false})
                if ((!isClosing || !needsMenu) && number++ % kSeveralShares == share)
                    QTest::addRow("%s, %s", name, isClosing ? "closing" : "behind")
                        << str(tool) << str(steps) << isClosing;
        };
        const char* cut = "Scissors";
        const char* bevel = "Bevel Corners...";
        const char* nodes = "Edit Nodes";
        const char* bones = "T-Bones...";
        const char* dogs = "Dogbones...";
        // Two arcs of the same length in the same box.
        add("a petal", cut, "click 50 40; click 121.2 121.2; click 113.8 113.8");
        add("a piece, an object and Undo", cut, "click 50 40; click 10 25; click 330 230; undo");
        add("a piece, then what ends on it", cut, "click 50 40; click 235 10; click 230 25");
        add("one piece again after another", cut,
            "click 50 40; click 10 25; click 50 40; click 235 10");
        add("pieces and Undo", cut, "click 50 40; click 10 25; click 235 10; undo; undo");
        add("an object twice", cut, "click 50 40; click 330 230; click 330 230");
        add("corners side by side", bevel, "number 5; click 12 12; click 58 12; click 58 38");
        add("corners with another number", bevel, "number 5; click 12 12; number 3; click 58 38");
        add("corners and Undo", bevel, "number 5; click 12 12; click 58 12; click 58 38; undo");
        add("Undo, then no number", bevel, "number 5; click 12 12; undo; number ; click 58 38");
        // Two cuts that cross in their middles, of two outlines.
        add("corners whose cuts cross", bevel, "number 5; click 350 130; click 345 130");
        add("a corner twice with another number", bevel,
            "number 5; click 12 12; number 3; click 12 12");
        add("a corner, then no number", bevel, "number 5; click 12 12; number x; click 58 38");
        add("a corner, then another tool", bevel,
            "number 5; click 12 12; tool Round Corners...; number 3; click 58 38");
        add("a corner, then further away", bevel, "number 5; click 12 12; click 58 38; further 3");
        add("a corner, then nearer", bevel, "number 5; click 12 12; click 58 38; nearer 3");
        add("T-bones", bones, "number 3; click 40 40; click 60 30; click 60 20; click 30 10");
        add("T-bones with another number", bones,
            "number 3; click 40 40; click 60 30; number 2; click 60 20; click 30 10");
        add("T-bones, a number between the sides", bones,
            "number 3; click 40 40; number 2; click 60 30; number 4; click 60 20; click 30 10");
        add("T-bones with another clearance", bones,
            "number 3; clearance 0.5; click 40 40; click 60 30; clearance 0; click 60 20; "
            "click 30 10; clearance 1");
        add("T-bones, one side too many", bones,
            "number 3; click 40 40; click 60 30; click 60 20; number 2");
        add("dogbones with another clearance", dogs,
            "number 3; clearance 0; click 12 12; clearance 0.5; click 58 38; clearance 0");
        add("dogbones with other choices", dogs,
            "number 3; clearance 0; side 1; click 12 12; side 0; number 2; click 58 38; side 1");
        add("handles of a curve", nodes, "drag 420 60 410 90; drag 460 60 470 100");
        add("a handle twice", nodes, "drag 420 60 410 90; drag 410 90 430 100");
        add("a handle whose node went", nodes, "drag 400 20 380 40; drag 420 60 410 90");
        add("nodes, then further away", nodes, "drag 10 10 5 60; drag 60 40 90 70; further 3");
        add("nodes beside another outline, then further away", nodes,
            "drag 10 10 5 60; drag 60 40 200 20; further 4");
        add("nodes, then nearer", nodes, "drag 10 10 5 60; drag 60 40 90 70; nearer 3");
        // Clicked and dropped beside what is meant, so that the zoom at that moment decides.
        add("corners from afar, then nearer", bevel,
            "number 5; click 12 12; click 58 38; click 58 12; nearer 5");
        add("corners at different zooms", bevel,
            "number 5; nearer 5; click 10.5 10.5; further 5; click 58 38; nearer 8; click 60 10; "
            "further 9");
        add("corners, then moved away", bevel,
            "number 5; click 12 12; click 58 38; pan 300 100 100 20; click 58 12; pan 200 90 350 "
            "0");
        add("very small corners", bevel,
            "number 0.000002; click 12 12; click 58 38; number 5; click 58 12");
        add("very small corners and Undo", bevel,
            "number 0.000002; click 12 12; click 58 38; click 58 12; undo");
        add("very small dogbones", dogs,
            "number 0.000002; clearance 0; click 12 12; click 58 38; clearance 1");
        add("very small T-bones", bones,
            "number 0.000002; clearance 0; click 50 38; click 58 32; click 60 14; click 40 12; "
            "clearance 1");
        add("T-bones with sides from afar, then nearer", bones,
            "number 3; click 50 38; click 58 32; click 58 14; click 40 12; nearer 5");
        add("T-bones, the first side from afar", bones,
            "number 3; click 50 38; nearer 6; click 60 32; further 6; click 58 14; nearer 6; "
            "click 40 10; further 8");
        add("T-bones, the second side from afar", bones,
            "number 3; nearer 6; click 50 40; further 6; click 58 32; nearer 6; click 60 14; "
            "further 6; click 40 12; nearer 6");
        add("T-bones, then moved away", bones,
            "number 3; click 50 38; pan 300 100 100 20; click 58 32; click 58 14; "
            "pan 200 90 350 0; click 40 12; pan 200 90 230 0");
        add("pieces from afar, then nearer", cut,
            "click 50 42; click 12 25; click 232 8; nearer 5");
        add("a petal from afar, then nearer", cut,
            "click 50 42; click 122.5 122.5; click 112.5 112.5; nearer 6");
        add("pieces at different zooms", cut,
            "nearer 6; click 50 40.5; further 6; click 12 25; nearer 6; click 235 10.5; further 9");
        add("an object from afar, then nearer", cut, "click 50 42; click 330 232; nearer 6");
        add("pieces, then moved away", cut,
            "click 50 42; pan 300 100 100 20; click 12 25; click 232 8; pan 200 90 350 0");
        add("nodes from afar, then nearer", nodes,
            "drag 12 12 5 60; drag 58 38 90.37 70.61; nearer 6");
        add("nodes from close, then further away", nodes,
            "nearer 8; drag 10.4 10.4 5.123 60.457; drag 60.4 40.4 90.37 70.61; further 12");
        add("nodes, then moved away", nodes,
            "drag 12 12 5 60; pan 300 100 100 20; drag 58 38 90 70; pan 200 90 350 0");
        add("nodes onto another, then nearer", nodes,
            "drag 12 12 5 60; drag 58 38 208 12; nearer 6");
        add("nodes beside another, then further away", nodes,
            "nearer 6; drag 10.4 10.4 5 60; drag 60.4 40.4 207.5 12.5; further 10");
        add("nodes onto another, then no snapping", nodes,
            "drag 12 12 5 60; drag 60 40 208 20; menu Snap to Objects");
        // 2 mm beside sides that they snap to.
        add("no snapping, then snapping", nodes, "snap off; drag 60 40 208 20; snap on");
        add("drops with different settings", nodes,
            "drag 60 40 208 20; snap off; drag 10 40 83.4 30; snap on; drag 10 10 83.4 45; "
            "snap off");
        add("drops with the other settings", nodes,
            "snap off; drag 60 40 208 20; snap on; drag 10 40 83.4 30; snap off; "
            "drag 10 10 83.4 45; snap on");
        add("a drop with Ctrl", nodes, "ctrl 60 40 208 20; drag 10 40 83.4 30");
        add("a drop with Ctrl between others", nodes,
            "drag 60 40 208 20; ctrl 10 40 83.4 30; drag 10 10 83.4 45");
        add("a drop with Ctrl, then no snapping", nodes, "ctrl 60 40 208 20; snap off");
        add("a drop with Ctrl without snapping, then snapping", nodes,
            "snap off; ctrl 60 40 208 20; snap on");
        add("a drop after Ctrl was let go", nodes, "early 60 40 208 20; ctrl 10 40 83.4 30");
        add("a drop with Ctrl from the last moment", nodes,
            "late 60 40 208 20; drag 10 40 83.4 30; snap off");
        add("a drop with Ctrl, further away, then no snapping", nodes,
            "ctrl 60 40 208 20; further 4; drag 10 40 83.4 30; snap off; nearer 6");
        add("new nodes by a double click, then nearer", nodes,
            "drag 12 12 5 9; double 35 42; drag 58 38 90 70; nearer 6");
        add("new nodes by a double click, then further away", nodes,
            "nearer 6; drag 10.4 10.4 5 9; double 35.3 40.4; double 60.4 25.3; further 10");
        add("new nodes at the pointer, then nearer", nodes,
            "drag 12 12 5 9; go 35 42; node; nearer 6; go 300 300");
        add("a chosen node, then nearer", nodes,
            "key; click 58 38; key; click 58 12; key; nearer 6");
        add("a new node, then dragged", nodes,
            "drag 12 12 5 9; double 35 42; drag 35 42 35 80; nearer 6");
        add("a node twice", nodes, "drag 60 40 90 70; drag 60 40 90 80");
        add("nodes and Undo", nodes, "drag 10 10 5 60; drag 60 40 90 70; undo");
        add("two nodes", nodes, "drag 10 10 5 60; drag 60 40 90 70");
        add("nodes together", nodes, "key; click 60 40; shift 60 10; drag 60 40 80 60");
        add("a node, then another with a key", nodes, "key; drag 60 40 90 70; click 60 10; key");
        add("a side", nodes, "key; drag 60 25 80 25; drag 60 40 90 70");
        add("a node of a side that went", nodes, "key; drag 60 25 80 25; drag 10 40 5 60");
        add("a node after it was removed", nodes, "remove; drag 10 10 5 60; drag 60 40 90 70");
        add("two nodes and a frame", nodes, "key; drag 60 40 90 70; drag 300 300 5 35; key");
    }
    void doSeveral() {
        QFETCH(const QString, tool);
        QFETCH(const QString, steps);
        QFETCH(const bool, isClosing);
        QStringList said;
        const auto shapes = [&](bool isOneByOne) {
            std::vector<geom::Contour> all;
            const auto usual = qScopeGuard([] { QSettings().remove(str("view/snap")); });
            Workshop shop(3);
            const auto drawn = [&](const char* name, const QJsonObject& args) {
                return run(shop.project(), name, args).isEmpty();
            };
            if (!drawn("transform.move", obj({{"objects", "v2"}, {"by", QJsonArray{-75, 10}}})) ||
                !drawn("draw.line", obj({{"on", "l1"},
                                         {"from", QJsonArray{210, 25}},
                                         {"to", QJsonArray{260, 25}}})) ||
                !shop.settles())
                return all;
            const bool isCurve = steps.contains(u"420 60");
            if (isCurve &&
                !drawn("draw.curve",
                       obj({{"on", "l1"},
                            {"points", QJsonArray{QJsonArray{400, 20}, QJsonArray{420, 60},
                                                  QJsonArray{460, 60}, QJsonArray{480, 20}}}})))
                return all;
            if (steps.contains(u"345 130"))
                for (const auto& [corner, size] :
                     {std::pair(QJsonArray{300, 100}, QJsonArray{50, 30}),
                      std::pair(QJsonArray{345, 105}, QJsonArray{40, 25})})
                    if (!drawn("draw.rectangle",
                               obj({{"on", "l1"}, {"corner", corner}, {"size", size}})))
                        return all;
            if (tool == u"Scissors") {
                for (const double at : {100.0, 135.0})
                    if (!drawn("draw.circle",
                               obj({{"on", "l1"}, {"centre", QJsonArray{at, at}}, {"radius", 30}})))
                        return all;
                // One that meets others at its ends only.
                for (const double x : {300.0, 360.0})
                    if (!drawn("draw.line", obj({{"on", "l1"},
                                                 {"from", QJsonArray{x, 200}},
                                                 {"to", QJsonArray{x, 260}}})))
                        return all;
                if (!drawn("draw.line", obj({{"on", "l1"},
                                             {"from", QJsonArray{300, 230}},
                                             {"to", QJsonArray{360, 230}}})))
                    return all;
            }
            if (!shop.settles())
                return all;
            shop.click(isCurve ? geom::Vec2{440, 50} : geom::Vec2{10, 25});
            action(shop.window, tool.toUtf8().constData())->trigger();
            if (!shop.settles())
                return all;
            if (tool == u"Edit Nodes")
                shop.click(isCurve ? geom::Vec2{400, 20} : geom::Vec2{10, 10});
            if (!shop.settles())
                return all;
            QTest::qWait(100);
            const auto act = [&](const QString& step) {
                const QStringList words = step.trimmed().split(u' ');
                const auto place = [&](int from) {
                    return geom::Vec2{words[from].toDouble(), words[from + 1].toDouble()};
                };
                const QString& what = words[0];
                if (what == u"click") {
                    shop.go(place(1));
                    shop.click(place(1));
                } else if (what == u"shift") {
                    shop.click(place(1), Qt::ShiftModifier);
                } else if (what == u"drag") {
                    shop.press(place(1));
                    shop.go((place(1) + place(3)) * 0.5);
                    shop.go(place(3));
                    shop.release(place(3));
                } else if (what == u"key") {
                    shop.key(Qt::Key_Left);
                } else if (what == u"remove") {
                    shop.key(Qt::Key_Backspace);
                } else if (what == u"undo") {
                    action(shop.window, "Undo")->trigger();
                } else if (what == u"go") {
                    shop.go(place(1));
                } else if (what == u"double") {
                    // As the system sends it.
                    shop.go(place(1));
                    shop.click(place(1));
                    QTest::mouseDClick(&shop.canvas(), Qt::LeftButton, {}, shop.at(place(1)));
                } else if (what == u"node") {
                    for (QToolButton* one :
                         shop.window.project(0)->findChildren<QToolButton*>(str("add")))
                        if (!one->parentWidget()->isHidden())
                            one->click();
                } else if (what == u"pan") {
                    const QPoint from = shop.at(place(1));
                    const QPoint to = shop.at(place(3));
                    QTest::mousePress(&shop.canvas(), Qt::MiddleButton, {}, from);
                    QTest::mouseMove(&shop.canvas(), to);
                    QTest::mouseRelease(&shop.canvas(), Qt::MiddleButton, {}, to);
                } else if (what == u"snap") {
                    action(shop.window, "Snap to Objects")->setChecked(words[1] == u"on");
                } else if (what == u"ctrl" || what == u"early" || what == u"late") {
                    // Held at the drop, let go just before it, or pressed just before it.
                    const auto send = [&](QEvent::Type type, geom::Vec2 to, bool isHeld) {
                        const QPointF at = shop.at(to);
                        const bool isMove = type == QEvent::MouseMove;
                        QMouseEvent event(type, at, shop.canvas().mapToGlobal(at),
                                          isMove ? Qt::NoButton : Qt::LeftButton,
                                          type == QEvent::MouseButtonRelease ? Qt::NoButton
                                                                             : Qt::LeftButton,
                                          isHeld ? Qt::ControlModifier : Qt::NoModifier);
                        QCoreApplication::sendEvent(&shop.canvas(), &event);
                    };
                    const bool isLate = what == u"late";
                    const bool isHeld = what != u"early";
                    send(QEvent::MouseButtonPress, place(1), false);
                    send(QEvent::MouseMove, (place(1) + place(3)) * 0.5, false);
                    if (!isLate)
                        QTest::keyPress(&shop.canvas(), Qt::Key_Control);
                    send(QEvent::MouseMove, place(3), !isLate);
                    if (isLate)
                        QTest::keyPress(&shop.canvas(), Qt::Key_Control);
                    if (!isHeld)
                        QTest::keyRelease(&shop.canvas(), Qt::Key_Control, Qt::ControlModifier);
                    send(QEvent::MouseButtonRelease, place(3), isHeld);
                    if (isHeld)
                        QTest::keyRelease(&shop.canvas(), Qt::Key_Control, Qt::ControlModifier);
                } else if (what == u"nearer" || what == u"further") {
                    // With the wheel, as the menu offers no zoom while the project closes.
                    const int notches = words[1].toInt() * (what == u"nearer" ? 1 : -1);
                    const QPointF middle = QRectF(shop.canvas().rect()).center();
                    const double old = shop.canvas().camera().scale();
                    QWheelEvent wheel(middle, shop.canvas().mapToGlobal(middle), {},
                                      QPoint(0, 120 * notches), Qt::NoButton, Qt::NoModifier,
                                      Qt::NoScrollPhase, false);
                    QCoreApplication::sendEvent(&shop.canvas(), &wheel);
                    if ((shop.canvas().camera().scale() > old) != (notches > 0))
                        qFatal("It did not zoom");
                } else if (what == u"menu" || what == u"tool") {
                    action(shop.window, step.trimmed().mid(5).toUtf8().constData())->trigger();
                } else if (what == u"side") {
                    for (QComboBox* one : shop.window.project(0)->findChildren<QComboBox*>(what))
                        if (!one->parentWidget()->isHidden())
                            one->setCurrentIndex(words.value(1).toInt());
                } else if (what == u"number" || what == u"clearance") {
                    for (QLineEdit* one : shop.window.project(0)->findChildren<QLineEdit*>(what))
                        if (!one->parentWidget()->isHidden())
                            one->setText(words.value(1));
                }
            };
            shop.messages.clear();
            const QStringList each = steps.split(u';');
            if (isOneByOne) {
                for (const QString& step : each) {
                    act(step);
                    if (!shop.settles())
                        return all;
                    QTest::qWait(50);
                }
            } else {
                {
                    const Hold hold(shop);
                    if (isClosing) {
                        action(shop.window, "Close Project")->trigger();
                        if (!until([&] {
                                return shop.project().state() == ProjectClient::State::Closing;
                            }))
                            return all;
                    }
                    for (const QString& step : each)
                        act(step);
                }
                if (isClosing) {
                    QMessageBox* box = question(shop.window);
                    if (!box || !ReviewWindowOlder::press(box, "Cancel"))
                        return all;
                }
            }
            for (int i = 0; i < 3; ++i) {
                if (!shop.settles())
                    return all;
                QTest::qWait(200);
            }
            said = shop.messages;
            for (const proto::ViewSheet& sheet : shop.project().view()->sheets)
                for (const proto::ViewLayer& layer : sheet.layers)
                    for (const proto::DrawablePtr& one : layer.drawables)
                        all.insert(all.end(), one->contours.begin(), one->contours.end());
            return all;
        };
        const auto told = [](const std::vector<geom::Contour>& all) {
            QString text;
            for (const geom::Contour& each : all) {
                const geom::Bounds box = each.bounds();
                text += str("[%1: %2 %3 to %4 %5, %6] ")
                            .arg(each.segments().size())
                            .arg(box.min.x)
                            .arg(box.min.y)
                            .arg(box.max.x)
                            .arg(box.max.y)
                            .arg(each.length());
            }
            return text;
        };
        const std::vector<geom::Contour> expected = shapes(true);
        const QStringList before = said;
        QVERIFY(!expected.empty());
        const std::vector<geom::Contour> done = shapes(false);
        QVERIFY(!done.empty());
        if (qEnvironmentVariableIsSet("REVIEW_TELLS"))
            qInfo().noquote() << (done == expected ? "same" : "different")
                              << "\n one by one:" << told(expected) << before
                              << "\n at once:   " << told(done) << said;
        // Another message than otherwise says that something was left out.
        const bool isTold = std::ranges::any_of(
            said, [&](const QString& message) { return !before.contains(message); });
        if (done != expected && !isTold)
            QFAIL(qPrintable(str("%1\n%2\n%3").arg(told(expected), told(done), said.join(u'|'))));
    }

private slots:
    void severalWhileTheHostIsBusy1_data() { addSeveral(0); }
    void severalWhileTheHostIsBusy1() { doSeveral(); }
    void severalWhileTheHostIsBusy2_data() { addSeveral(1); }
    void severalWhileTheHostIsBusy2() { doSeveral(); }
    void severalWhileTheHostIsBusy3_data() { addSeveral(2); }
    void severalWhileTheHostIsBusy3() { doSeveral(); }
    void severalWhileTheHostIsBusy4_data() { addSeveral(3); }
    void severalWhileTheHostIsBusy4() { doSeveral(); }
    void severalWhileTheHostIsBusy5_data() { addSeveral(4); }
    void severalWhileTheHostIsBusy5() { doSeveral(); }
    void severalWhileTheHostIsBusy6_data() { addSeveral(5); }
    void severalWhileTheHostIsBusy6() { doSeveral(); }
    void severalWhileTheHostIsBusy7_data() { addSeveral(6); }
    void severalWhileTheHostIsBusy7() { doSeveral(); }
    void severalWhileTheHostIsBusy8_data() { addSeveral(7); }
    void severalWhileTheHostIsBusy8() { doSeveral(); }

    // Another program moves the outline while two nodes are on their way.
    void nodesMovedByAnotherProgramMeanwhile_data() {
        QTest::addColumn<QJsonArray>("by");
        QTest::newRow("away") << QJsonArray{100, 100};
        // The node beside it is then where the second one was.
        QTest::newRow("onto the next node") << QJsonArray{50, 0};
    }
    void nodesMovedByAnotherProgramMeanwhile() {
        QFETCH(const QJsonArray, by);
        Workshop shop(1);
        shop.click({10, 25});
        action(shop.window, "Edit Nodes")->trigger();
        QVERIFY(shop.settles());
        shop.click({10, 10});
        QVERIFY(shop.settles());
        QTest::qWait(100);
        const auto nodes = [&] {
            const auto view = shop.project().view();
            std::vector<geom::Vec2> all;
            for (const geom::Segment& each :
                 view->sheets[0].layers[0].drawables[0]->contours[0].segments())
                all.push_back(each.start());
            return all;
        };
        const std::vector<geom::Vec2> before = nodes();
        shop.messages.clear();
        std::int64_t order = 0;
        const auto drag = [&](geom::Vec2 from, geom::Vec2 to) {
            shop.press(from);
            shop.go((from + to) * 0.5);
            shop.go(to);
            shop.release(to);
        };
        {
            const Hold hold(shop);
            drag({10, 10}, {5, 0});
            order = shop.agent->sendCommand("transform.move", obj({{"objects", "v1"}, {"by", by}}));
            drag({10, 40}, {5, 60});
        }
        QVERIFY(until([&] {
            shop.agent->pump();
            return shop.agent->replies.contains(order);
        }));
        for (int i = 0; i < 3; ++i) {
            QVERIFY(shop.settles());
            QTest::qWait(200);
        }
        const std::vector<geom::Vec2> after = nodes();
        QCOMPARE(after.size(), before.size());
        // What was moved: the one that went first, and the other one or none.
        const geom::Vec2 moved{by[0].toDouble(), by[1].toDouble()};
        QString told;
        for (std::size_t i = 0; i < after.size(); ++i) {
            const geom::Vec2 off = after[i] - before[i] - moved;
            told += str("%1 %2 by %3 %4, ").arg(before[i].x).arg(before[i].y).arg(off.x).arg(off.y);
        }
        if (qEnvironmentVariableIsSet("REVIEW_TELLS"))
            qInfo().noquote() << told << shop.messages;
        for (std::size_t i = 0; i < after.size(); ++i)
            if (before[i].x > 50)
                QVERIFY2(geom::distance(after[i] - before[i], moved) < 1e-6, qPrintable(told));
        const auto second = std::ranges::find_if(
            before, [](geom::Vec2 p) { return geom::distance(p, {10, 40}) < 1e-6; });
        QVERIFY(second != before.end());
        const geom::Vec2 at = after[static_cast<std::size_t>(second - before.begin())];
        QVERIFY2(geom::distance(at, *second + moved) > 1e-6 || !shop.messages.empty(),
                 qPrintable(told));
    }

    // What is too small to be shown is done all the same, or the window says why not.
    void cornersTooSmallToShow_data() {
        QTest::addColumn<QString>("tool");
        QTest::addColumn<QString>("number");
        QTest::addColumn<QString>("command");
        QTest::addColumn<double>("rise");
        const auto add = [](const char* name, const char* tool, const char* number,
                            const char* command, double rise) {
            QTest::newRow(name) << str(tool) << str(number) << str(command) << rise;
        };
        add("rounded, nearly straight", "Round Corners...", "0.005", "corner.fillet", 1.5);
        add("bevelled, nearly straight", "Bevel Corners...", "0.00005", "corner.chamfer", 1.5);
        add("rounded, right angle", "Round Corners...", "0.000003", "corner.fillet", 50);
        for (const char* size : {"0.0000001", "0.0000005", "0.000001", "0.0000015", "0.000005",
                                 "0.00001", "0.0001", "0.01"}) {
            add(qPrintable(str("rounded with ") + str(size)), "Round Corners...", size,
                "corner.fillet", 50);
            add(qPrintable(str("bevelled with ") + str(size)), "Bevel Corners...", size,
                "corner.chamfer", 50);
        }
        add("bevelled, right angle", "Bevel Corners...", "0.000002", "corner.chamfer", 50);
    }
    void cornersTooSmallToShow() {
        QFETCH(const QString, tool);
        QFETCH(const QString, number);
        QFETCH(const QString, command);
        QFETCH(const double, rise);
        Workshop shop(0);
        const QJsonArray points{QJsonArray{100, 100}, QJsonArray{150, 100},
                                QJsonArray{rise > 10 ? 150.0 : 200.0, 100 + rise}};
        QCOMPARE(run(shop.project(), "draw.polyline", obj({{"on", "l1"}, {"points", points}})),
                 QString());
        QVERIFY(shop.settles());
        const auto segments = [&] {
            const auto view = shop.project().view();
            return view->sheets[0].layers[0].drawables[0]->contours[0].segments().size();
        };
        QCOMPARE(segments(), std::size_t(2));
        // What the command itself makes of it.
        const bool isRound = command == u"corner.fillet";
        const QString refused = run(shop.project(), command.toUtf8().constData(),
                                    obj({{"objects", "v1"},
                                         {"segments", QJsonArray{1}},
                                         {isRound ? "radius" : "distance", number.toDouble()}}));
        QVERIFY(shop.settles());
        const bool isDoneByCommand = segments() == 3;
        if (isDoneByCommand)
            action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return segments() == 2; }));
        QVERIFY(shop.settles());
        action(shop.window, tool.toUtf8().constData())->trigger();
        for (QLineEdit* one : shop.window.project(0)->findChildren<QLineEdit*>(str("number")))
            if (!one->parentWidget()->isHidden())
                one->setText(number);
        shop.messages.clear();
        shop.go({150, 100});
        shop.click({150, 100});
        QVERIFY(shop.settles());
        QTest::qWait(200);
        if (qEnvironmentVariableIsSet("REVIEW_TELLS"))
            qInfo().noquote() << "command:" << isDoneByCommand << refused
                              << "click:" << (segments() == 3) << shop.messages;
        QVERIFY2(segments() == 3 || !shop.messages.join(QString()).trimmed().isEmpty(),
                 "Nothing was done, and nothing was said");
        QCOMPARE(segments() == 3, isDoneByCommand);
    }

    // Numbers are an order like any other.
    void numbersBehindTheClose() {
        Workshop shop(1);
        shop.agent.reset();
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("p.hbl")}})), QString());
        shop.click({10, 25});
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        action(shop.window, "Transform Tool")->trigger();
        QVERIFY(shop.settles());
        auto* turn = shop.window.project(0)->findChild<QPushButton*>(str("mirrorSides"));
        QVERIFY(turn);
        QVERIFY(until([&] { return turn->isEnabled(); }));
        shop.messages.clear();
        {
            const Hold hold(shop);
            action(shop.window, "Close Project")->trigger();
            QVERIFY(until([&] { return shop.project().state() == ProjectClient::State::Closing; }));
            turn->click();
        }
        QVERIFY(until([&] { return !shop.window.project(0) || openQuestion(shop.window); }));
        QVERIFY2(shop.window.project(0) || !shop.messages.empty(), "It closed without a word");
    }

    // The button is pressed again at once, when the question has come back with what is new.
    void dontSaveTwiceAtOnce_data() {
        QTest::addColumn<bool>("staysThere");
        QTest::newRow("the visitor is still there") << true;
        QTest::newRow("the visitor has left") << false;
    }
    void dontSaveTwiceAtOnce() {
        QFETCH(const bool, staysThere);
        Workshop shop(1);
        const auto path = *ProjectPath::readUntitled(shop.project().path());
        shop.agent.reset();
        QVERIFY(until([&] { return shop.project().others().empty(); }));
        action(shop.window, "Close Project")->trigger();
        const QPointer<QMessageBox> first = question(shop.window);
        QVERIFY(first);
        shop.agent = join(path);
        QVERIFY(shop.agent);
        QVERIFY(shop.isDoneUnseen(
            "draw.rectangle",
            obj({{"on", "l1"}, {"corner", QJsonArray{200, 10}}, {"size", QJsonArray{50, 30}}})));
        if (!staysThere)
            shop.agent.reset();
        QTest::qSleep(200);
        QVERIFY(ReviewWindowOlder::press(first, "Don't Save"));
        QVERIFY(until([&] {
            return !shop.window.project(0) || (!first && openQuestion(shop.window)) ||
                   (openQuestion(shop.window) && openQuestion(shop.window) != first);
        }));
        QVERIFY(shop.window.project(0));
        QVERIFY(ReviewWindowOlder::press(openQuestion(shop.window), "Don't Save"));
        QVERIFY2(!QTest::qWaitFor([&] { return !shop.window.project(0); }, 4000),
                 "Closed, and the change is thrown away");
    }

    // "Close Without It" was about what was half done then.
    void halfDoneBehindTheCloseWithoutIt() {
        Workshop shop(1);
        shop.agent.reset();
        action(shop.window, "Line")->trigger();
        for (const double x : {200.0, 240.0}) {
            shop.go({x, 200});
            shop.click({x, 200});
        }
        QVERIFY(shop.settles());
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("p.hbl")}})), QString());
        QCOMPARE(run(shop.project(), "layer.add", obj({{"sheet", "s1"}, {"name", "Holes"}})),
                 QString());
        QVERIFY(shop.settles());
        action(shop.window, "Close Project")->trigger();
        QVERIFY(ReviewWindowOlder::press(question(shop.window), "Close Without It"));
        QPointer<QMessageBox> save;
        QVERIFY(until([&] {
            save = question(shop.window);
            return save && save->text().startsWith(str("Save the changes"));
        }));
        {
            const Hold hold(shop);
            QVERIFY(ReviewWindowOlder::press(save, "Save"));
            QVERIFY(until([&] { return shop.project().state() == ProjectClient::State::Closing; }));
            shop.go({280, 230});
            shop.click({280, 230});
        }
        QVERIFY(until([&] { return !shop.window.project(0) || openQuestion(shop.window); }));
        QVERIFY2(shop.window.project(0), "It closed, and nobody was asked about the new point");
        QMessageBox* const box = question(shop.window);
        QVERIFY(box);
        QVERIFY2(box->text().startsWith(str("What you are drawing")), qPrintable(box->text()));
    }

    // An agent comes while the question is open, changes something and leaves again.
    void changedWhileTheClosingAsks_data() {
        QTest::addColumn<bool>("isAtOnce");
        QTest::newRow("read before the answer") << false;
        QTest::newRow("just before the answer") << true;
    }
    void changedWhileTheClosingAsks() {
        QFETCH(const bool, isAtOnce);
        Workshop shop(1);
        const auto path = *ProjectPath::readUntitled(shop.project().path());
        shop.agent.reset();
        QVERIFY(until([&] { return shop.project().others().empty(); }));
        action(shop.window, "Close Project")->trigger();
        QPointer<QMessageBox> box = question(shop.window);
        QVERIFY(box);
        const QString before = box->text();
        QVERIFY2(before.startsWith(u"Save the changes to"), qPrintable(before));
        {
            const auto agent = join(path);
            QVERIFY(agent);
            QVERIFY(agent
                        ->command("draw.rectangle", obj({{"on", "l1"},
                                                         {"corner", QJsonArray{200, 10}},
                                                         {"size", QJsonArray{50, 30}}}))
                        .contains(str("value")));
        }
        QVERIFY(until([&] { return objectsIn(shop.project()) == 2; }));
        QVERIFY(until([&] { return shop.project().others().empty(); }));
        QVERIFY(box);
        QVERIFY2(box->text().contains(u"has been changed since this was first asked.") &&
                     box->text().endsWith(before),
                 qPrintable(box->text()));
        if (isAtOnce) {
            // Nobody can have read that yet.
            QVERIFY(ReviewWindowOlder::press(box, "Don't Save"));
            QVERIFY(until([&] { return !box; }));
            box = question(shop.window);
            QVERIFY(box);
            QVERIFY(box->text().contains(u"has been changed since this was first asked."));
        }
        QTest::qWait(1100);
        QVERIFY(ReviewWindowOlder::press(box, "Don't Save"));
        QVERIFY(until([&] { return shop.window.project(0) == nullptr; }));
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
        const Process host(pidOf(shop.project().path()));
        QVERIFY(host.hold());
        action(shop.window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(shop.window, file("b.svg")));
        QTest::qWait(100);
        shop.agent.reset();
        QVERIFY(host.kill());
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
        QVERIFY(hobel::test::letWriteInto(file("closed"), false));
        QVERIFY(QFile::setPermissions(file("fixed.svg"), QFile::ReadOwner));
        const auto open =
            qScopeGuard([&] { (void)hobel::test::letWriteInto(file("closed"), true); });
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

    // Closing while the window asks about an export. What is answered then is still done, and the
    // project is only gone after that.
    void closesBehindAnExport_data() {
        QTest::addColumn<QString>("answer");
        QTest::addColumn<bool>("isSlow");
        for (const char* answer : {"Overwrite", "Choose Another Name...", "Cancel"}) {
            QTest::addRow("%s", answer) << str(answer) << false;
            QTest::addRow("%s, late", answer) << str(answer) << true;
        }
    }
    void closesBehindAnExport() {
        QFETCH(const QString, answer);
        QFETCH(const bool, isSlow);
        write("a.svg", "mine");
        Workshop shop(1);
        shop.agent.reset();
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("p.hbl")}})), QString());
        action(shop.window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(shop.window, file("a.svg")));
        QPointer<QMessageBox> box = question(shop.window);
        QVERIFY(box && box->text().contains(str("already")));
        shop.window.close();
        QTest::qWait(isSlow ? 1500 : 100);
        QVERIFY(box && box->isVisible());
        QVERIFY(ReviewWindowOlder::press(box, qPrintable(answer)));
        if (answer.startsWith(str("Choose"))) {
            QTest::qWait(1500);
            QVERIFY2(shop.window.findChild<QFileDialog*>(),
                     "The project went, and the name with it");
            QVERIFY(chooseFile(shop.window, file("b.svg")));
            QVERIFY(until([&] { return contentOf("b.svg").contains("</svg>"); }));
            QCOMPARE(contentOf("a.svg"), QByteArray("mine"));
        } else if (answer == str("Overwrite")) {
            const bool isDone =
                QTest::qWaitFor([&] { return contentOf("a.svg").contains("</svg>"); }, 5000);
            QVERIFY2(isDone, qPrintable(shop.messages.join(u'|')));
        } else {
            QVERIFY(until([&] { return !shop.window.isVisible(); }));
            QCOMPARE(contentOf("a.svg"), QByteArray("mine"));
        }
    }

    // The same while it asks about a save. Nothing of the project may be lost by it.
    void closesBehindASave_data() {
        QTest::addColumn<QString>("answer");
        for (const char* answer : {"Overwrite", "Save As...", "Cancel"})
            QTest::newRow(answer) << str(answer);
    }
    void closesBehindASave() {
        QFETCH(const QString, answer);
        Workshop shop(1);
        shop.agent.reset();
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("p.hbl")}})), QString());
        QVERIFY(draw(shop.window, 0, 200));
        write("p.hbl", "of another program");
        action(shop.window, "Save")->trigger();
        QPointer<QMessageBox> box = question(shop.window);
        QVERIFY(box && box->text().contains(str("another program")));
        shop.window.close();
        QTest::qWait(100);
        QVERIFY(box && box->isVisible());
        QVERIFY(ReviewWindowOlder::press(box, qPrintable(answer)));
        QTest::qWait(1500);
        QStringList asked;
        for (const QMessageBox* one : shop.window.findChildren<QMessageBox*>())
            if (one->isVisible())
                asked << one->text();
        if (answer == str("Overwrite")) {
            // Whatever closing asks, what was chosen first is done.
            if (!asked.isEmpty())
                (void)ReviewWindowOlder::press(question(shop.window), "Cancel");
            QTest::qWait(1500);
            QVERIFY(contentOf("p.hbl") != "of another program");
            QVERIFY2(asked.isEmpty(), qPrintable(asked.join(u'|')));
            QVERIFY(!shop.window.isVisible());
        } else if (answer == str("Cancel")) {
            QCOMPARE(asked.size(), 1);
            QVERIFY(asked[0].startsWith(str("Save the changes")));
        } else {
            QVERIFY(shop.window.findChild<QFileDialog*>());
            QVERIFY2(asked.isEmpty(), qPrintable(asked.join(u'|')));
        }
    }

    // Which layer is the one above depends on the move of a layer just before.
    void movesALayerThenAnObject_data() {
        QTest::addColumn<bool>("isAtOnce");
        QTest::newRow("at once") << true;
        QTest::newRow("later") << false;
    }
    void movesALayerThenAnObject() {
        QFETCH(const bool, isAtOnce);
        Workshop shop(1);
        for (const char* name : {"2", "3"})
            (void)shop.agent->command("layer.add", obj({{"sheet", "s1"}, {"name", name}}));
        const Lists lists{shop};
        QVERIFY(until([&] { return lists.names("layers").size() == 3; }));
        QVERIFY(shop.settles());
        shop.click({10, 25});
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        QVERIFY(shop.settles());
        lists.choose("layers", 0);
        QTest::keyClick(&lists.list("layers"), Qt::Key_Down, Qt::AltModifier);
        if (!isAtOnce)
            QVERIFY(shop.settles());
        action(shop.window, "Move to Layer Above")->trigger();
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        const auto& layers = shop.project().view()->sheets[0].layers;
        QCOMPARE(layers[1].name, str("3"));
        QVERIFY(layers[0].drawables.empty());
        QCOMPARE(layers[1].drawables.size(), std::size_t(1));
    }

    // Another program has deleted what was to come to the front. Subtract would cut with
    // another object then than the one that was meant.
    void cutsNothingAfterARefusal() {
        Workshop shop(0);
        for (int i = 0; i < 3; ++i)
            (void)shop.agent->command("draw.rectangle",
                                      obj({{"on", str("l1")},
                                           {"corner", QJsonArray{10 + 20 * i, 10 + 20 * i}},
                                           {"size", QJsonArray{200, 100}}}));
        QVERIFY(shop.settles());
        shop.click({10, 60});
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        QVERIFY(shop.settles());
        QVERIFY(shop.isDoneUnseen("arrange.delete", obj({{"objects", str("v1")}})));
        action(shop.window, "Bring to Front")->trigger();
        shop.click({30, 80});
        shop.click({50, 100}, Qt::ShiftModifier);
        QCOMPARE(shop.selected(), QStringList({str("v2"), str("v3")}));
        action(shop.window, "Subtract...")->trigger();
        auto* apply = shop.window.findChild<PathPanel*>()->findChild<QPushButton*>(str("apply"));
        QVERIFY(apply->isEnabled());
        apply->click();
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(2));
        QVERIFY2(shop.messages.join(u'|').contains(str("left out too")),
                 qPrintable(shop.messages.join(u'|')));
    }

    // Closing waits for an export, and the person saves as long as the window still takes it.
    void savesBehindAClose() {
        Workshop shop(1);
        shop.agent.reset();
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("p.hbl")}})), QString());
        QVERIFY(draw(shop.window, 0, 200));
        const QByteArray before = contentOf("p.hbl");
        {
            const Hold hold(shop);
            action(shop.window, "Export Sheet...")->trigger();
            QVERIFY(chooseFile(shop.window, file("a.svg")));
            action(shop.window, "Close Project")->trigger();
            QTest::qWait(100);
            QVERIFY(action(shop.window, "Save")->isEnabled());
            action(shop.window, "Save")->trigger();
        }
        QTest::qWait(1500);
        const auto boxes = shop.window.findChildren<QMessageBox*>();
        for (QMessageBox* box : boxes)
            (void)ReviewWindowOlder::press(box, "Cancel");
        QTest::qWait(1500);
        QVERIFY(contentOf("a.svg").contains("</svg>"));
        QVERIFY2(contentOf("p.hbl") != before || !shop.messages.last().endsWith(str("a.svg.")),
                 "It was not saved, and nothing says so");
    }

    // The same with a change. All was saved until then, so closing has nothing to ask about but it.
    void changesBehindAClose() {
        Workshop shop(2);
        shop.agent.reset();
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("p.hbl")}})), QString());
        shop.click({10, 25});
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        QTest::qWait(300);
        {
            const Hold hold(shop);
            action(shop.window, "Export Sheet...")->trigger();
            QVERIFY(chooseFile(shop.window, file("a.svg")));
            action(shop.window, "Close Project")->trigger();
            QTest::qWait(100);
            QVERIFY(action(shop.window, "Delete")->isEnabled());
            action(shop.window, "Delete")->trigger();
            QTest::qWait(100);
        }
        QTest::qWait(1500);
        const bool isAsked = shop.window.findChild<QMessageBox*>() != nullptr;
        QVERIFY2(isAsked || shop.window.project(0),
                 "It closed, and nobody was asked about the change");
        for (QMessageBox* box : shop.window.findChildren<QMessageBox*>())
            (void)ReviewWindowOlder::press(box, "Cancel");
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
    }

    // Given between the question to the host whether it may close and its answer that something is
    // unsaved. "Save" is about that change too.
    void changesWhileTheHostIsAsked() {
        Workshop shop(2);
        shop.agent.reset();
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("p.hbl")}})), QString());
        shop.click({10, 25});
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        QVERIFY(draw(shop.window, 0, 200));
        QVERIFY(shop.settles());
        shop.click({10, 25});
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        QTest::qWait(300);
        const QByteArray before = contentOf("p.hbl");
        {
            const Hold hold(shop);
            QAction* remove = action(shop.window, "Delete");
            action(shop.window, "Close Project")->trigger();
            QVERIFY(remove->isEnabled());
            remove->trigger();
        }
        QPointer<QMessageBox> box;
        QVERIFY(until([&] { return (box = question(shop.window)) != nullptr; }));
        QVERIFY(box->text().startsWith(str("Save the changes")));
        // The question does not wait for the picture, but for what was given before it.
        const std::int64_t known = shop.project().seen();
        QVERIFY(until([&] { return objectsIn(shop.project()) == 2; }));
        QCOMPARE(shop.project().view()->revision, known);
        QVERIFY(box);
        QVERIFY(ReviewWindowOlder::press(box, "Save"));
        QVERIFY(until([&] { return !shop.window.project(0); }));
        QVERIFY(contentOf("p.hbl") != before);
    }

    // What the project does not know of yet is not lost without a question either.
    void halfDoneAtClose_data() {
        QTest::addColumn<QString>("tool");
        QTest::addColumn<int>("clicks");
        QTest::addColumn<QString>("words");
        QTest::addColumn<QString>("then");
        QTest::addColumn<QString>("asked"); // nothing if it just closes
        const QString drawn = str("What you are drawing");
        const QString written = str("The text you have written");
        QTest::newRow("a first point") << str("Curve") << 1 << QString() << QString() << QString();
        QTest::newRow("three points") << str("Curve") << 3 << QString() << QString() << drawn;
        QTest::newRow("three points, quit")
            << str("Curve") << 3 << QString() << str("quit") << drawn;
        QTest::newRow("an arc without its bend")
            << str("Arc") << 2 << QString() << QString() << drawn;
        QTest::newRow("no text") << str("Text") << 0 << QString() << QString() << QString();
        QTest::newRow("spaces") << str("Text") << 0 << str("  ") << QString() << QString();
        QTest::newRow("a text") << str("Text") << 0 << str("Ab") << QString() << written;
        QTest::newRow("a text, quit") << str("Text") << 0 << str("Ab") << str("quit") << written;
        QTest::newRow("a text, tool left")
            << str("Text") << 0 << str("Ab") << str("leave") << written;
        QTest::newRow("a text, host asked")
            << str("Text") << 0 << str("Ab") << str("late") << written;
        QTest::newRow("a text, host asked, quit")
            << str("Text") << 0 << str("Ab") << str("late quit") << written;
        // One point alone is nothing to lose. The canvas takes one more once the host is asked.
        QTest::newRow("a second point, host asked")
            << str("Curve") << 2 << QString() << str("late") << drawn;
        QTest::newRow("a text, host gone")
            << str("Text") << 0 << str("Ab") << str("gone") << written;
        QTest::newRow("three points, host gone")
            << str("Curve") << 3 << QString() << str("gone") << drawn;
        QTest::newRow("a first point, host gone")
            << str("Curve") << 1 << QString() << str("gone") << QString();
        QTest::newRow("a placed text") << str("Text") << 1 << str("Ab") << QString() << QString();
    }
    void halfDoneAtClose() {
        QFETCH(const QString, tool);
        QFETCH(const int, clicks);
        QFETCH(const QString, words);
        QFETCH(const QString, then);
        QFETCH(const QString, asked);
        const bool isLate = then.startsWith(u"late");
        Workshop shop(1);
        shop.agent.reset();
        action(shop.window, qPrintable(tool))->trigger();
        const auto write = [&] {
            auto* text = shop.window.findChild<QPlainTextEdit*>(str("text"));
            if (text && !words.isEmpty())
                QTest::keyClicks(text, words);
        };
        const auto click = [&](int from, int to) {
            for (int i = from; i < to; ++i) {
                // A move lets the canvas hear of the closing, and from then on it takes no point.
                if (!isLate)
                    shop.go({200.0 + 40 * i, 200.0 + 30 * (i % 2)});
                shop.click({200.0 + 40 * i, 200.0 + 30 * (i % 2)});
            }
        };
        if (!isLate) {
            write();
            if (tool == u"Text" && clicks > 0)
                QVERIFY(until([&] { return shop.canvas().drawing()->letters().has_value(); }));
        }
        click(0, isLate ? clicks - 1 : clicks);
        if (then == u"leave")
            action(shop.window, "Select")->trigger();
        QVERIFY(shop.settles());
        // Nothing else is unsaved.
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("p.hbl")}})), QString());
        QVERIFY(shop.settles());
        if (then == u"gone") {
            QVERIFY(killHost(shop.window.project(0)));
            QTest::qWait(300);
        }
        const auto close = [&] {
            if (then.endsWith(u"quit"))
                shop.window.close();
            else
                action(shop.window, "Close Project")->trigger();
        };
        if (isLate) {
            const Hold hold(shop);
            close();
            click(std::max(clicks - 1, 0), clicks); // at once, for soon the canvas takes no more
            write();
        } else {
            close();
        }
        if (asked.isEmpty()) {
            QVERIFY(until([&] { return !shop.window.project(0) || openQuestion(shop.window); }));
            QVERIFY(!shop.window.project(0));
            return;
        }
        // Return must not throw it away.
        QPointer<QMessageBox> box = question(shop.window);
        QVERIFY(box);
        QVERIFY2(box->text().startsWith(asked), qPrintable(box->text()));
        QCOMPARE(box->defaultButton()->text().remove(u'&'), str("Cancel"));
        QVERIFY(ReviewWindowOlder::press(box, "Cancel"));
        QTest::qWait(1500);
        QVERIFY(shop.window.project(0));
        QVERIFY(!openQuestion(shop.window));
        // The host had closed the project, and it is opened again.
        if (isLate)
            QVERIFY(until([&] {
                return shop.window.project(0)->client().view() && shop.canvas().drawing();
            }));
        if (then == u"leave")
            action(shop.window, "Text")->trigger();
        if (then == u"gone")
            QVERIFY(comesBack(shop));
        const Drawing* drawing = shop.canvas().drawing();
        QVERIFY(drawing);
        QVERIFY(drawing->hasWork());
        if (!words.isEmpty())
            QCOMPARE(drawing->lettering().text, words);
        if (isLate && !words.isEmpty())
            QCOMPARE(shop.window.findChild<QPlainTextEdit*>(str("text"))->toPlainText(), words);
        close();
        box = question(shop.window);
        QVERIFY(box);
        QVERIFY(ReviewWindowOlder::press(box, "Close Without It"));
        QVERIFY(until([&] { return !shop.window.project(0); }));
    }

    void changedTextAtClose_data() {
        QTest::addColumn<bool>("isLate"); // while the host is asked, which then closes it
        QTest::addColumn<bool>("isGone"); // the host, which was killed
        QTest::newRow("before") << false << false;
        QTest::newRow("host asked") << true << false;
        QTest::newRow("host gone") << false << true;
    }
    void changedTextAtClose() {
        QFETCH(const bool, isLate);
        QFETCH(const bool, isGone);
        Workshop shop(0);
        shop.agent.reset();
        const auto text = [&] {
            const auto* panel = shop.window.findChild<ShapePanel*>();
            return panel ? panel->findChild<QPlainTextEdit*>(str("text")) : nullptr;
        };
        const auto placed = obj({{"on", shop.project().view()->sheets[0].activeLayer},
                                 {"at", QJsonArray{300, 200}},
                                 {"text", str("Ab")},
                                 {"family", str("DejaVu Sans")},
                                 {"em", 40}});
        QCOMPARE(run(shop.project(), "draw.text", placed), QString());
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("p.hbl")}})), QString());
        QVERIFY(shop.settles());
        shop.key(Qt::Key_A, Qt::ControlModifier);
        QVERIFY(until([&] { return shop.selected().size() == 1; }));
        QMetaObject::invokeMethod(&shop.canvas(), "openAsked");
        QVERIFY(until([&] { return text() && text()->toPlainText() == str("Ab"); }));
        if (isLate) {
            const Hold hold(shop);
            action(shop.window, "Close Project")->trigger();
            text()->setPlainText(str("Abc"));
        } else {
            text()->setPlainText(str("Abc"));
            if (isGone)
                QVERIFY(killHost(shop.window.project(0)));
            action(shop.window, "Close Project")->trigger();
        }
        QPointer<QMessageBox> box = question(shop.window);
        QVERIFY(box);
        const QString asked =
            isGone ? str("The text you have written") : str("The text you have changed");
        QVERIFY2(box->text().startsWith(asked), qPrintable(box->text()));
        QVERIFY(ReviewWindowOlder::press(box, "Cancel"));
        QTest::qWait(200);
        if (isGone)
            QVERIFY(comesBack(shop));
        if (isLate || isGone) {
            // The project is opened again, and there the shape is not selected.
            QVERIFY(until([&] { return shop.window.project(0)->client().view() != nullptr; }));
            action(shop.window, "Text")->trigger();
            const auto* written = shop.window.findChild<QPlainTextEdit*>(str("text"));
            QVERIFY(written);
            QCOMPARE(written->toPlainText(), str("Abc"));
            return;
        }
        QCOMPARE(text()->toPlainText(), str("Abc"));
        // As it was before, so there is nothing to ask.
        text()->setPlainText(str("Ab"));
        action(shop.window, "Close Project")->trigger();
        QVERIFY(until([&] { return !shop.window.project(0) || openQuestion(shop.window); }));
        QVERIFY(!shop.window.project(0));
    }

    // Two texts are on their way when the host is killed. Neither is in the recovery data.
    void waitingTextsWhenTheHostIsGone() {
        for (const bool isClosed : {false, true}) {
            QSettings().remove(str("draw"));
            Workshop shop(1);
            shop.agent.reset();
            QVERIFY(shop.settles());
            action(shop.window, "Text")->trigger();
            const auto box = [&] { return shop.window.findChild<QPlainTextEdit*>(str("text")); };
            const auto place = [&](const char* words, double x) {
                box()->setPlainText(str(words));
                shop.click({x, 200});
            };
            {
                const Hold hold(shop);
                place("Ab", 100);
                place("Cd", 200);
                QCOMPARE(box()->toPlainText(), QString());
                QVERIFY(killHost(shop.window.project(0)));
            }
            if (isClosed) {
                action(shop.window, "Close Project")->trigger();
                QPointer<QMessageBox> asked = question(shop.window);
                QVERIFY(asked);
                QVERIFY2(asked->text().startsWith(str("The text you have written")),
                         qPrintable(asked->text()));
                QVERIFY(ReviewWindowOlder::press(asked, "Cancel"));
            }
            QVERIFY(comesBack(shop));
            QCOMPARE(objectsIn(shop.project()), std::size_t(1));
            QVERIFY(box());
            QCOMPARE(box()->toPlainText(), str("Ab"));
            QVERIFY(until([&] { return shop.canvas().drawing()->letters().has_value(); }));
            shop.click({100, 200});
            QVERIFY(until([&] { return objectsIn(shop.project()) == 2; }));
            QVERIFY(until([&] { return box()->toPlainText() == str("Cd"); }));
        }
    }

    // Sent, and the host dies without a word about it. What is on its way counts as not done.
    void curveWithoutAnAnswer() {
        Workshop shop(1);
        shop.agent.reset();
        QVERIFY(shop.settles());
        action(shop.window, "Curve")->trigger();
        for (const geom::Vec2 point : {geom::Vec2{100, 200}, {140, 230}, {180, 200}}) {
            shop.go(point);
            shop.click(point);
        }
        {
            const Hold hold(shop);
            shop.key(Qt::Key_Return);
            QVERIFY(!shop.canvas().drawing()->hasWork());
            QVERIFY(killHost(shop.window.project(0)));
        }
        QVERIFY(comesBack(shop));
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
        QVERIFY(shop.canvas().drawing());
        QVERIFY(shop.canvas().drawing()->hasWork());
        shop.key(Qt::Key_Return);
        QVERIFY(until([&] { return objectsIn(shop.project()) == 2; }));
    }

    // The mouse is still moving something when the project is closed from the keyboard.
    void closedDuringADrag() {
        Workshop shop(1);
        shop.agent.reset();
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("p.hbl")}})), QString());
        QVERIFY(shop.settles());
        const QByteArray before = contentOf("p.hbl");
        shop.canvas().setSnapping(false);
        shop.press({10, 25});
        shop.go({60, 60});
        shop.go({110, 125});
        action(shop.window, "Close Project")->trigger();
        QTest::qWait(200);
        QVERIFY(shop.window.project(0));
        shop.release({110, 125});
        QPointer<QMessageBox> box = question(shop.window);
        QVERIFY(box);
        QVERIFY2(box->text().startsWith(str("Save the changes")), qPrintable(box->text()));
        QVERIFY(ReviewWindowOlder::press(box, "Save"));
        QVERIFY(until([&] { return !shop.window.project(0); }));
        QVERIFY(contentOf("p.hbl") != before);
    }

    // The host stops while the window asks about one export and another one waits to be asked
    // about.
    void hostEndsBehindQuestions() {
        write("a.svg", "mine");
        write("b.svg", "mine too");
        Workshop shop(1);
        for (const char* name : {"a.svg", "b.svg"}) {
            action(shop.window, "Export Sheet...")->trigger();
            QVERIFY(chooseFile(shop.window, file(name)));
        }
        QVERIFY(shop.settles());
        QVERIFY(question(shop.window));
        shop.agent.reset();
        shop.messages.clear();
        QVERIFY(killHost(shop.window.project(0)));
        QTest::qWait(300);
        QVERIFY(shop.window.findChildren<QMessageBox*>().isEmpty());
        const QString said = shop.messages.join(u'|');
        QVERIFY2(said.contains(str("a.svg was not exported")), qPrintable(said));
        QVERIFY2(said.contains(str("b.svg was not exported")), qPrintable(said));
    }

    // A curve of three points; without the last key it is left half done.
    static void curve(Workshop& shop, double x, bool isMade) {
        for (const geom::Vec2 point : {geom::Vec2{x, 200}, {x + 20, 230}, {x + 40, 200}}) {
            shop.go(point);
            shop.click(point);
        }
        if (isMade)
            shop.key(Qt::Key_Return);
    }

    // Curves that are sent when the host is killed. Each of them has to come back, one after the
    // other as texts do, or the window has to say that there were more.
    void curvesWithoutAnAnswer_data() {
        QTest::addColumn<int>("made");
        QTest::addColumn<QString>("then");
        QTest::newRow("one") << 1 << QString();
        QTest::newRow("two") << 2 << QString();
        QTest::newRow("one, and another begun") << 1 << str("begin");
        QTest::newRow("one, and the tool left") << 1 << str("leave");
    }
    void curvesWithoutAnAnswer() {
        QFETCH(const int, made);
        QFETCH(const QString, then);
        Workshop shop(1);
        shop.agent.reset();
        QVERIFY(shop.settles());
        action(shop.window, "Curve")->trigger();
        {
            const Hold hold(shop);
            for (int i = 0; i < made; ++i)
                curve(shop, 100 + 100 * i, true);
            if (then == u"begin")
                curve(shop, 400, false);
            else if (then == u"leave")
                action(shop.window, "Select")->trigger();
            QVERIFY(killHost(shop.window.project(0)));
        }
        QVERIFY(comesBack(shop));
        action(shop.window, "Curve")->trigger();
        const auto all = std::size_t(1 + made + (then == u"begin" ? 1 : 0));
        for (std::size_t n = objectsIn(shop.project()) + 1; n <= all; ++n) {
            if (!shop.canvas().drawing() || !shop.canvas().drawing()->hasWork())
                break;
            shop.key(Qt::Key_Return);
            QVERIFY(until([&] { return objectsIn(shop.project()) == n; }));
            QVERIFY(shop.settles());
        }
        QVERIFY2(objectsIn(shop.project()) == all || !shop.messages.isEmpty(),
                 "A curve is gone, and nothing says so");
    }

    // A line is chosen and words are begun for it when the host is killed. They stay, a click at
    // the dead project does nothing, and after Recover they go on the line.
    void wordsOnALineWhenTheHostDies_data() {
        QTest::addColumn<bool>("removed");
        QTest::newRow("line there") << false;
        QTest::newRow("line removed afterwards") << true;
    }
    void wordsOnALineWhenTheHostDies() {
        QFETCH(const bool, removed);
        QSettings().remove(str("draw"));
        Workshop shop(1);
        shop.agent.reset();
        QVERIFY(shop.settles());
        const doc::Id line = shop.project().view()->sheets[0].layers[0].drawables[0]->id;
        action(shop.window, "Text")->trigger();
        const auto words = [&] {
            const auto* text = shop.window.findChild<QPlainTextEdit*>(str("text"));
            return text ? text->toPlainText() : str("no field");
        };
        auto* place = shop.window.findChild<QComboBox*>(str("place"));
        QVERIFY(place);
        place->setCurrentIndex(1);
        emit place->activated(1);
        shop.window.findChild<QPlainTextEdit*>(str("text"))->setPlainText(str("one"));
        const auto isOnLine = [&] {
            return until([&] {
                const Drawing* drawing = shop.canvas().drawing();
                return drawing && drawing->line() && drawing->letters() &&
                       !drawing->lettersWanted();
            });
        };
        shop.go({31, 10});
        QVERIFY(isOnLine());
        QVERIFY(killHost(shop.window.project(0)));
        QVERIFY(shop.canvas().drawing());
        shop.go({40, 10});
        shop.click({40, 10});
        QVERIFY(shop.canvas().drawing());
        QCOMPARE(words(), str("one"));
        QVERIFY(comesBack(shop));
        QVERIFY(shop.settles());
        QVERIFY(shop.canvas().drawing());
        QCOMPARE(words(), str("one"));
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
        if (removed) {
            QCOMPARE(run(shop.project(), "arrange.delete", obj({{"objects", line}})), QString());
            QVERIFY(shop.settles());
            shop.click({40, 10});
            QVERIFY(shop.settles());
            QCOMPARE(objectsIn(shop.project()), std::size_t(0));
            QCOMPARE(words(), str("one"));
            return;
        }
        shop.go({40, 10});
        QVERIFY(isOnLine());
        shop.click({40, 10});
        QVERIFY(until([&] { return objectsIn(shop.project()) == 2; }));
        QCOMPARE(words(), QString());
    }

    // The changed text of a shape is sent, and the host is killed before it answers.
    void changedTextWithoutAnAnswer_data() {
        QTest::addColumn<QString>("then");
        QTest::newRow("host lives") << str("lives");
        QTest::newRow("stays") << QString();
        QTest::newRow("panel left") << str("leave");
        QTest::newRow("deselected") << str("none");
    }
    void changedTextWithoutAnAnswer() {
        QFETCH(const QString, then);
        QSettings().remove(str("draw"));
        Workshop shop(0);
        shop.agent.reset();
        const auto text = [&] {
            const auto* panel = shop.window.findChild<ShapePanel*>();
            return panel ? panel->findChild<QPlainTextEdit*>(str("text")) : nullptr;
        };
        const auto placed = obj({{"on", shop.project().view()->sheets[0].activeLayer},
                                 {"at", QJsonArray{300, 200}},
                                 {"text", str("Ab")},
                                 {"family", str("DejaVu Sans")},
                                 {"em", 40}});
        QCOMPARE(run(shop.project(), "draw.text", placed), QString());
        QVERIFY(shop.settles());
        const auto inProject = [&] {
            for (const auto& each : shop.project().view()->sheets[0].layers[0].drawables) {
                std::optional<QString> words;
                shop.project().command(str("query.get"), {{str("object"), each->id}},
                                       [&words](const ProjectClient::Outcome& outcome) {
                                           const auto* reply = std::get_if<QJsonObject>(&outcome);
                                           words = reply ? QString::fromUtf8(
                                                               QJsonDocument(*reply).toJson())
                                                         : str("no answer");
                                       });
                if (until([&] { return words.has_value(); }) && words->contains(str("\"Abc\"")))
                    return true;
            }
            return false;
        };
        QVERIFY(!inProject());
        shop.key(Qt::Key_A, Qt::ControlModifier);
        QVERIFY(until([&] { return shop.selected().size() == 1; }));
        QMetaObject::invokeMethod(&shop.canvas(), "openAsked");
        QVERIFY(until([&] { return text() && text()->toPlainText() == str("Ab"); }));
        text()->setPlainText(str("Abc"));
        auto* panel = shop.window.findChild<ShapePanel*>();
        QPushButton* change = nullptr;
        for (QPushButton* one : panel->findChildren<QPushButton*>())
            if (one->text().remove(u'&') == str("Change"))
                change = one;
        QVERIFY(change);
        QVERIFY(until([&] { return change->isEnabled(); }));
        if (then == u"lives") {
            change->click();
            QVERIFY(until(inProject));
            return;
        }
        {
            const Hold hold(shop);
            change->click();
            QTest::qWait(50);
            if (then == u"leave")
                action(shop.window, "Select")->trigger();
            else if (then == u"none")
                action(shop.window, "Select None")->trigger();
            QVERIFY(killHost(shop.window.project(0)));
        }
        QVERIFY(comesBack(shop));
        if (inProject())
            return;
        action(shop.window, "Text")->trigger();
        const auto* written = shop.window.findChild<QPlainTextEdit*>(str("text"));
        QVERIFY(written);
        QVERIFY2(written->toPlainText() == str("Abc") || !shop.messages.isEmpty(),
                 "The changed words are gone, and nothing says so");
    }

    // The box about what is not finished comes while the button is still down. It takes the
    // release, so that nothing ever ends the drag.
    void boxDuringADrag() {
        Workshop shop(1);
        shop.agent.reset();
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("p.hbl")}})), QString());
        QVERIFY(shop.settles());
        shop.canvas().setSnapping(false);
        shop.press({10, 25});
        shop.go({60, 60});
        shop.go({110, 125});
        action(shop.window, "Close Project")->trigger();
        QPointer<QMessageBox> box = question(shop.window);
        QVERIFY(box);
        // As the mouse does it: through the window, which the box keeps from hearing it.
        QTest::mouseRelease(shop.window.windowHandle(), Qt::LeftButton, {},
                            shop.canvas().mapTo(&shop.window, shop.at({110, 125})));
        QTest::qWait(200);
        if (box && box->isVisible() && box->text().startsWith(str("What you asked for last")))
            QVERIFY(ReviewWindowOlder::press(box, "Cancel"));
        shop.go({120, 125}); // with no button down
        action(shop.window, "Close Project")->trigger();
        QVERIFY(until([&] { return !shop.window.project(0) || openQuestion(shop.window); }));
        for (const QMessageBox* one : shop.window.findChildren<QMessageBox*>())
            QVERIFY2(!one->isVisible() || !one->text().startsWith(str("What you asked for last")),
                     "It waits for a button that nobody holds");
    }

    // Closing ends a drag that goes on and on, where the mouse is. What it did is there, asked
    // about, and can be undone.
    void dragThatOutlastsTheClosing() {
        Workshop shop(1);
        shop.agent.reset();
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("p.hbl")}})), QString());
        QVERIFY(shop.settles());
        const auto bounds = [&] {
            return shop.project().view()->sheets[0].layers[0].drawables[0]->contours[0].bounds();
        };
        const geom::Bounds before = bounds();
        shop.canvas().setSnapping(false);
        shop.press({10, 25});
        shop.go({60, 60});
        shop.go({110, 125});
        action(shop.window, "Close Project")->trigger();
        QPointer<QMessageBox> box = question(shop.window);
        QVERIFY(box);
        QVERIFY2(box->text().startsWith(str("Save the changes")), qPrintable(box->text()));
        shop.release({115, 125});
        QVERIFY(ReviewWindowOlder::press(box, "Cancel"));
        QVERIFY(shop.settles());
        QVERIFY(std::abs(bounds().min.x - before.min.x - 100) < 1);
        QVERIFY(std::abs(bounds().min.y - before.min.y - 100) < 1);
        // The next press is one like any other.
        shop.press({110, 125});
        shop.go({130, 125});
        shop.go({160, 125});
        shop.release({160, 125});
        QVERIFY(until([&] { return std::abs(bounds().min.x - before.min.x - 150) < 1; }));
        action(shop.window, "Undo")->trigger();
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return bounds() == before; }));
    }

    // A name is written, but not entered yet. It counts as it is, as after a click elsewhere.
    void nameBeingWrittenAtClose_data() {
        QTest::addColumn<QString>("list");
        QTest::addColumn<bool>("isQuit");
        QTest::newRow("layer, close") << str("layers") << false;
        QTest::newRow("layer, quit") << str("layers") << true;
        QTest::newRow("sheet, close") << str("sheets") << false;
        QTest::newRow("sheet, quit") << str("sheets") << true;
    }
    void nameBeingWrittenAtClose() {
        QFETCH(const QString, list);
        QFETCH(const bool, isQuit);
        const QByteArray which = list.toLatin1();
        Workshop shop(1);
        shop.agent.reset();
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("p.hbl")}})), QString());
        QVERIFY(shop.settles());
        const QByteArray before = contentOf("p.hbl");
        const Lists lists{shop};
        lists.list(which).editItem(lists.list(which).topLevelItem(0), 0);
        lists.type(which, "Other", false);
        if (isQuit)
            shop.window.close();
        else
            action(shop.window, "Close Project")->trigger();
        QVERIFY(until([&] { return !shop.window.project(0) || openQuestion(shop.window); }));
        QVERIFY2(shop.window.project(0) || contentOf("p.hbl") != before,
                 "It closed, and nobody was asked about the name");
        QPointer<QMessageBox> box = question(shop.window);
        QVERIFY(box);
        if (!isQuit)
            QVERIFY2(box->text().startsWith(str("Save the changes")), qPrintable(box->text()));
        QVERIFY(ReviewWindowOlder::press(box, "Cancel"));
        QVERIFY(shop.settles());
        QCOMPARE(lists.names(which).front(), str("Other"));
        const auto& sheet = shop.project().view()->sheets[0];
        QCOMPARE(list == u"sheets" ? sheet.name : sheet.layers[0].name, str("Other"));
    }

    // While the host is asked to close, the lists take orders like the picture does.
    void listOrdersWhileClosing() {
        Workshop shop(1);
        shop.agent.reset();
        const Lists lists{shop};
        QCOMPARE(run(shop.project(), "layer.add", obj({{"sheet", "s1"}, {"name", "Holes"}})),
                 QString());
        QVERIFY(until([&] { return lists.names("layers").size() == 2; }));
        QVERIFY(shop.settles());
        const QStringList before = lists.names("layers");
        {
            const Hold hold(shop);
            action(shop.window, "Close Project")->trigger();
            QVERIFY(until([&] { return shop.project().state() == ProjectClient::State::Closing; }));
            lists.choose("layers", 1);
            QTest::keyClick(&lists.list("layers"), Qt::Key_Up, Qt::AltModifier);
            lists.list("layers").editItem(lists.list("layers").topLevelItem(0), 0);
            lists.type("layers", "Other");
        }
        QPointer<QMessageBox> box = question(shop.window);
        QVERIFY(box);
        QVERIFY2(box->text().startsWith(str("Save the changes")), qPrintable(box->text()));
        QVERIFY(ReviewWindowOlder::press(box, "Cancel"));
        QVERIFY(shop.settles());
        QCOMPARE(lists.names("layers"), QStringList({before[1], str("Other")}));
    }

    // The host has agreed to close before it hears of it, and saving can take long. A message alone
    // would go with the window.
    void orderBehindTheClose_data() {
        QTest::addColumn<bool>("isSaving");
        QTest::addColumn<bool>("isQuit");
        QTest::addColumn<bool>("isWriting");
        QTest::addColumn<QString>("answer");
        for (const bool isSaving : {false, true})
            for (const bool isQuit : {false, true})
                for (const bool isWriting : {false, true})
                    for (const char* answer : {"Cancel", "Close Without It"})
                        QTest::addRow("%s, %s, %s, %s", isSaving ? "saving" : "saved",
                                      isQuit ? "quit" : "leave",
                                      isWriting ? "still writing" : "given", answer)
                            << isSaving << isQuit << isWriting << str(answer);
    }
    void orderBehindTheClose() {
        QFETCH(const bool, isSaving);
        QFETCH(const bool, isQuit);
        QFETCH(const bool, isWriting);
        QFETCH(const QString, answer);
        Workshop shop(1);
        shop.agent.reset();
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("p.hbl")}})), QString());
        QVERIFY(shop.settles());
        const Lists lists{shop};
        const QString before = lists.names("layers").front();
        if (isSaving)
            QVERIFY(draw(shop.window, 0, 300));
        const auto close = [&] {
            if (isQuit)
                shop.window.close();
            else
                action(shop.window, "Close Project")->trigger();
        };
        if (isSaving) {
            QVERIFY(shop.settles());
            close();
            QVERIFY(question(shop.window));
        }
        {
            const Hold hold(shop);
            if (isSaving)
                QVERIFY(ReviewWindowOlder::press(question(shop.window), "Save"));
            else
                close();
            QVERIFY(until([&] { return shop.project().state() == ProjectClient::State::Closing; }));
            lists.list("layers").editItem(lists.list("layers").topLevelItem(0), 0);
            lists.type("layers", "Other", !isWriting);
        }
        QVERIFY(until([&] { return !shop.window.project(0) || openQuestion(shop.window); }));
        QVERIFY2(shop.window.project(0), "It closed, and nobody was asked about the name");
        QMessageBox* const box = question(shop.window);
        QVERIFY(box);
        QVERIFY2(box->text().contains(str("came too late")), qPrintable(box->text()));
        QVERIFY(ReviewWindowOlder::press(box, qPrintable(answer)));
        if (answer == u"Close Without It") {
            QVERIFY(until([&] { return !shop.window.project(0); }));
            QCOMPARE(shop.window.isVisible(), !isQuit);
            return;
        }
        QVERIFY(until([&] {
            return shop.window.project(0) &&
                   shop.project().state() == ProjectClient::State::Ready && shop.project().view();
        }));
        QVERIFY(shop.settles());
        QVERIFY(shop.window.isVisible());
        QCOMPARE(lists.names("layers").front(), before);
        QCOMPARE(objectsIn(shop.project()), std::size_t(isSaving ? 2 : 1));
        QCOMPARE(run(shop.project(), "layer.rename", obj({{"id", "l1"}, {"name", "Other"}})),
                 QString());
    }

    // A size is typed for a shape, and nobody has pressed Change yet.
    void typedSizeAtClose_data() {
        QTest::addColumn<QString>("typed");
        QTest::addColumn<bool>("asks");
        QTest::newRow("another") << str("77") << true;
        QTest::newRow("nothing") << QString() << false;
    }
    void typedSizeAtClose() {
        QFETCH(const QString, typed);
        QFETCH(const bool, asks);
        Workshop shop(1);
        shop.agent.reset();
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("p.hbl")}})), QString());
        QVERIFY(shop.settles());
        shop.key(Qt::Key_A, Qt::ControlModifier);
        QVERIFY(until([&] { return shop.selected().size() == 1; }));
        QMetaObject::invokeMethod(&shop.canvas(), "openAsked");
        const auto width = [&]() -> QLineEdit* {
            const auto* panel = shop.window.findChild<ShapePanel*>();
            const auto all = panel ? panel->findChildren<QLineEdit*>() : QList<QLineEdit*>();
            for (QLineEdit* one : all)
                if (one->isEnabled() && !one->text().isEmpty())
                    return one;
            return nullptr;
        };
        QVERIFY(until([&] { return width() != nullptr; }));
        if (!typed.isEmpty()) {
            width()->selectAll();
            QTest::keyClicks(width(), typed);
        }
        action(shop.window, "Close Project")->trigger();
        QVERIFY(until([&] { return !shop.window.project(0) || openQuestion(shop.window); }));
        QCOMPARE(shop.window.project(0) != nullptr, asks);
        if (!asks)
            return;
        QPointer<QMessageBox> box = question(shop.window);
        QVERIFY2(box->text().contains(str("is not applied yet")), qPrintable(box->text()));
        QVERIFY(ReviewWindowOlder::press(box, "Cancel"));
        QCOMPARE(width()->text(), typed);
    }

    // What is half done outlives a second crash, a closing while it is recovered, and recovery data
    // that cannot be read.
    void halfDoneAfterSeveralCrashes_data() {
        QTest::addColumn<QString>("tool");
        QTest::newRow("curve") << str("Curve");
        QTest::newRow("text") << str("Text");
    }
    void halfDoneAfterSeveralCrashes() {
        QFETCH(const QString, tool);
        Workshop shop(1);
        shop.agent.reset();
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("p.hbl")}})), QString());
        QVERIFY(draw(shop.window, 0, 200));
        QVERIFY(shop.settles());
        action(shop.window, qPrintable(tool))->trigger();
        if (tool == u"Text")
            shop.window.findChild<QPlainTextEdit*>(str("text"))->setPlainText(str("Words"));
        else
            curve(shop, 100, false);
        const auto isThere = [&] {
            const Drawing* drawing = shop.canvas().drawing();
            return drawing && drawing->hasWork() &&
                   (tool != u"Text" || drawing->lettering().text == u"Words");
        };
        ProjectTab* tab = shop.window.project(0);
        for (int i = 0; i < 2; ++i) {
            QVERIFY(killHost(tab));
            QVERIFY(isThere());
            QVERIFY(comesBack(shop));
            QVERIFY(isThere());
        }
        auto* again = tab->findChild<QPushButton*>(str("again"));
        QVERIFY(killHost(tab));
        again->click();
        action(shop.window, "Close Project")->trigger();
        QPointer<QMessageBox> box = question(shop.window);
        QVERIFY(box);
        QVERIFY2(box->text().contains(str("Close without it?")), qPrintable(box->text()));
        QVERIFY(ReviewWindowOlder::press(box, "Cancel"));
        QVERIFY(
            until([&] { return tab->client().state() == State::Ready && tab->client().view(); }));
        QVERIFY(isThere());
        QVERIFY(killHost(tab));
        QDirIterator all(qEnvironmentVariable("XDG_STATE_HOME"), QDir::Files,
                         QDirIterator::Subdirectories);
        while (all.hasNext()) {
            QFile one(all.next());
            QVERIFY(one.open(QFile::ReadWrite));
            one.write(QByteArray(one.size(), 'x'));
        }
        again->click();
        QVERIFY(until([&] { return tab->client().state() == State::Ended && again->isVisible(); }));
        QVERIFY(isThere());
        QVERIFY(comesBack(shop)); // the saved file
        QVERIFY(isThere());
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
    }

    // Closing without it is only meant if the project then closes.
    void closesWithoutItAndStays() {
        Workshop shop(1);
        shop.agent.reset();
        QVERIFY(shop.settles());
        action(shop.window, "Curve")->trigger();
        curve(shop, 100, false);
        for (int i = 0; i < 2; ++i) {
            action(shop.window, "Close Project")->trigger();
            QPointer<QMessageBox> box = question(shop.window);
            QVERIFY(box);
            QVERIFY2(box->text().startsWith(str("What you are drawing")), qPrintable(box->text()));
            QVERIFY(ReviewWindowOlder::press(box, "Close Without It"));
            QVERIFY(until([&] { return !box; }));
            box = question(shop.window);
            QVERIFY(box);
            QVERIFY2(box->text().startsWith(str("Save the changes")), qPrintable(box->text()));
            QVERIFY(ReviewWindowOlder::press(box, "Cancel"));
            QVERIFY(until([&] { return !box; }));
            QVERIFY(shop.canvas().drawing()->hasWork());
        }
        shop.key(Qt::Key_Return);
        QVERIFY(until([&] { return objectsIn(shop.project()) == 2; }));
    }

    // By chance, in both lists: as quick as the keys come and one after the other.
    void anyStepsInTheLists() {
        std::mt19937 random(320);
        int moved = 0;
        for (int round = 0; round < 8; ++round) {
            QString steps;
            for (int i = 0; i < 9; ++i)
                steps += str("uuudddzzyLS1234")[qsizetype(random() % 15)];
            QStringList after[2];
            for (const bool isQuick : {false, true}) {
                Workshop shop(1);
                for (const char* name : {"1", "2", "3", "4"}) {
                    (void)shop.agent->command("layer.add", obj({{"sheet", "s1"}, {"name", name}}));
                    (void)shop.agent->command("sheet.add", obj({{"name", name}}));
                }
                const Lists lists{shop};
                QVERIFY(until([&] {
                    return lists.names("sheets").size() == 5 && lists.names("layers").size() == 5;
                }));
                QVERIFY(shop.settles());
                const QStringList before = lists.names("layers") + lists.names("sheets");
                {
                    std::optional<Hold> hold;
                    if (isQuick)
                        hold.emplace(shop);
                    const char* which = "layers";
                    for (const QChar step : steps) {
                        if (step == u'L' || step == u'S') {
                            which = step == u'L' ? "layers" : "sheets";
                        } else if (step.isDigit()) {
                            // Another sheet would show other layers.
                            lists.choose("layers", int(lists.names("layers").indexOf(step)));
                        } else if (step == u'z' || step == u'y') {
                            action(shop.window, step == u'z' ? "Undo" : "Redo")->trigger();
                        } else {
                            QTest::keyClick(&lists.list(which),
                                            step == u'u' ? Qt::Key_Up : Qt::Key_Down,
                                            Qt::AltModifier);
                        }
                        if (!isQuick)
                            QVERIFY(shop.settles());
                    }
                }
                QVERIFY(shop.settles());
                QVERIFY(shop.settles());
                after[isQuick] = lists.names("layers") + lists.names("sheets");
                moved += after[isQuick] != before;
            }
            QVERIFY2(after[0] == after[1], qPrintable(steps));
        }
        QVERIFY(moved > 4);
    }

    // Moves in the lists, all of them before the host has answered the first.
    void stepsInTheLists_data() {
        QTest::addColumn<QByteArray>("which");
        QTest::addColumn<QString>("steps"); // u and d move, z undoes, 0 to 4 choose by the name
        for (const char* steps :
             {"2uu", "2uuuuuud", "2dddddddu", "2udud", "2uzu", "2uuzzd", "1d3u", "1d2d1d", "3u2u",
              "2uy2d", "3d2u", "2uuzu", "2uuuuuz", "2uuuuuzy", "1dzd2u", "4u3u2u"})
            QTest::newRow(steps) << QByteArray("layers") << str(steps);
        for (const char* steps : {"2uu", "2uzu", "2uuzzd", "3d2u", "1d2d1d", "2uuuuuz"})
            QTest::addRow("sheets %s", steps) << QByteArray("sheets") << str(steps);
    }
    void stepsInTheLists() {
        QFETCH(const QByteArray, which);
        QFETCH(const QString, steps);
        QStringList after[2];
        for (const bool isSlow : {false, true}) {
            Workshop shop(1);
            for (const char* name : {"1", "2", "3", "4"})
                (void)(which == "layers" ? shop.agent->command(
                                               "layer.add", obj({{"sheet", "s1"}, {"name", name}}))
                                         : shop.agent->command("sheet.add", obj({{"name", name}})));
            const Lists lists{shop};
            QVERIFY(until([&] { return lists.names(which).size() == 5; }));
            // One is hidden and one locked, which is no reason not to move them.
            if (which == "layers") {
                (void)shop.agent->command("layer.lock", obj({{"id", "l3"}, {"locked", true}}));
                (void)shop.agent->command("layer.show", obj({{"id", "l4"}, {"visible", false}}));
            }
            QVERIFY(shop.settles());
            {
                std::optional<Hold> hold;
                if (isSlow)
                    hold.emplace(shop);
                for (const QChar step : steps) {
                    QTreeWidget& list = lists.list(which);
                    if (step.isDigit())
                        lists.choose(which, int(lists.names(which).indexOf(step)));
                    else if (step == u'z' || step == u'y')
                        action(shop.window, step == u'z' ? "Undo" : "Redo")->trigger();
                    else
                        QTest::keyClick(&list, step == u'u' ? Qt::Key_Up : Qt::Key_Down,
                                        Qt::AltModifier);
                    if (!isSlow)
                        QVERIFY(shop.settles());
                }
            }
            QVERIFY(shop.settles());
            QVERIFY(shop.settles());
            after[isSlow] = lists.names(which);
        }
        QCOMPARE(after[1], after[0]);
    }

    // The same with a frame drawn around the objects, and with an Undo that nothing brings back.
    void subtractsWhatIsFramed_data() {
        // f, b: v1 to the front, v3 to the back; z, y: Undo, Redo
        QTest::addColumn<QString>("steps");
        for (const char* steps : {"", "f", "b", "fz", "fb", "fbz", "fbzz", "fzb", "fzy", "fbzzy"})
            QTest::newRow(*steps ? steps : "none") << str(steps);
    }
    void subtractsWhatIsFramed() {
        QFETCH(const QString, steps);
        QStringList after[2];
        for (const bool isSlow : {false, true}) {
            Workshop shop(0);
            for (int i = 0; i < 3; ++i)
                (void)shop.agent->command("draw.rectangle",
                                          obj({{"on", str("l1")},
                                               {"corner", QJsonArray{50 + 20 * i, 50 + 20 * i}},
                                               {"size", QJsonArray{200 - 15 * i, 100 + 10 * i}}}));
            QVERIFY(shop.settles());
            {
                std::optional<Hold> hold;
                if (isSlow)
                    hold.emplace(shop);
                for (const QChar step : steps) {
                    if (step == u'f' || step == u'b')
                        shop.click(step == u'f' ? geom::Vec2{50, 100} : geom::Vec2{90, 195});
                    action(shop.window, step == u'f'   ? "Bring to Front"
                                        : step == u'b' ? "Send to Back"
                                        : step == u'z' ? "Undo"
                                                       : "Redo")
                        ->trigger();
                    if (!isSlow)
                        QVERIFY(shop.settles());
                }
                shop.press({20, 20});
                shop.go({200, 150});
                shop.go({400, 300});
                shop.release({400, 300});
                QCOMPARE(shop.selected().size(), 3);
                action(shop.window, "Subtract...")->trigger();
                auto* apply =
                    shop.window.findChild<PathPanel*>()->findChild<QPushButton*>(str("apply"));
                QVERIFY(apply->isEnabled());
                apply->click();
            }
            QVERIFY(shop.settles());
            QVERIFY(shop.settles());
            for (const auto& one : shop.project().view()->sheets[0].layers[0].drawables) {
                geom::Bounds box;
                for (const auto& contour : one->contours)
                    box.include(contour.bounds());
                after[isSlow] << QStringLiteral("%1 %2 %3 %4 %5")
                                     .arg(one->id)
                                     .arg(box.min.x)
                                     .arg(box.min.y)
                                     .arg(box.max.x)
                                     .arg(box.max.y);
            }
            QVERIFY2(after[isSlow].size() < 3, qPrintable(shop.messages.join(u'|')));
        }
        qInfo() << after[0];
        QCOMPARE(after[1], after[0]);
    }

    // What Subtract cuts with, after a few changes of the order that the picture has not got yet.
    // The same as when each has been waited for.
    void subtractsInTheOrderMeant() {
        const int first = qEnvironmentVariableIntValue("REVIEW_FROM");
        const int seeds = std::max(4, qEnvironmentVariableIntValue("REVIEW_SEEDS"));
        QStringList wrong;
        int cut = 0;
        for (int seed = first; seed < first + seeds; ++seed) {
            QStringList after[2];
            QStringList did, waitedFor;
            for (const bool isSlow : {false, true}) {
                std::mt19937 random(static_cast<unsigned>(seed));
                const auto below = [&](unsigned n) { return int(random() % n); };
                did.clear();
                Workshop shop(0);
                for (const char* name : {"2", "3"})
                    (void)shop.agent->command("layer.add", obj({{"sheet", "s1"}, {"name", name}}));
                for (int i = 0; i < 4; ++i)
                    (void)shop.agent->command(
                        "draw.rectangle", obj({{"on", QStringLiteral("l%1").arg(1 + below(3))},
                                               {"corner", QJsonArray{10 + 20 * i, 10 + 20 * i}},
                                               {"size", QJsonArray{200 - 15 * i, 100 + 10 * i}}}));
                QVERIFY(shop.settles());
                const auto edge = [](int i) { return geom::Vec2{10.0 + 20 * i, 96.0 + 3 * i}; };
                if (const int away = below(4); away < 3) {
                    shop.canvas().selectAll();
                    QVERIFY(shop.settles());
                    const QString layer = QStringLiteral("l%1").arg(1 + below(3));
                    if (away == 0)
                        (void)shop.agent->command("layer.lock",
                                                  obj({{"id", layer}, {"locked", true}}));
                    if (away == 1)
                        (void)shop.agent->command("layer.show",
                                                  obj({{"id", layer}, {"visible", false}}));
                    did << (away == 0   ? str("lock ")
                            : away == 1 ? str("hide ")
                                        : str("all ")) +
                               layer;
                    QVERIFY(shop.settles());
                }
                const bool keepsAll = !did.isEmpty();
                {
                    std::optional<Hold> hold;
                    if (isSlow)
                        hold.emplace(shop);
                    bool hasStepped = false;
                    bool hasChangedLayer = false;
                    for (int left = 1 + below(4); left > 0; --left) {
                        // Undo can take what is chosen with it.
                        int what = below(keepsAll ? 7 : 8);
                        // To a layer that is locked it cannot go, and that is said.
                        if (keepsAll && what < 6)
                            what %= 2;
                        const int one = below(4);
                        // Together they have tests of their own.
                        if (what == 6 ? hasStepped || hasChangedLayer
                                      : hasStepped && (what == 2 || what == 3))
                            continue;
                        hasStepped = hasStepped || what == 6;
                        hasChangedLayer = hasChangedLayer || what == 2 || what == 3;
                        const Lists lists{shop};
                        if (what < 6 && !keepsAll) {
                            shop.click(edge(one));
                            did << QStringLiteral("click %1").arg(one);
                        }
                        const char* const kActs[] = {"Bring to Front",      "Send to Back",
                                                     "Move to Layer Above", "Move to Layer Below",
                                                     "Bring to Front",      "Send to Back"};
                        if (what < 6) {
                            did << str(kActs[what]);
                            action(shop.window, kActs[what])->trigger();
                        } else if (what == 6) {
                            lists.choose("layers", int(lists.names("layers").indexOf(
                                                       str(one % 2 ? "2" : "3"))));
                            QTest::keyClick(&lists.list("layers"),
                                            below(2) ? Qt::Key_Up : Qt::Key_Down, Qt::AltModifier);
                            did << QStringLiteral("step layer %1").arg(one % 2 ? 2 : 3);
                        } else {
                            did << str("Undo and Redo");
                            action(shop.window, "Undo")->trigger();
                            if (!isSlow)
                                QVERIFY(shop.settles());
                            action(shop.window, "Redo")->trigger();
                        }
                        if (!isSlow)
                            QVERIFY(shop.settles());
                    }
                    if (!keepsAll) {
                        const int how = below(3);
                        did << QStringLiteral("choose %1").arg(how);
                        if (how == 0) {
                            shop.canvas().selectAll();
                        } else if (how == 1) { // from the top down, and the other way round
                            for (const int i : {3, 1, 0})
                                shop.click(edge(i), i == 3 ? Qt::NoModifier : Qt::ShiftModifier);
                        } else {
                            for (const int i : {0, 2, 3})
                                shop.click(edge(i), i == 0 ? Qt::NoModifier : Qt::ShiftModifier);
                        }
                    }
                    if (!isSlow)
                        QVERIFY(shop.settles());
                    action(shop.window, "Subtract...")->trigger();
                    // There is none if nothing can be cut.
                    auto* strip = shop.window.findChild<PathPanel*>();
                    auto* apply = strip ? strip->findChild<QPushButton*>(str("apply")) : nullptr;
                    if (apply && !isSlow)
                        (void)QTest::qWaitFor([&] { return apply->isEnabled(); }, 1000);
                    did << str(!apply ? "no strip" : apply->isEnabled() ? "apply" : "cannot");
                    did << str("of ") + shop.selected().join(u' ');
                    if (apply)
                        apply->click();
                    if (!isSlow)
                        waitedFor = did.mid(did.size() - 2);
                }
                QVERIFY(shop.settles());
                QVERIFY(shop.settles());
                for (const auto& layer : shop.project().view()->sheets[0].layers) {
                    after[isSlow] << layer.id + u':';
                    for (const auto& one : layer.drawables) {
                        geom::Bounds box;
                        for (const auto& contour : one->contours)
                            box.include(contour.bounds());
                        after[isSlow] << str("%1 [%2 %3 %4 %5] %6")
                                             .arg(one->id, QString::number(box.min.x, 'f', 2),
                                                  QString::number(box.min.y, 'f', 2),
                                                  QString::number(box.max.x, 'f', 2),
                                                  QString::number(box.max.y, 'f', 2))
                                             .arg(one->contours.empty()
                                                      ? 0
                                                      : int(one->contours[0].segments().size()));
                    }
                }
                cut += did.contains(str("apply")) ? 1 : 0;
                if (isSlow && after[1] != after[0])
                    wrong << QStringLiteral("seed %1: ").arg(seed) + did.join(str(", ")) +
                                 str(" / ") + waitedFor.join(str(", ")) + str("\n   waited: ") +
                                 after[0].join(u' ') + str("\n   at once: ") + after[1].join(u' ') +
                                 str("\n   said: ") + shop.messages.join(u'|');
            }
        }
        qInfo() << cut << "cut";
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u'\n')));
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
            QVERIFY(until([&] {
                return contentOf("a.svg").contains("</svg>") || openQuestion(shop.window);
            }));
            QTest::qWait(1500);
            QMessageBox* box = openQuestion(shop.window);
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
