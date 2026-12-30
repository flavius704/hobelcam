// SPDX-License-Identifier: EUPL-1.2
// The window and its projects, with the real host program.
#include "doc_samples.h"
#include "geom/nodes.h"
#include "geom/tolerance.h"
#include "io/hbl_format.h"
#include "io/hbl_write.h"
#include "proto/registry.h"
#include "shell/canvas.h"
#include "shell/check_panel.h"
#include "shell/draw_panel.h"
#include "shell/handles.h"
#include "shell/import_dialog.h"
#include "shell/lettering_box.h"
#include "shell/main_window.h"
#include "shell/new_project_dialog.h"
#include "shell/node_panel.h"
#include "shell/number_line.h"
#include "shell/number_text.h"
#include "shell/path_panel.h"
#include "shell/shape_panel.h"
#include "shell/transform_panel.h"
#include "shell/unsaved_dialog.h"
#include "shell/working_copy.h"
#include "support/peer.h"
#include "support/process_control.h"
#include "support/small_pdf.h"
#include "support/widget_test_main.h"
#include "text/outline.h"

#include <QAbstractButton>
#include <QAction>
#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QColorDialog>
#include <QComboBox>
#include <QCursor>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontComboBox>
#include <QFontDatabase>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QSpinBox>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QWheelEvent>

#include <algorithm>
#include <memory>
#include <numbers>
#include <numeric>
#include <random>
#include <set>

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
using End = ProjectClient::End;

constexpr auto kAll = QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner;
#ifdef __SANITIZE_ADDRESS__
constexpr int kLong = 120000; // Reading 200,000 lines takes more than 20 s there.
#else
constexpr int kLong = 20000;
#endif

// How far letters of this program may be from those of the host, in mm. On Windows the host reads
// fonts with the system, and a test without a screen with Qt's own reader. HobelCAM itself uses
// the system in both. Both readers keep numbers of seven digits, and where strokes cross at a
// small angle the difference grows.
#ifdef Q_OS_WIN
constexpr double kBetweenEngines = geom::tol::kCurve;
#else
constexpr double kBetweenEngines = 0.0;
#endif

template <typename Condition> bool until(Condition condition) {
    return QTest::qWaitFor(condition, kLong);
}

QJsonObject rectangle(double x = 10) {
    return obj({{"on", str("l1")}, {"corner", QJsonArray{x, 10}}, {"size", QJsonArray{50, 30}}});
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

// The nodes of the first two rectangles of a Workshop, see bringsBoth().
constexpr const char* kTwo = "10,10 60,10 60,40 10,40 | 110,10 160,10 160,40 110,40";

class WindowTest : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;

    QString file(const char* name) const { return m_dir->path() + u'/' + str(name); }
    static Hosts hosts(ClientTimes times = {}) {
        return {proto::Registry::open().value(), str(HOBEL_PROGRAM), times};
    }
    static std::unique_ptr<ProjectClient> client(const ProjectPath& path, Mode mode,
                                                 ClientTimes times = {}) {
        const Hosts h = hosts(times);
        auto made = std::make_unique<ProjectClient>(h.registry, path, mode, h.program, h.times);
        made->start();
        return made;
    }
    static std::unique_ptr<ProjectClient> ready(const ProjectPath& path, Mode mode,
                                                ClientTimes times = {}) {
        auto made = client(path, mode, times);
        if (!until([&] { return made->view() || made->state() == State::Ended; }) || !made->view())
            qFatal("No project: %ls", qUtf16Printable(made->error().message));
        return made;
    }
    // Blocks until it was carried out. Gives the code if it was refused.
    static QString run(ProjectClient& client, const char* name, const QJsonObject& args = {}) {
        std::optional<QString> code;
        client.command(str(name), args, [&](const ProjectClient::Outcome& outcome) {
            const auto* error = std::get_if<proto::RpcError>(&outcome);
            code = error ? error->code() : QString();
        });
        return until([&] { return code.has_value(); }) ? *code : str("no reply");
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
    // A saved project with one rectangle.
    void makeFile(const char* name) const {
        auto made = ready(ProjectPath::untitled(), Mode::New);
        QCOMPARE(run(*made, "draw.rectangle", rectangle()), QString());
        QCOMPARE(run(*made, "project.save-as", obj({{"path", file(name)}})), QString());
        made->close({}, [](const auto&) { QFAIL("refused"); });
        QVERIFY(until([&] { return made->state() == State::Ended; }));
        QVERIFY(made->end() == End::Closed);
    }

    static bool shows(const MainWindow& window, int index) {
        return until([&] { return window.project(index)->client().view() != nullptr; });
    }
    // As the window writes numbers, with the comma of the person's language.
    static QString typed(const char* text) {
        return str(text).replace(u'.', QLocale().decimalPoint());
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
    static bool draw(MainWindow& window, int index, double x = 10) {
        const std::size_t before = objectsIn(window.project(index)->client());
        // As a tool will do it later.
        auto& c = const_cast<ProjectClient&>(window.project(index)->client());
        return run(c, "draw.rectangle", rectangle(x)).isEmpty() &&
               until([&] { return objectsIn(c) == before + 1; });
    }

    static bool killHost(ProjectTab* tab) {
        const Process host(pidOf(tab->client().path()));
        return host.kill() && until([&] { return tab->client().state() == State::Ended; }) &&
               until([&] {
                   return tab->findChild<QLabel*>(str("message"))->text() ==
                          str("This project stopped working.");
               });
    }
    static const proto::Drawable* objectIn(const proto::ViewPtr& view, const char* id) {
        for (const auto& sheet : view->sheets)
            for (const auto& layer : sheet.layers)
                for (const auto& one : layer.drawables)
                    if (one->id == str(id))
                        return one.get();
        return nullptr;
    }
    // Its lower left corner, or nothing if it is not there.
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
    static bool isAt(const proto::ViewPtr& view, const char* id, geom::Vec2 place) {
        const auto is = placeOf(view, id);
        return is && std::hypot(is->x - place.x, is->y - place.y) < 1e-6;
    }

    // A window with one project and, on it, a second program and a hand with a mouse.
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

    // The panel beside the picture.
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

    static void line(Workshop& shop, geom::Vec2 from, geom::Vec2 to) {
        const std::size_t before = objectsIn(shop.project());
        QCOMPARE(run(shop.project(), "draw.line",
                     obj({{"on", layerIds(shop)[0]},
                          {"from", QJsonArray{from.x, from.y}},
                          {"to", QJsonArray{to.x, to.y}}})),
                 QString());
        QVERIFY(until([&] { return objectsIn(shop.project()) == before + 1; }));
    }

    // The panels below the picture.
    struct Below {
        Workshop& shop;

        PathPanel* path() const {
            const auto all = shop.window.findChildren<PathPanel*>();
            for (PathPanel* one : all)
                if (!one->isHidden())
                    return one;
            return nullptr;
        }
        template <typename Widget> Widget& part(const char* name) const {
            const auto all = shop.window.findChildren<Widget*>(str(name));
            for (Widget* one : all)
                if (!one->parentWidget()->isHidden())
                    return *one;
            qFatal("no %s", name);
        }
        QLineEdit& number() const { return part<QLineEdit>("number"); }
        QPushButton& apply() const { return part<QPushButton>("apply"); }
        QTreeWidget& findings() const { return part<QTreeWidget>("findings"); }
        bool says(const char* wanted) const { return becomes("result", wanted); }
        bool finds(const char* wanted) const { return becomes("found", wanted); }
        bool becomes(const char* label, const char* wanted) const {
            const auto& shown = part<QLabel>(label);
            const bool is = until([&] {
                shop.agent->pump();
                return shown.text() == str(wanted);
            });
            if (!is)
                qWarning() << shown.text();
            return is;
        }
    };

    static void rectangleAt(Workshop& shop, geom::Vec2 corner, double width, double height) {
        const std::size_t before = objectsIn(shop.project());
        QCOMPARE(run(shop.project(), "draw.rectangle",
                     obj({{"on", layerIds(shop)[0]},
                          {"corner", QJsonArray{corner.x, corner.y}},
                          {"size", QJsonArray{width, height}}})),
                 QString());
        QVERIFY(until([&] { return objectsIn(shop.project()) == before + 1; }));
    }
    static const std::vector<geom::Contour>& contoursOf(Workshop& shop, std::size_t i) {
        return shop.project().view()->sheets[0].layers[0].drawables.at(i)->contours;
    }
    // From the lower left to the upper right corner.
    static QString frameOf(Workshop& shop, std::size_t i) {
        geom::Bounds all;
        for (const geom::Contour& contour : contoursOf(shop, i))
            all.include(contour.bounds());
        return str("%1,%2 %3,%4")
            .arg(QString::number(all.min.x, 'f', 2), QString::number(all.min.y, 'f', 2),
                 QString::number(all.max.x, 'f', 2), QString::number(all.max.y, 'f', 2));
    }

    // What the strip above the picture says, if it is there.
    static QString noteOf(const ProjectTab* tab) {
        const auto* strip = tab->findChild<QWidget*>(str("notes"));
        return strip->isHidden() ? QString() : strip->findChild<QLabel*>()->text();
    }

    // Of each layer from the bottom, its objects from the back.
    static QStringList order(const proto::ViewPtr& view) {
        QStringList all;
        for (const proto::ViewLayer& layer : view->sheets.front().layers) {
            QStringList ids;
            for (const auto& one : layer.drawables)
                ids << one->id;
            all << ids.join(u' ');
        }
        return all;
    }
    // At once in the picture, and then in the project.
    static bool becomes(Workshop& shop, const QStringList& wanted) {
        if (order(shop.canvas().view()) == wanted && shop.settles() &&
            order(shop.project().view()) == wanted && order(shop.canvas().view()) == wanted)
            return true;
        qWarning() << order(shop.canvas().view()) << order(shop.project().view());
        return false;
    }
    static QStringList layerIds(Workshop& shop) {
        QStringList ids;
        for (const proto::ViewLayer& layer : shop.project().view()->sheets.front().layers)
            ids << layer.id;
        return ids;
    }

    // ---- Importing

    void write(const char* name, const QByteArray& bytes) const {
        QFile out(file(name));
        if (!out.open(QFile::WriteOnly) || out.write(bytes) != bytes.size())
            qFatal("%s was not written", name);
    }
    QByteArray contentOf(const char* name) const {
        QFile in(file(name));
        return in.open(QFile::ReadOnly) ? in.readAll() : QByteArray();
    }
    // Lines, each with its layer. $INSUNITS as given, 4 for mm and 0 for unknown.
    static QByteArray dxf(int units, const QList<std::pair<QByteArray, QLineF>>& lines) {
        QByteArray all = "0\nSECTION\n2\nHEADER\n9\n$INSUNITS\n70\n" + QByteArray::number(units) +
                         "\n0\nENDSEC\n0\nSECTION\n2\nENTITIES\n";
        for (const auto& [layer, line] : lines)
            all += "0\nLINE\n8\n" + layer + "\n10\n" + QByteArray::number(line.x1()) + "\n20\n" +
                   QByteArray::number(line.y1()) + "\n11\n" + QByteArray::number(line.x2()) +
                   "\n21\n" + QByteArray::number(line.y2()) + "\n";
        return all + "0\nENDSEC\n0\nEOF\n";
    }
    static QByteArray manyLines(int n) {
        QList<std::pair<QByteArray, QLineF>> lines;
        for (int i = 0; i < n; ++i)
            lines.append({"Many", QLineF(1000 + i % 100, i / 100, 1000.5 + i % 100, i / 100)});
        return dxf(4, lines);
    }

    // The dialog, from the menu on, and what a person sees of it.
    struct Import {
        QPointer<ImportDialog> dialog;

        Import(Workshop& shop, const QString& path) {
            action(shop.window, "Import...")->trigger();
            if (chooseFile(shop.window, path))
                dialog = shop.window.findChild<ImportDialog*>();
        }
        template <typename Widget> Widget& part(const char* name) const {
            return *dialog->findChild<Widget*>(str(name));
        }
        QString size() const { return part<QLabel>("size").text(); }
        QString warning() const { return part<QLabel>("warning").text(); }
        QPushButton& button() const {
            for (QPushButton* one : dialog->findChildren<QPushButton*>())
                if (one->text().remove(u'&') == str("Import"))
                    return *one;
            qFatal("no button");
        }
        // Whether there is something to import now.
        bool isShown() const {
            return until([&] { return !dialog || button().isEnabled(); }) && dialog;
        }
        bool isRefused() const {
            return until([&] { return !dialog || !warning().isEmpty(); }) && dialog &&
                   !button().isEnabled();
        }
        QStringList layers() const {
            QStringList rows;
            const auto& list = part<QTreeWidget>("layers");
            for (int i = 0; i < list.topLevelItemCount(); ++i) {
                const QTreeWidgetItem& row = *list.topLevelItem(i);
                rows << row.text(0) + u'|' + row.text(1) + u'|' + row.text(2);
            }
            return rows;
        }
        void choose(const char* name, const char* data) const {
            auto& box = part<QComboBox>(name);
            box.setCurrentIndex(box.findData(str(data)));
        }
        bool isDone() const {
            button().click();
            return until([&] { return !dialog; });
        }
    };

    // The strip of a drawing tool.
    struct Strip {
        Workshop& shop;

        DrawPanel* panel() const {
            const auto all = shop.window.findChildren<DrawPanel*>();
            for (DrawPanel* one : all)
                if (!one->isHidden())
                    return one;
            return nullptr;
        }
        QLineEdit& number(const char* name) const {
            QLineEdit* line = panel() ? panel()->findChild<QLineEdit*>(str(name)) : nullptr;
            if (!line)
                qFatal("no %s", name);
            return *line;
        }
        QPushButton& button(const char* name) const {
            return *panel()->findChild<QPushButton*>(str(name));
        }
        QString hint() const { return panel()->findChild<QLabel*>(str("hint"))->text(); }
        // Like "x 10 width 20.5".
        void type(const QString& numbers) const {
            const QStringList all = numbers.split(u' ');
            for (qsizetype i = 0; i + 1 < all.size(); i += 2) {
                QLineEdit& line = number(all[i].toLatin1());
                line.setFocus();
                line.selectAll();
                QTest::keyClicks(&line, typed(all[i + 1].toLatin1()));
            }
        }
        void enter(const char* in) const { QTest::keyClick(&number(in), Qt::Key_Return); }
    };
    // The text tool.
    struct Writing {
        Workshop& shop;
        Strip strip{shop};

        template <typename Widget> Widget& box(const char* name) const {
            Widget* found = strip.panel() ? strip.panel()->findChild<Widget*>(str(name)) : nullptr;
            if (!found)
                qFatal("no %s", name);
            return *found;
        }
        QPlainTextEdit& text() const { return box<QPlainTextEdit>("text"); }
        // Some font that every machine with a window has, the same for each test.
        QString family() const { return box<QFontComboBox>("family").currentFont().family(); }
        void write(const char* words) const { QTest::keyClicks(&text(), str(words)); }
        void choose(const char* name, int row) const {
            auto& list = box<QComboBox>(name);
            list.setCurrentIndex(row);
            emit list.activated(row);
        }
        bool hasLetters() const {
            return until([&] {
                const Drawing* drawing = shop.canvas().drawing();
                return drawing->letters() && !drawing->lettersWanted();
            });
        }
        // As the host has it.
        QJsonObject shape(std::size_t i) const {
            const doc::Id id = shop.project().view()->sheets[0].layers[0].drawables[i]->id;
            const QJsonObject one = shop.agent->command("query.get", obj({{"object", id}}));
            return one.value(str("value"))[str("object")][str("shape")].toObject();
        }
    };
    static bool hasObjects(Workshop& shop, std::size_t n) {
        const bool has = until([&] {
            shop.agent->pump();
            return objectsIn(shop.project()) == n;
        });
        if (!has)
            qWarning() << objectsIn(shop.project()) << "objects," << shop.messages;
        return has;
    }
    static bool isSelected(Workshop& shop, const QStringList& ids) {
        const bool is = until([&] {
            shop.agent->pump();
            return shop.selected() == ids;
        });
        if (!is)
            qWarning() << shop.selected();
        return is;
    }
    // The third object of the first layer is new, has this frame, is selected, and is one step.
    static void isDrawn(Workshop& shop, std::int64_t before, const QString& frame) {
        QVERIFY(hasObjects(shop, 3));
        QCOMPARE(frameOf(shop, 2), frame);
        QCOMPARE(shop.project().view()->revision, before + 1);
        const doc::Id id = shop.project().view()->sheets[0].layers[0].drawables[2]->id;
        QVERIFY(isSelected(shop, {id}));
        QVERIFY(shop.settles());
        QCOMPARE(shop.known(), QStringList{id});
        QCOMPARE(shop.messages, QStringList{});
        action(shop.window, "Undo")->trigger();
        QVERIFY(hasObjects(shop, 2));
        action(shop.window, "Redo")->trigger();
        QVERIFY(hasObjects(shop, 3));
    }

    // The strip of the transform tool.
    struct Numbers {
        Workshop& shop;

        TransformPanel* panel() const {
            const auto all = shop.window.findChildren<TransformPanel*>();
            for (TransformPanel* one : all)
                if (!one->isHidden())
                    return one;
            return nullptr;
        }
        template <typename Widget> Widget& part(const char* name) const {
            return *panel()->findChild<Widget*>(str(name));
        }
        QLineEdit& field(const char* name) const { return part<QLineEdit>(name); }
        QString shows(const char* name) const { return field(name).text(); }
        QString hint() const { return part<QLabel>("hint").text(); }
        bool can(const char* button) const { return part<QPushButton>(button).isEnabled(); }
        // As a person does, with the comma of their language.
        void type(const char* name, const char* number) const {
            field(name).setFocus();
            field(name).selectAll();
            QTest::keyClicks(&field(name), local(number));
        }
        void enter(const char* name, const char* number) const {
            type(name, number);
            QTest::keyClick(&field(name), Qt::Key_Return);
        }
        void press(const char* button) const {
            QVERIFY2(can(button), button);
            QTest::mouseClick(&part<QPushButton>(button), Qt::LeftButton);
        }
        void anchor(Anchor place) const {
            QTest::mouseClick(
                &part<QToolButton>(qPrintable(str("anchor%1").arg(static_cast<int>(place)))),
                Qt::LeftButton);
        }
        // Of the first object.
        bool brings(const char* frame) const {
            const bool does = until([&] {
                shop.agent->pump();
                return frameOf(shop, 0) == str(frame);
            });
            if (!does)
                qWarning() << frameOf(shop, 0) << shop.messages;
            return does && shop.settles();
        }
        bool isAt(geom::Vec2 point) const {
            const auto& at = shop.canvas().reference();
            const bool is = at && geom::distance(*at, point) < 1e-9;
            if (!is && at)
                qWarning() << at->x << at->y;
            return is && shows("toX") == shown(point.x) && shows("toY") == shown(point.y);
        }
        static QString shown(double value) { return numberText(roundedTo(value, 1000.0)); }
        static QString local(const char* number) {
            return str(number).replace(u'.', QLocale().decimalPoint());
        }
    };

    static constexpr Handle kUpperRight{Handle::Kind::Size, Anchor::UpperRight};
    static constexpr Handle kRight{Handle::Kind::Size, Anchor::Right};
    static constexpr Handle kLeft{Handle::Kind::Size, Anchor::Left};
    static constexpr Handle kTurn{Handle::Kind::Turn, Anchor::UpperRight};

    // The handles around what is selected, with the transform tool.
    struct Pulling {
        Workshop& shop;
        Handle handle;
        QPointF grip = {}; // on the canvas

        void send(QEvent::Type type, QPointF at, Qt::KeyboardModifiers keys) const {
            const bool isMove = type == QEvent::MouseMove;
            const bool isUp = type == QEvent::MouseButtonRelease;
            QMouseEvent event(type, at, shop.canvas().mapToGlobal(at),
                              isMove ? Qt::NoButton : Qt::LeftButton,
                              isUp ? Qt::NoButton : Qt::LeftButton, keys);
            QCoreApplication::sendEvent(&shop.canvas(), &event);
        }
        void take(Qt::KeyboardModifiers keys = {}) {
            const auto shown = shop.canvas().handles();
            if (!shown)
                qFatal("no handles");
            const auto places = shown->places(shop.canvas().camera());
            const auto found = std::ranges::find(places, handle, &Handles::Place::handle);
            if (found == places.end())
                qFatal("not this handle");
            grip = found->at;
            send(QEvent::MouseButtonPress, grip, keys);
        }
        // The place that it holds, or the pointer itself for one that turns.
        void go(geom::Vec2 to, Qt::KeyboardModifiers keys = {}) {
            const Camera& camera = shop.canvas().camera();
            if (!shop.canvas().pull() && !shop.canvas().pulledPoint()) {
                const auto shown = shop.canvas().handles();
                held = shown ? shown->held(handle) : std::nullopt;
            }
            last = camera.toCanvas(to);
            if (held)
                last += grip - camera.toCanvas(*held);
            send(QEvent::MouseMove, last, keys);
        }
        void release(Qt::KeyboardModifiers keys = {}) const {
            send(QEvent::MouseButtonRelease, last, keys);
        }
        void drag(geom::Vec2 to, Qt::KeyboardModifiers keys = {}) {
            take(keys);
            go(to, keys);
            release(keys);
        }

        std::optional<geom::Vec2> held = {};
        QPointF last = {};
    };
    // Of the first object, as the picture has it before the host answers.
    static QString pictured(Workshop& shop) {
        geom::Bounds all;
        for (const auto& contour : shop.canvas().view()->sheets[0].layers[0].drawables[0]->contours)
            all.include(contour.bounds());
        return str("%1,%2 %3,%4")
            .arg(QString::number(all.min.x, 'f', 2), QString::number(all.min.y, 'f', 2),
                 QString::number(all.max.x, 'f', 2), QString::number(all.max.y, 'f', 2));
    }

    // The strip of the node tool.
    struct Nodes {
        Workshop& shop;

        NodePanel* panel() const {
            const auto all = shop.window.findChildren<NodePanel*>();
            for (NodePanel* one : all)
                if (!one->isHidden())
                    return one;
            return nullptr;
        }
        QToolButton& button(const char* name) const {
            return *panel()->findChild<QToolButton*>(str(name));
        }
        QLineEdit& field(const char* name) const {
            return *panel()->findChild<QLineEdit*>(str(name));
        }
        QString hint() const { return panel()->findChild<QLabel*>(str("hint"))->text(); }
        bool says(const char* start) const {
            const bool does = until([&] {
                shop.agent->pump();
                return hint().startsWith(str(start));
            });
            if (!does)
                qWarning() << hint();
            return does;
        }
        void push(const char* name) const {
            QVERIFY2(button(name).isEnabled(), name);
            QTest::mouseClick(&button(name), Qt::LeftButton);
        }
        void enter(const char* name, const char* number) const {
            field(name).setFocus();
            field(name).selectAll();
            QTest::keyClicks(&field(name), Numbers::local(number));
            QTest::keyClick(&field(name), Qt::Key_Return);
        }
        // Of one object: the nodes, and behind each the kind of what goes on from there.
        static QString place(geom::Vec2 at) {
            const auto number = [](double value) {
                return QString::number(roundedTo(value, 10.0) + 0.0);
            };
            return number(at.x) + u',' + number(at.y);
        }
        static QString of(const proto::ViewPtr& view, std::size_t object = 0) {
            using Kind = geom::Segment::Kind;
            QStringList all;
            for (const geom::Contour& contour :
                 view->sheets[0].layers[0].drawables[object]->contours) {
                const auto nodes = geom::nodesOf(contour);
                for (std::size_t i = 0; i < nodes.size(); ++i) {
                    QString one = place(nodes[i].at);
                    if (i < contour.segments().size()) {
                        const Kind kind = contour.segments()[i].kind();
                        one += kind == Kind::Line  ? str("")
                               : kind == Kind::Arc ? str("a")
                                                   : str("b");
                    }
                    all << one;
                }
            }
            return all.join(u' ');
        }
        // In the picture at once.
        bool shows(const char* wanted) const {
            const QString is = of(shop.canvas().view());
            if (is != str(wanted))
                qWarning() << is << shop.messages;
            return is == str(wanted);
        }
        // In the project, and then in the picture.
        bool brings(const char* wanted) const {
            const bool does = until([&] {
                shop.agent->pump();
                return of(shop.project().view()) == str(wanted);
            });
            if (!does)
                qWarning() << of(shop.project().view()) << shop.messages;
            return does && shop.settles() && shows(wanted);
        }
        bool isAt(const char* x, const char* y) const {
            const bool is =
                field("x").text() == Numbers::local(x) && field("y").text() == Numbers::local(y);
            if (!is)
                qWarning() << field("x").text() << field("y").text();
            return is;
        }
        void doubleClick(geom::Vec2 point) const {
            shop.click(point);
            QTest::mouseDClick(&shop.canvas(), Qt::LeftButton, {}, shop.at(point));
        }
    };

    // The strip with the numbers of one shape.
    struct ShapeStrip {
        Workshop& shop;

        ShapePanel* panel() const {
            const auto all = shop.window.findChildren<ShapePanel*>();
            for (ShapePanel* one : all)
                if (!one->isHidden())
                    return one;
            return nullptr;
        }
        template <typename Widget> Widget* part(const char* name) const {
            return panel() ? panel()->findChild<Widget*>(str(name)) : nullptr;
        }
        QLineEdit& field(const char* name) const {
            QLineEdit* found = part<QLineEdit>(name);
            if (!found)
                qFatal("no %s", name);
            return *found;
        }
        QString hint() const { return part<QLabel>("hint")->text(); }
        bool canApply() const { return part<QPushButton>("apply")->isEnabled(); }
        // Its name and "width 60 height 40 radius 0", with "-" for what is off.
        QString shows() const {
            if (!panel())
                return str("no strip");
            if (!panel()->shape())
                return str("nothing");
            QStringList all{part<QLabel>("kind")->text()};
            for (const auto& number : panel()->shape()->numbers()) {
                const QLineEdit& line = field(number.field->name);
                all << str(number.field->name)
                    << (line.isEnabled() ? line.text().replace(QLocale().decimalPoint(), str("."))
                                         : str("-"));
            }
            return all.join(u' ');
        }
        bool becomes(const char* wanted) const {
            const bool does = until([&] {
                shop.agent->pump();
                return shows() == str(wanted);
            });
            if (!does)
                qWarning() << shows() << (panel() ? hint() : QString()) << shop.messages;
            return does && shop.settles();
        }
        void type(const char* name, const char* number) const {
            field(name).setFocus();
            field(name).selectAll();
            QTest::keyClicks(&field(name), Numbers::local(number));
        }
        void enter(const char* name, const char* number) const {
            type(name, number);
            QTest::keyClick(&field(name), Qt::Key_Return);
        }
        // Of the first object.
        bool brings(const char* frame) const {
            const bool does = until([&] {
                shop.agent->pump();
                return frameOf(shop, 0) == str(frame);
            });
            if (!does)
                qWarning() << frameOf(shop, 0) << shop.messages;
            return does && shop.settles();
        }
    };

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        QVERIFY(QDir(m_dir->path()).mkdir(str("run")));
        QVERIFY(QFile::setPermissions(file("run"), kAll));
        qputenv("XDG_RUNTIME_DIR", file("run").toUtf8());
        qputenv("HOBEL_TEST_FILES", "1"); // the slow host then works as the real one
    }

    // ---- One project

    void drawsAndSaves() {
        auto c = client(ProjectPath::untitled(), Mode::New);
        QVERIFY(c->state() == State::Finding);
        QVERIFY(until([&] { return c->view() != nullptr; }));
        QVERIFY(c->state() == State::Ready && c->isUntitled() && !c->hasUnsaved());
        QCOMPARE(objectsIn(*c), std::size_t(0));

        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QVERIFY(c->hasUnsaved());
        QVERIFY(until([&] { return objectsIn(*c) == 1; }));
        QCOMPARE(run(*c, "project.save"), str("no_path"));
        QCOMPARE(run(*c, "project.save-as", obj({{"path", file("a.hbl")}})), QString());
        QVERIFY(until([&] { return !c->isUntitled() && !c->hasUnsaved(); }));
        QCOMPARE(QFileInfo(c->shownPath()).fileName(), str("a.hbl"));

        // Many at once, in their order, without waiting.
        QStringList codes;
        const auto note = [&](const ProjectClient::Outcome& outcome) {
            const auto* error = std::get_if<proto::RpcError>(&outcome);
            codes << (error ? error->code() : str("ok"));
        };
        c->command(str("draw.rectangle"), rectangle(100), note);
        c->undo(note);
        c->undo(note);
        c->redo(note);
        c->undo(note);
        c->undo(note);
        QVERIFY(until([&] { return codes.size() == 6; }));
        QCOMPARE(codes, (QStringList{str("ok"), str("ok"), str("ok"), str("ok"), str("ok"),
                                     str("no_history")}));
        QVERIFY(until([&] { return objectsIn(*c) == 0; }));

        QStringList refused;
        c->close(
            {}, [&](const auto& outcome) { refused << std::get<proto::RpcError>(outcome).code(); });
        QVERIFY(c->state() == State::Closing);
        QVERIFY(until([&] { return !refused.isEmpty(); }));
        QCOMPARE(refused, QStringList{str("unsaved_changes")});
        QVERIFY(c->state() == State::Ready);
        c->close(obj({{"discard", true}}), [&](const auto&) { refused << str("again"); });
        QVERIFY(until([&] { return c->state() == State::Ended; }));
        QVERIFY(c->end() == End::Closed && refused.size() == 1);
    }

    // What someone else did meanwhile is never undone unseen.
    void undoesOnlyWhatWasSeen() {
        makeFile("a.hbl");
        const auto path = ProjectPath::of(file("a.hbl"), ProjectPath::For::Existing).value();
        auto c = ready(path, Mode::Open);
        QCOMPARE(run(*c, "draw.rectangle", rectangle(100)), QString());
        auto agent = join(path);
        QVERIFY(agent);
        QVERIFY(until([&] { return c->others().size() == 1; }));
        QCOMPARE(c->others().front().role, str("mcp"));
        QVERIFY(until([&] { return objectsIn(*c) == 2; }));

        // Blocks, so that this program reads nothing of what the window is told.
        const std::int64_t id = agent->sendCommand("draw.rectangle", rectangle(200));
        QVERIFY(agent->socket().waitForReadyRead(kLong));
        std::optional<proto::RpcError> error;
        bool isDone = false;
        c->undo([&](const ProjectClient::Outcome& outcome) {
            isDone = true;
            if (const auto* e = std::get_if<proto::RpcError>(&outcome))
                error = *e;
        });
        c->undo([](const auto&) { QFAIL("The second one was asked for just as blindly"); });
        QVERIFY(until([&] { return isDone; }));
        QVERIFY(error && error->code() == u"revision_conflict");
        QVERIFY(std::holds_alternative<QJsonObject>(agent->reply(id).outcome));
        QVERIFY(until([&] { return objectsIn(*c) == 3; }));
        isDone = false;
        error.reset();
        c->undo([&](const ProjectClient::Outcome& outcome) {
            isDone = std::holds_alternative<QJsonObject>(outcome);
        });
        QVERIFY(until([&] { return isDone && objectsIn(*c) == 2; }));
        agent.reset();
        QVERIFY(until([&] { return c->others().empty(); }));
    }

    // A preview comes back with the project's revision, which may be somebody else's change.
    void previewsShowNoChanges() {
        makeFile("a.hbl");
        const auto path = ProjectPath::of(file("a.hbl"), ProjectPath::For::Existing).value();
        auto c = ready(path, Mode::Open);
        auto agent = join(path);
        QVERIFY(agent);
        QCOMPARE(run(*c, "draw.rectangle", rectangle(100)), QString());
        QVERIFY(until([&] { return objectsIn(*c) == 2; }));

        const std::int64_t id = agent->sendCommand("draw.rectangle", rectangle(200));
        QVERIFY(agent->socket().waitForReadyRead(kLong));
        bool isShown = false;
        c->preview(str("draw.rectangle"), rectangle(300), [&](const auto& outcome) {
            isShown = std::holds_alternative<QJsonObject>(outcome);
        });
        QString code;
        c->undo([&](const ProjectClient::Outcome& outcome) {
            const auto* error = std::get_if<proto::RpcError>(&outcome);
            code = error ? error->code() : str("done");
        });
        QVERIFY(until([&] { return !code.isEmpty(); }));
        QVERIFY(isShown);
        QCOMPARE(code, str("revision_conflict"));
        QVERIFY(std::holds_alternative<QJsonObject>(agent->reply(id).outcome));
        QVERIFY(until([&] { return objectsIn(*c) == 3; }));
    }

    void cancelsOnlyWhatIsMeant() {
        write("many.dxf", manyLines(20000));
        makeFile("a.hbl");
        const auto path = ProjectPath::of(file("a.hbl"), ProjectPath::For::Existing).value();
        auto c = ready(path, Mode::Open);
        QStringList ended;
        const auto as = [&](const char* name) {
            return [&ended, name](const ProjectClient::Outcome& outcome) {
                ended << str(name) + (std::holds_alternative<QJsonObject>(outcome) ? u"" : u"!");
            };
        };
        c->command(str("project.import"),
                   obj({{"sheet", "s1"}, {"file", QJsonValue(file("many.dxf"))}}), as("import"));
        const auto second = c->command(str("draw.rectangle"), rectangle(100), as("second"));
        c->command(str("draw.rectangle"), rectangle(200), as("third"));
        c->cancel(second);
        QVERIFY(until([&] { return ended.size() == 2; }));
        QCOMPARE(ended, (QStringList{str("import"), str("third")}));
        QVERIFY(until([&] { return objectsIn(*c) == 20002; }));
        c->cancel(second);
        QCOMPARE(run(*c, "draw.rectangle", rectangle(300)), QString());
        QCOMPARE(ended.size(), 2);
    }

    void silentAndStopped() {
        makeFile("a.hbl");
        const auto path = ProjectPath::of(file("a.hbl"), ProjectPath::For::Existing).value();
        ClientTimes times;
        times.ping = std::chrono::milliseconds(50);
        times.silent = std::chrono::milliseconds(1000);
        auto c = ready(path, Mode::Open, times);
        const Process host(pidOf(path.shared()));
        QSignalSpy silence(c.get(), &ProjectClient::silentChanged);
        QTest::qWait(1500);
        QCOMPARE(silence.count(), 0);
        QVERIFY(host.hold());
        QVERIFY(until([&] { return c->isSilent(); }));
        c->waitLonger();
        QVERIFY(!c->isSilent());
        QVERIFY(until([&] { return c->isSilent(); }));
        QVERIFY(host.goOn());
        QVERIFY(until([&] { return !c->isSilent(); }));
        QVERIFY(c->canStop());
        QVERIFY(host.hold());
        QVERIFY(until([&] { return c->isSilent(); }));
        c->stop();
        QVERIFY(until([&] { return c->state() == State::Ended; }));
        QVERIFY(c->end() == End::Stopped);
        // The file is free again.
        c = ready(path, Mode::Open);
        QCOMPARE(objectsIn(*c), std::size_t(1));
    }

#ifdef Q_OS_LINUX
    // It does not matter which program started the host.
    void stopsTheHostOfAnother() {
        makeFile("a.hbl");
        const auto path = ProjectPath::of(file("a.hbl"), ProjectPath::For::Existing).value();
        auto agent = join(path, str(HOBEL_PROGRAM));
        QVERIFY(agent && agent->process);
        QVERIFY(!agent->command("project.open").contains(str("code")));
        auto c = ready(path, Mode::Open);
        QVERIFY(c->canStop());
        QVERIFY(Process(agent->process->processId()).hold());
        c->stop();
        QVERIFY(until([&] { return c->state() == State::Ended; }));
        QVERIFY(c->end() == End::Stopped && !c->canStop());
        QVERIFY(until([&] { return agent->process->state() == QProcess::NotRunning; }));
        QCOMPARE(agent->process->exitStatus(), QProcess::CrashExit);
        c = ready(path, Mode::Open);
        QCOMPARE(objectsIn(*c), std::size_t(1));
    }
#endif

    void cannotBeOpened() {
        QFile f(file("bad.hbl"));
        QVERIFY(f.open(QIODevice::WriteOnly) && f.write("no project") > 0);
        f.close();
        MainWindow window(hosts());
        window.show();
        window.openProject(file("bad.hbl"));
        QCOMPARE(window.projectCount(), 1);
        ProjectTab* tab = window.project(0);
        QVERIFY(until([&] { return tab->client().state() == State::Ended; }));
        QVERIFY(tab->client().end() == End::Failed);
        QVERIFY(!tab->client().error().message.isEmpty());
        QVERIFY(until([&] {
            return tab->findChild<QLabel*>(str("details"))
                ->text()
                .contains(tab->client().error().message);
        }));
        QVERIFY(!action(window, "Save")->isEnabled());
        QVERIFY(!action(window, "Export Sheet...")->isEnabled());
        // It may be another file by now.
        makeFile("good.hbl");
        QVERIFY(QFile::remove(file("bad.hbl")) && QFile::rename(file("good.hbl"), file("bad.hbl")));
        QVERIFY(press(tab, "Try Again"));
        QVERIFY(shows(window, 0));
        QVERIFY(action(window, "Save")->isEnabled());
        QVERIFY(action(window, "Export Sheet...")->isEnabled());
        tab->close();
        QVERIFY(until([&] { return window.projectCount() == 0; }));

        window.openProject(file("none.hbl"));
        QCOMPARE(window.projectCount(), 0);
        QVERIFY(press(question(window), "OK"));
    }

    // ---- Several

    // From a later start of the program, or the desktop.
    void filesArriveFromElsewhere() {
        makeFile("a.hbl");
        makeFile("b.hbl");
        MainWindow window(hosts());
        window.show();
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0));
        window.showMinimized();
        window.openPassed({file("a.hbl"), file("b.hbl")}, {});
        QVERIFY(!window.isMinimized());
        QCOMPARE(window.projectCount(), 2);
        QVERIFY(shows(window, 1));

        // Closing goes tab by tab. What arrives meanwhile stays open.
        makeFile("c.hbl");
        window.close();
        window.openPassed({file("c.hbl")}, {});
        QVERIFY(until([&] { return window.projectCount() == 2; }));
        QVERIFY(shows(window, 0) && shows(window, 1));
        QTest::qWait(300);
        QVERIFY(window.isVisible());
        QCOMPARE(window.projectCount(), 2);
        QCOMPARE(window.currentProject()->title(), str("c"));
    }

    // The condition of M3.
    void oneHostDies() {
        makeFile("a.hbl");
        makeFile("b.hbl");
        MainWindow window(hosts());
        window.show();
        window.openProject(file("a.hbl"));
        window.openProject(file("b.hbl"));
        QCOMPARE(window.projectCount(), 2);
        QVERIFY(shows(window, 0) && shows(window, 1));
        QCOMPARE(window.currentProject(), window.project(1));
        window.openProject(file("a.hbl"));
        QCOMPARE(window.projectCount(), 2);
        QCOMPARE(window.currentProject(), window.project(0));
        QVERIFY(draw(window, 0) && draw(window, 1));
        QCOMPARE(window.project(0)->title(), str("a*"));

        const Process host(pidOf(window.project(0)->client().path()));
        QVERIFY(host.kill());
        ProjectTab* dead = window.project(0);
        QVERIFY(until([&] { return dead->client().state() == State::Ended; }));
        QVERIFY(dead->client().end() == End::Crashed);
        QVERIFY(until([&] {
            return dead->findChild<QLabel*>(str("message"))->text() ==
                   str("This project stopped working.");
        }));
        QVERIFY(!action(window, "Undo")->isEnabled());

        // The other one goes on: drawing, undo and saving.
        QVERIFY(draw(window, 1, 100));
        window.findChild<QTabWidget*>()->setCurrentIndex(1);
        action(window, "Undo")->trigger();
        QVERIFY(until([&] { return objectsIn(window.project(1)->client()) == 2; }));
        action(window, "Save")->trigger();
        QVERIFY(until([&] { return window.project(1)->title() == u"b"; }));

        // And the first one comes back with what was not saved.
        QVERIFY(press(dead, "Reopen"));
        QVERIFY(shows(window, 0));
        QCOMPARE(objectsIn(dead->client()), std::size_t(2));
        QCOMPARE(dead->title(), str("a*"));
        QVERIFY(noteOf(dead).contains(str("are back")));
        window.findChild<QTabWidget*>()->setCurrentIndex(0);
        action(window, "Save")->trigger();
        QVERIFY(until([&] { return dead->title() == u"a"; }));
        window.close();
        QVERIFY(until([&] { return window.projectCount() == 0 && !window.isVisible(); }));
    }

    // Neither a file nor a word from the person: only the journal has it.
    void neverSavedAndKilled() {
        MainWindow window(hosts());
        window.show();
        window.newProject({600, 400});
        QVERIFY(shows(window, 0));
        ProjectTab* tab = window.project(0);
        // Before the first change there is no journal, and the same empty project comes again.
        QVERIFY(killHost(tab));
        QVERIFY(press(tab, "Reopen"));
        QVERIFY(shows(window, 0));
        QCOMPARE(tab->client().view()->sheets.front().size, (doc::Size{600, 400}));
        QCOMPARE(noteOf(tab), QString());

        QVERIFY(draw(window, 0) && draw(window, 0, 100));
        for (int round = 0; round < 2; ++round) {
            QVERIFY(killHost(tab));
            QVERIFY(press(tab, "Reopen"));
            QVERIFY(shows(window, 0));
            QCOMPARE(objectsIn(tab->client()), std::size_t(2));
            QCOMPARE(tab->title(), str("Untitled*"));
        }
        action(window, "Undo")->trigger();
        QVERIFY(until([&] { return objectsIn(tab->client()) == 1; }));
        action(window, "Save")->trigger();
        QVERIFY(chooseFile(window, file("saved.hbl")));
        QVERIFY(until([&] { return tab->title() == u"saved"; }));
        // Now it is found under its file, and nothing in it is unsaved.
        QVERIFY(killHost(tab));
        QVERIFY(press(tab, "Reopen"));
        QVERIFY(shows(window, 0));
        QCOMPARE(tab->title(), str("saved"));
        QCOMPARE(objectsIn(tab->client()), std::size_t(1));
        QCOMPARE(noteOf(tab), QString());
    }

    void namesWhatWasRunning() {
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.newProject({600, 400});
        QVERIFY(shows(window, 0) && draw(window, 0));
        ProjectTab* tab = window.project(0);
        auto& c = const_cast<ProjectClient&>(tab->client());
        QSignalSpy progress(&c, &ProjectClient::progress);
        c.command(str("test.slow"), obj({{"ms", 60000}}), {});
        QVERIFY(until([&] { return !progress.isEmpty(); }));
        QVERIFY(killHost(tab));
        QVERIFY(press(tab, "Reopen"));
        QVERIFY(shows(window, 0));
        QVERIFY(noteOf(tab).contains(str("test.slow was running")));
        QCOMPARE(objectsIn(tab->client()), std::size_t(1));
    }

    // As after a crash of the window, or of the computer.
    void opensWhatACrashLeft_data() {
        QTest::addColumn<bool>("isDamaged");
        QTest::newRow("whole") << false;
        QTest::newRow("damaged") << true;
    }
    void opensWhatACrashLeft() {
        QFETCH(bool, isDamaged);
        makeFile("a.hbl");
        {
            MainWindow window(hosts());
            window.openProject(file("a.hbl"));
            QVERIFY(shows(window, 0) && draw(window, 0));
            QVERIFY(killHost(window.project(0)));
        }
        if (isDamaged) {
            const QDir folder(qEnvironmentVariable("XDG_STATE_HOME") + str("/hobelcam/recovery"));
            const auto journals = folder.entryList({str("*.journal")}, QDir::Files, QDir::Time);
            QVERIFY(!journals.isEmpty());
            QFile journal(folder.filePath(journals.front()));
            QVERIFY(journal.open(QIODevice::ReadWrite) && journal.seek(journal.size() / 2));
            char changed = 0;
            QVERIFY(journal.peek(&changed, 1) == 1);
            changed = char(changed ^ 1);
            QVERIFY(journal.write(&changed, 1) == 1);
        }
        MainWindow window(hosts());
        window.show();
        window.openProject(file("a.hbl"));
        ProjectTab* tab = window.project(0);
        const auto* message = tab->findChild<QLabel*>(str("message"));
        QVERIFY(until([&] { return message->text().contains(str("before a crash")); }));
        QVERIFY(press(tab, "Recover"));
        if (isDamaged) {
            QVERIFY(until([&] { return message->text().contains(str("not be recovered")); }));
            QVERIFY(press(tab, "Open the Saved File"));
        }
        QVERIFY(shows(window, 0));
        QCOMPARE(objectsIn(tab->client()), std::size_t(isDamaged ? 1 : 2));
        QCOMPARE(tab->title(), isDamaged ? str("a") : str("a*"));
        if (isDamaged)
            return;
        // Given up, as the page said.
        action(window, "Close Project")->trigger();
        QVERIFY(press(question(window), "Don't Save"));
        QVERIFY(until([&] { return window.projectCount() == 0; }));
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0));
        QCOMPARE(objectsIn(window.project(0)->client()), std::size_t(1));
    }

    // At the start, for all of them and without knowing their names.
    void offersWhatACrashLeft() {
        const QByteArray state = qgetenv("XDG_STATE_HOME");
        const auto back = qScopeGuard([&] { qputenv("XDG_STATE_HOME", state); });
        qputenv("XDG_STATE_HOME", file("state").toUtf8());
        const auto dialogIn = [](const MainWindow& window) {
            UnsavedDialog* dialog = nullptr;
            (void)until([&] {
                dialog = window.findChild<UnsavedDialog*>();
                return dialog && dialog->isVisible();
            });
            return dialog;
        };
        const auto isAsked = [](MainWindow& window) {
            action(window, "Recover Unsaved...")->trigger();
            return !until([&] {
                return window.statusBar()->currentMessage().contains(str("nothing to recover"));
            });
        };
        makeFile("a.hbl");
        {
            MainWindow window(hosts());
            window.openProject(file("a.hbl"));
            window.newProject({600, 400});
            QVERIFY(shows(window, 0) && draw(window, 0));
            QVERIFY(shows(window, 1) && draw(window, 1));
            // Their hosts have them.
            QVERIFY(!isAsked(window));
            QVERIFY(killHost(window.project(0)));
            QVERIFY(killHost(window.project(1)));
        }
        {
            MainWindow window(hosts());
            window.show();
            window.offerUnsaved();
            UnsavedDialog* dialog = dialogIn(window);
            QVERIFY(dialog);
            auto* list = dialog->findChild<QListWidget*>(str("projects"));
            QCOMPARE(list->count(), 2);
            QVERIFY(list->item(0)->text().startsWith(str("Untitled")));
            QVERIFY(list->item(1)->text().startsWith(str("a, ")));
            // One after the other.
            list->item(0)->setCheckState(Qt::Unchecked);
            QVERIFY(dialog->findChild<QPushButton*>(str("recover"))->isEnabled());
            list->item(1)->setCheckState(Qt::Unchecked);
            QVERIFY(!dialog->findChild<QPushButton*>(str("recover"))->isEnabled());
            list->item(1)->setCheckState(Qt::Checked);
            QVERIFY(press(dialog, "Recover"));
            QCOMPARE(window.projectCount(), 1);
            QVERIFY(shows(window, 0));
            QCOMPARE(window.project(0)->title(), str("a*"));
            QCOMPARE(objectsIn(window.project(0)->client()), std::size_t(2));
            QVERIFY(until([&] { return !window.findChild<UnsavedDialog*>(); }));

            // The other one is still there, now and later.
            action(window, "Recover Unsaved...")->trigger();
            dialog = dialogIn(window);
            QVERIFY(dialog);
            QCOMPARE(dialog->findChild<QListWidget*>(str("projects"))->count(), 1);
            QVERIFY(press(dialog, "Not Now"));
            QCOMPARE(window.projectCount(), 1);
            action(window, "Save")->trigger();
            QVERIFY(until([&] { return window.project(0)->title() == u"a"; }));
        }
        MainWindow window(hosts());
        window.show();
        window.offerUnsaved();
        UnsavedDialog* dialog = dialogIn(window);
        QVERIFY(dialog);
        QVERIFY(press(dialog, "Recover"));
        QVERIFY(shows(window, 0));
        QCOMPARE(window.project(0)->title(), str("Untitled*"));
        QCOMPARE(objectsIn(window.project(0)->client()), std::size_t(1));
        action(window, "Close Project")->trigger();
        QVERIFY(press(question(window), "Don't Save"));
        QVERIFY(until([&] { return window.projectCount() == 0; }));
        QVERIFY(!isAsked(window));
        // At the start nothing is said about that.
        window.statusBar()->clearMessage();
        window.offerUnsaved();
        QTest::qWait(500);
        QVERIFY(!window.findChild<UnsavedDialog*>());
        QCOMPARE(window.statusBar()->currentMessage(), QString());
    }

    // What cannot be recovered now is said with the reason, but only to somebody who asks.
    void saysWhatCannotBeRecovered() {
        const QByteArray state = qgetenv("XDG_STATE_HOME");
        const auto back = qScopeGuard([&] { qputenv("XDG_STATE_HOME", state); });
        qputenv("XDG_STATE_HOME", file("state").toUtf8());
        const auto recover = [](MainWindow& window) {
            action(window, "Recover Unsaved...")->trigger();
            UnsavedDialog* dialog = nullptr;
            (void)until([&] {
                dialog = window.findChild<UnsavedDialog*>();
                return dialog && dialog->isVisible();
            });
            return dialog;
        };
        QVERIFY(QDir().mkdir(file("stick")));
        makeFile("stick/a.hbl");
        makeFile("b.hbl");
        {
            MainWindow window(hosts());
            window.openProject(file("stick/a.hbl"));
            window.openProject(file("b.hbl"));
            for (int i = 0; i < 2; ++i) {
                QVERIFY(shows(window, i) && draw(window, i));
                QVERIFY(killHost(window.project(i)));
            }
        }
        QVERIFY(QDir().rename(file("stick"), file("away")));
        {
            // Behind those that can be recovered, and without a box.
            MainWindow window(hosts());
            window.show();
            window.offerUnsaved();
            UnsavedDialog* dialog = nullptr;
            QVERIFY(until([&] { return (dialog = window.findChild<UnsavedDialog*>()); }));
            auto* list = dialog->findChild<QListWidget*>(str("projects"));
            QCOMPARE(list->count(), 2);
            QVERIFY(list->item(0)->text().startsWith(str("b, ")));
            QCOMPARE(list->item(0)->checkState(), Qt::Checked);
            QVERIFY(list->item(1)->text().startsWith(str("a, ")));
            QVERIFY(list->item(1)->text().contains(str("Its folder is not there")));
            QVERIFY(!(list->item(1)->flags() & Qt::ItemIsUserCheckable));
            QVERIFY(!list->item(1)->data(Qt::CheckStateRole).isValid());
            QCOMPARE(dialog->chosen().size(), std::size_t(1));
            QVERIFY(press(dialog, "Recover"));
            QCOMPARE(window.projectCount(), 1);
            QVERIFY(shows(window, 0));
            action(window, "Save")->trigger();
            QVERIFY(until([&] { return window.project(0)->title() == u"b"; }));
        }
        {
            // Not at every start. Asked for while that one still looks, it is.
            MainWindow window(hosts());
            window.show();
            window.offerUnsaved();
            QTest::qWait(1000);
            QVERIFY(!window.findChild<UnsavedDialog*>());
            QCOMPARE(window.statusBar()->currentMessage(), QString());
            window.offerUnsaved();
            UnsavedDialog* dialog = recover(window);
            QVERIFY(dialog);
            QCOMPARE(dialog->findChild<QListWidget*>(str("projects"))->count(), 1);
            QVERIFY(!dialog->findChild<QPushButton*>(str("recover")));
            QVERIFY(dialog->findChild<QLabel*>(str("about"))
                        ->text()
                        .contains(str("cannot be recovered")));
            QVERIFY(dialog->chosen().empty());
            QVERIFY(press(dialog, "Close"));
            QVERIFY(until([&] { return !window.findChild<UnsavedDialog*>(); }));
        }
        QVERIFY(QDir().rename(file("away"), file("stick")));
        MainWindow window(hosts());
        window.show();
        UnsavedDialog* dialog = recover(window);
        QVERIFY(dialog && press(dialog, "Recover"));
        QVERIFY(shows(window, 0));
        QCOMPARE(window.project(0)->title(), str("a*"));
    }

    // The look of the start goes on for a moment. It is said that the program is at it.
    void asksWhileItLooks() {
        const QByteArray state = qgetenv("XDG_STATE_HOME");
        const auto back = qScopeGuard([&] { qputenv("XDG_STATE_HOME", state); });
        qputenv("XDG_STATE_HOME", file("state").toUtf8());
        MainWindow window(hosts());
        const auto message = [&] { return window.statusBar()->currentMessage(); };
        for (int i = 0; i < 2; ++i) {
            window.offerUnsaved();
            QCOMPARE(message(), QString());
            action(window, "Recover Unsaved...")->trigger();
            action(window, "Recover Unsaved...")->trigger();
            QVERIFY(message().startsWith(str("Looking")));
            QVERIFY(until([&] { return message() == str("There is nothing to recover."); }));
            window.statusBar()->clearMessage();
        }
    }

    // Each of the states has its reason, also one that a later program has added.
    void readsWhatIsUnsaved() {
        QVERIFY(!shell::readUnsaved("Error"));
        QVERIFY(!shell::readUnsaved("{}"));
        const auto none = shell::readUnsaved(R"({"projects": []})");
        QVERIFY(none && none->projects.empty() && none->left.empty());
        QStringList reasons;
        for (const char* state :
             {"other_version", "no_folder", "other_file", "unreadable", "something_new"}) {
            const QJsonObject each = obj({{"path", "/nowhere/a.hbl"},
                                          {"untitled", false},
                                          {"changed", "2026-12-26T10:00:00Z"},
                                          {"state", state},
                                          {"record", "/records/17.journal"}});
            const auto read = shell::readUnsaved(
                QJsonDocument(QJsonObject{{str("projects"), QJsonArray{each}}}).toJson());
            QVERIFY(read && read->projects.empty());
            QCOMPARE(read->left.size(), std::size_t(1));
            QCOMPARE(read->left[0].file, str("/nowhere/a.hbl"));
            QVERIFY(read->left[0].changed.isValid());
            QVERIFY(!read->left[0].why.isEmpty() && !reasons.contains(read->left[0].why));
            reasons << read->left[0].why;
        }
        QVERIFY(reasons[3].contains(str("17.journal")));
        // The folder was still there when the list was made.
        const auto gone =
            shell::readUnsaved(R"({"projects": [{"path": "/nowhere/a.hbl", "state": "unsaved"}]})");
        QVERIFY(gone && gone->projects.empty());
        QCOMPARE(gone->left.size(), std::size_t(1));
        QCOMPARE(gone->left[0].file, str("/nowhere/a.hbl"));
        QVERIFY(!gone->left[0].why.isEmpty());
    }

    // Somebody else has recovered it while the window was asking.
    void offeredButGone() {
        const QByteArray state = qgetenv("XDG_STATE_HOME");
        const auto back = qScopeGuard([&] { qputenv("XDG_STATE_HOME", state); });
        qputenv("XDG_STATE_HOME", file("state").toUtf8());
        makeFile("a.hbl");
        {
            MainWindow window(hosts());
            window.newProject({600, 400});
            window.openProject(file("a.hbl"));
            QVERIFY(shows(window, 0) && draw(window, 0));
            QVERIFY(shows(window, 1) && draw(window, 1));
            QVERIFY(killHost(window.project(0)) && killHost(window.project(1)));
        }
        MainWindow window(hosts());
        window.show();
        window.offerUnsaved();
        QVERIFY(until([&] { return window.findChild<UnsavedDialog*>() != nullptr; }));
        QVERIFY(QDir(file("state")).removeRecursively());
        QVERIFY(press(window.findChild<UnsavedDialog*>(), "Recover"));
        QCOMPARE(window.projectCount(), 2);
        for (int i = 0; i < 2; ++i) {
            ProjectTab* tab = window.project(i);
            if (tab->client().isUntitled()) {
                // No empty project that looks as if it were the one that was lost.
                const auto* message = tab->findChild<QLabel*>(str("message"));
                QVERIFY(
                    until([&] { return message->text().contains(str("could not be recovered")); }));
            } else {
                QVERIFY(shows(window, i));
                QCOMPARE(tab->title(), str("a"));
            }
        }
    }

    void savesAs() {
        makeFile("old.hbl");
        MainWindow window(hosts());
        window.show();
        window.newProject({600, 400});
        QVERIFY(shows(window, 0));
        QCOMPARE(window.project(0)->title(), str("Untitled"));
        QCOMPARE(window.project(0)->client().view()->sheets.front().size, (doc::Size{600, 400}));
        QVERIFY(draw(window, 0));
        // Not over a file before that was agreed.
        const auto old = [&] {
            QFile f(file("old.hbl"));
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        const QByteArray before = old();
        action(window, "Save")->trigger();
        QVERIFY(chooseFile(window, file("old.hbl")));
        QVERIFY(press(question(window), "Cancel"));
        QTest::qWait(50);
        QCOMPARE(old(), before);
        QVERIFY(window.project(0)->client().isUntitled());
        action(window, "Save")->trigger();
        QVERIFY(chooseFile(window, file("old.hbl")));
        QVERIFY(press(question(window), "Overwrite"));
        QVERIFY(until([&] { return window.project(0)->title() == u"old"; }));
        QVERIFY(old() != before);

        // Changed by another program.
        QVERIFY(draw(window, 0));
        QFile f(file("old.hbl"));
        QVERIFY(f.open(QIODevice::Append) && f.write("x") == 1);
        f.close();
        const QByteArray theirs = old();
        action(window, "Save")->trigger();
        QVERIFY(press(question(window), "Save As..."));
        QVERIFY(chooseFile(window, file("mine.hbl")));
        QVERIFY(until([&] { return window.project(0)->title() == u"mine"; }));
        QCOMPARE(old(), theirs);
        QVERIFY(QFile::exists(file("mine.hbl")));
    }

    void leavesOneAfterTheOther() {
        MainWindow window(hosts());
        window.show();
        window.newProject({600, 400});
        window.newProject({600, 400});
        QVERIFY(shows(window, 0) && shows(window, 1));
        QVERIFY(draw(window, 0) && draw(window, 1));
        window.close();
        QVERIFY(window.isVisible());
        QVERIFY(press(question(window), "Cancel"));
        QTest::qWait(50);
        QCOMPARE(window.projectCount(), 2);
        QVERIFY(window.project(0)->isReady() && window.project(1)->isReady());

        window.close();
        QVERIFY(press(question(window), "Don't Save"));
        QVERIFY(until([&] { return window.projectCount() == 1; }));
        QVERIFY(press(question(window), "Save"));
        QVERIFY(chooseFile(window, file("last.hbl")));
        QVERIFY(until([&] { return window.projectCount() == 0 && !window.isVisible(); }));
        QVERIFY(QFile::exists(file("last.hbl")));
    }

    // Asked for again while its tab was closing. It counts only if the tab does close then, and not
    // if the window is told to close after that.
    void opensAgainWhatWasClosing() {
        makeFile("a.hbl");
        MainWindow window(hosts());
        window.show();
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0) && draw(window, 0));
        window.close();
        QVERIFY(question(window));
        window.openPassed({file("a.hbl")}, {});
        QVERIFY(press(question(window), "Cancel"));
        QTest::qWait(50);
        QCOMPARE(window.projectCount(), 1);

        action(window, "Close Project")->trigger();
        QVERIFY(press(question(window), "Don't Save"));
        QVERIFY(until([&] { return window.projectCount() == 0; }));
        QTest::qWait(100);
        QCOMPARE(window.projectCount(), 0);

        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0) && draw(window, 0));
        const QPointer<ProjectTab> old = window.project(0);
        action(window, "Close Project")->trigger();
        QVERIFY(question(window));
        window.openPassed({file("a.hbl")}, {});
        QVERIFY(press(question(window), "Don't Save"));
        QVERIFY(until([&] { return !old && window.projectCount() == 1; }));
        QVERIFY(shows(window, 0) && draw(window, 0));

        window.close();
        QVERIFY(question(window));
        window.openPassed({file("a.hbl")}, {});
        window.close();
        QVERIFY(press(question(window), "Don't Save"));
        QVERIFY(until([&] { return window.projectCount() == 0 && !window.isVisible(); }));
    }

    // Others are named before they are thrown out.
    void closesForOthersToo() {
        makeFile("a.hbl");
        MainWindow window(hosts());
        window.show();
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0));
        auto agent = join(ProjectPath::of(file("a.hbl"), ProjectPath::For::Existing).value());
        QVERIFY(agent);
        QVERIFY(until([&] { return window.project(0)->client().others().size() == 1; }));
        action(window, "Close Project")->trigger();
        QMessageBox* box = question(window);
        QVERIFY(box && box->text().contains(str("an agent")));
        QVERIFY(press(box, "Cancel"));
        QTest::qWait(50);
        QVERIFY(agent->isConnected() && window.project(0)->isReady());
        action(window, "Close Project")->trigger();
        QVERIFY(press(question(window), "Close"));
        QVERIFY(until([&] { return window.projectCount() == 0; }));
        QVERIFY(agent->isClosed());
    }

    void showsSheets() {
        MainWindow window(hosts());
        window.show();
        window.newProject({600, 400});
        QVERIFY(shows(window, 0));
        auto* list = window.project(0)->findChild<QTreeWidget*>(str("sheets"));
        QVERIFY(list && list->isVisible() && list->topLevelItemCount() == 1);
        auto& c = const_cast<ProjectClient&>(window.project(0)->client());
        QCOMPARE(run(c, "sheet.duplicate", obj({{"id", str("s1")}})), QString());
        QVERIFY(until([&] { return list->topLevelItemCount() == 2; }));
        QCOMPARE(window.project(0)->canvas().sheet(), str("s1"));
        list->setCurrentItem(list->topLevelItem(1));
        const doc::Id second = window.project(0)->canvas().sheet();
        QVERIFY(second != str("s1"));
        // Stays there when something changes, and moves when its sheet goes.
        QVERIFY(draw(window, 0));
        QCOMPARE(window.project(0)->canvas().sheet(), second);
        QCOMPARE(list->indexOfTopLevelItem(list->currentItem()), 1);
        action(window, "Undo")->trigger();
        action(window, "Undo")->trigger();
        QVERIFY(until([&] { return list->topLevelItemCount() == 1; }));
        QCOMPARE(window.project(0)->canvas().sheet(), str("s1"));
    }

    // ---- Selecting and moving

    void movesWithTheMouse() {
        Workshop shop(3);
        shop.click({10, 25});
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        shop.click({110, 25}, Qt::ShiftModifier);
        QVERIFY(shop.settles());
        QCOMPARE(shop.known(), (QStringList{str("v1"), str("v2")}));

        // Shown before the host knows of it, and then as the host has it.
        shop.press({10, 25});
        shop.go({15, 50});
        shop.go({20, 75});
        shop.release({20, 75});
        const auto by = *placeOf(shop.canvas().view(), "v1") - geom::Vec2{10, 10};
        QVERIFY(std::hypot(by.x - 10, by.y - 50) < 2);
        QVERIFY(isAt(shop.canvas().view(), "v2", geom::Vec2{110, 10} + by));
        QVERIFY(isAt(shop.project().view(), "v1", {10, 10}));
        QVERIFY(shop.settles());
        QVERIFY(isAt(shop.project().view(), "v1", geom::Vec2{10, 10} + by));
        QVERIFY(isAt(shop.project().view(), "v2", geom::Vec2{110, 10} + by));
        QVERIFY(isAt(shop.project().view(), "v3", {210, 10}));
        QCOMPARE(shop.canvas().view(), shop.project().view());

        // One step to undo, and what the arrow keys do is sent before the undo.
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.settles());
        QVERIFY(isAt(shop.canvas().view(), "v1", {10, 10}));
        QVERIFY(isAt(shop.canvas().view(), "v2", {110, 10}));
        QTest::keyPress(&shop.canvas(), Qt::Key_Up);
        action(shop.window, "Undo")->trigger();
        QTest::keyRelease(&shop.canvas(), Qt::Key_Up);
        QVERIFY(shop.settles());
        QVERIFY(isAt(shop.canvas().view(), "v1", {10, 10}));
        action(shop.window, "Redo")->trigger();
        QVERIFY(shop.settles());
        QVERIFY(isAt(shop.canvas().view(), "v1", {10, 11}));

        action(shop.window, "Delete")->trigger();
        QVERIFY(!placeOf(shop.canvas().view(), "v1") && !placeOf(shop.canvas().view(), "v2"));
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
        QVERIFY(until([&] { return shop.selected().isEmpty(); }));
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.settles());
        action(shop.window, "Select All")->trigger();
        QCOMPARE(shop.selected().size(), 3);
        action(shop.window, "Select None")->trigger();
        QVERIFY(shop.selected().isEmpty());
        QCOMPARE(shop.messages, QStringList{});
    }

    // The reply comes before the view with the edit. Nothing jumps back in between.
    void staysWhereItWasPut() {
        auto c = ready(ProjectPath::untitled(), Mode::New);
        WorkingCopy copy(*c);
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QVERIFY(until([&] { return objectsIn(*c) == 1 && copy.view() == c->view(); }));
        int changes = 0;
        QStringList places;
        connect(&copy, &WorkingCopy::changed, c.get(), [&] {
            const auto place = placeOf(copy.view(), "v1");
            places << (place ? QString::number(place->x) : str("none"));
            ++changes;
        });
        for (int i = 1; i <= 3; ++i) {
            copy.move({str("v1")}, {5, 0});
            QVERIFY(until([&] { return isAt(c->view(), "v1", {10.0 + 5 * i, 10}); }));
            places.removeDuplicates();
            QCOMPARE(places, QStringList{QString::number(10 + 5 * i)});
            places.clear();
        }
        QVERIFY(changes >= 6); // at once, and with the view
        copy.remove({str("v1")});
        QVERIFY(until([&] { return objectsIn(*c) == 0; }));
        places.removeDuplicates();
        QCOMPARE(places, QStringList{str("none")});
    }

    // A new shape has the moves before it in it.
    void showsTheLastShape() {
        auto c = ready(ProjectPath::untitled(), Mode::New);
        WorkingCopy copy(*c);
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QVERIFY(until([&] { return objectsIn(*c) == 1 && copy.view() == c->view(); }));
        copy.move({str("v1")}, {5, 0});
        const auto shape = [&] { return copy.view()->sheets[0].layers[0].drawables.at(0); };
        copy.reshape({{str("v1"), str("node.reverse"), obj({{"objects", "v1"}}), shape()}}, {});
        QVERIFY(isAt(copy.view(), "v1", {15, 10}));
        QVERIFY(until([&] { return isAt(c->view(), "v1", {15, 10}) && !copy.isBehind(); }));
        // One without any outline is gone.
        const auto none = std::make_shared<proto::Drawable>(proto::Drawable{str("v1"), {}});
        copy.reshape({{str("v1"), str("node.remove"),
                       obj({{"object", "v1"}, {"nodes", QJsonArray{0, 1, 2, 3}}}), none}},
                     {});
        QVERIFY(copy.view()->sheets[0].layers[0].drawables.empty());
        QVERIFY(until([&] { return objectsIn(*c) == 0; }));
    }

    void showsWhatAnotherSelects() {
        Workshop shop(3);
        QVERIFY(shop.agent->command("selection.set", obj({{"select", "v2 v3"}}))
                    .contains(str("value")));
        QVERIFY(until([&] { return shop.selected() == QStringList({str("v2"), str("v3")}); }));
        // Not under the hand of the person, but after it.
        shop.press({300, 300});
        shop.go({350, 350});
        QVERIFY(
            shop.agent->command("selection.set", obj({{"select", "v1"}})).contains(str("value")));
        QVERIFY(shop.settles() && shop.settles());
        QCOMPARE(shop.selected().size(), 2);
        shop.key(Qt::Key_Escape);
        QVERIFY(until([&] { return shop.selected() == QStringList{str("v1")}; }));
        // The person's own comes after it, so it counts.
        QVERIFY(
            shop.agent->command("selection.set", obj({{"select", "all"}})).contains(str("value")));
        shop.click({210, 25});
        QVERIFY(shop.settles() && shop.settles());
        QCOMPARE(shop.selected(), QStringList{str("v3")});
        QCOMPARE(shop.known(), QStringList{str("v3")});
        // What someone deletes is no longer selected.
        QVERIFY(doneAt(shop.agent->command("arrange.delete", obj({{"objects", "v3"}}))) > 0);
        QVERIFY(until([&] { return shop.selected().isEmpty(); }));
    }

    // Test 1 of docs/protocol.md.
    void nobodyIsInTheWay() {
        Workshop shop(3);
        QCOMPARE(doneAt(shop.agent->command(
                     "draw.circle",
                     obj({{"on", "l1"}, {"centre", QJsonArray{300, 300}}, {"radius", 20}}))) > 0,
                 true);
        QVERIFY(until([&] { return objectsIn(shop.project()) == 4; }));
        int sent = 0;
        int refused = 0;
        std::deque<std::int64_t> waiting;
        QTimer busy;
        connect(&busy, &QTimer::timeout, &shop.window, [&] {
            shop.agent->pump();
            while (!waiting.empty() && shop.agent->replies.contains(waiting.front())) {
                refused += doneAt(Peer::content(shop.agent->replies.at(waiting.front()))) < 0;
                waiting.pop_front();
            }
            if (waiting.empty()) { // a connection may have one command at a time
                waiting.push_back(shop.agent->sendCommand(
                    "transform.move", obj({{"objects", "v4"}, {"by", QJsonArray{0.125, 0}}})));
                ++sent;
            }
        });
        busy.start(0);
        geom::Vec2 at{10, 10};
        for (int i = 0; i < 25; ++i) {
            const double step = i % 2 ? -20 : 20;
            const geom::Vec2 side{at.x, at.y + 15};
            shop.click(side);
            QCOMPARE(shop.selected(), QStringList{str("v1")});
            shop.press(side);
            shop.go(side + geom::Vec2{0, step / 2});
            shop.go(side + geom::Vec2{0, step});
            shop.release(side + geom::Vec2{0, step});
            // Again, before the view of the first has come.
            at = *placeOf(shop.canvas().view(), "v1");
            QVERIFY(!isAt(shop.project().view(), "v1", at));
            shop.key(Qt::Key_Right);
            at.x += 1;
            QVERIFY(isAt(shop.canvas().view(), "v1", at));
            shop.click({110, 25});
            QCOMPARE(shop.selected(), QStringList{str("v2")});
            shop.key(Qt::Key_Up);
            shop.key(Qt::Key_Down);
            QVERIFY(until([&] { return sent > 2 * i; })); // so that they are in between
        }
        busy.stop();
        while (!waiting.empty()) {
            refused += doneAt(Peer::content(shop.agent->reply(waiting.front()))) < 0;
            waiting.pop_front();
        }
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{});
        QCOMPARE(refused, 0);
        const auto check = [&](const proto::ViewPtr& view) {
            return isAt(view, "v1", at) && isAt(view, "v2", {110, 10}) &&
                   isAt(view, "v3", {210, 10}) && isAt(view, "v4", {280 + 0.125 * sent, 280});
        };
        QVERIFY(check(shop.project().view()) && check(shop.canvas().view()));
        QCOMPARE(shop.known(), QStringList{str("v2")});
    }

    // Test 3 of docs/protocol.md.
    void refusesWhatAnotherChanged() {
        Workshop shop(4);
        const auto other = [&](const char* name, const QJsonObject& args) {
            return doneAt(shop.agent->command(name, args)) > 0;
        };
        const auto moved = [](const char* ids) {
            return obj({{"objects", ids}, {"by", QJsonArray{0, 100}}});
        };
        // Changed after the drag began, whether or not the window has heard of it since.
        for (const bool isKnown : {false, true}) {
            const geom::Vec2 was = *placeOf(shop.project().view(), "v1");
            const geom::Vec2 side = was + geom::Vec2{0, 15};
            shop.press(side);
            shop.go(side + geom::Vec2{10, 0});
            QVERIFY(other("transform.move", moved("v1")));
            const geom::Vec2 now = was + geom::Vec2{0, 100};
            if (isKnown)
                QVERIFY(until([&] { return isAt(shop.canvas().view(), "v1", now); }));
            shop.go(side + geom::Vec2{20, 0});
            shop.release(side + geom::Vec2{20, 0});
            QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
            QCOMPARE(
                shop.messages,
                QStringList{str("Another program changed this meanwhile: v1. Nothing was moved.")});
            shop.messages.clear();
            QVERIFY(shop.settles());
            QVERIFY(isAt(shop.canvas().view(), "v1", now) &&
                    isAt(shop.project().view(), "v1", now));
            // Now that it has been seen, it works.
            shop.key(Qt::Key_Right);
            QVERIFY(shop.settles());
            QCOMPARE(shop.messages, QStringList{});
            QVERIFY(isAt(shop.project().view(), "v1", now + geom::Vec2{1, 0}));
        }

        // Also if the window itself moved it after the other did.
        shop.click({110, 25});
        shop.press({110, 25});
        shop.go({120, 25});
        QVERIFY(other("transform.move", moved("v2")));
        QCOMPARE(run(shop.project(), "transform.move", moved("v2")), QString());
        shop.go({130, 25});
        shop.release({130, 25});
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QCOMPARE(shop.messages.takeFirst(),
                 str("Another program changed this meanwhile: v2. Nothing was moved."));
        QVERIFY(shop.settles());
        QVERIFY(isAt(shop.canvas().view(), "v2", {110, 210}));

        // Deleted, while an arrow key is held.
        shop.click({210, 25});
        QTest::keyPress(&shop.canvas(), Qt::Key_Up);
        QVERIFY(other("arrange.delete", obj({{"objects", "v3"}})));
        QTest::keyRelease(&shop.canvas(), Qt::Key_Up);
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QCOMPARE(shop.messages.takeFirst(),
                 str("Another program changed this meanwhile: v3. Nothing was moved."));
        QVERIFY(shop.settles());
        QVERIFY(!placeOf(shop.canvas().view(), "v3"));

        // A group. No command changes a member of one yet, so the group itself goes.
        QVERIFY(draw(shop.window, 0, 410));
        QCOMPARE(run(shop.project(), "arrange.group", obj({{"objects", "v4 v5"}})), QString());
        QVERIFY(shop.settles());
        QVERIFY(!placeOf(shop.project().view(), "v4"));
        shop.press({310, 25});
        QCOMPARE(shop.selected().size(), 1);
        const QByteArray group = shop.selected().constFirst().toLatin1();
        QVERIFY(group != "v4" && isAt(shop.project().view(), group.constData(), {310, 10}));
        shop.go({310, 45});
        QVERIFY(other("arrange.ungroup", obj({{"objects", str(group.constData())}})));
        shop.go({310, 65});
        shop.release({310, 65});
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY(shop.messages[0].endsWith(str("Nothing was moved.")));
        QVERIFY(shop.settles());
        QVERIFY(!placeOf(shop.canvas().view(), group.constData()));
        QVERIFY(isAt(shop.canvas().view(), "v4", {310, 10}));
    }

    // More than an edit may name.
    // What the host is asked for is the exact place, and not that of the pointer.
    void snaps() {
        QSettings().remove(str("view/snap"));
        Workshop shop(3);
        QAction& snapping = *action(shop.window, "Snap to Objects");
        QVERIFY(snapping.isCheckable() && snapping.isChecked());
        const double pixel = 1.0 / shop.canvas().camera().scale();
        // The lower left corner of v1 onto the upper right one of v2, each missed by two pixels.
        const auto drag = [&](geom::Vec2 from) {
            shop.press(from + geom::Vec2{2 * pixel, 0});
            shop.go({100, 100});
            shop.go({160 + 2 * pixel, 40 - 2 * pixel});
            shop.release({160 + 2 * pixel, 40 - 2 * pixel});
            return shop.settles();
        };
        QVERIFY(drag({10, 10}));
        QCOMPARE(frameOf(shop, 0), str("160.00,40.00 210.00,70.00"));
        shop.window.project(0)->canvas().leaveGesture();
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return frameOf(shop, 0) == u"10.00,10.00 60.00,40.00"; }));
        // Switched off, in the projects that are open and in those to come.
        snapping.trigger();
        QCOMPARE(QSettings().value(str("view/snap")).toBool(), false);
        QVERIFY(drag({10, 10}));
        QVERIFY(frameOf(shop, 0) != u"160.00,40.00 210.00,70.00");
        MainWindow second(hosts());
        QVERIFY(!action(second, "Snap to Objects")->isChecked());
        shop.window.newProject({600, 400});
        QVERIFY(shows(shop.window, 1));
        QVERIFY(!shop.window.project(1)->canvas().isSnapping());
        snapping.trigger();
        QVERIFY(shop.window.project(0)->canvas().isSnapping());
        QVERIFY(shop.window.project(1)->canvas().isSnapping());
        QCOMPARE(QSettings().value(str("view/snap")).toBool(), true);
    }

    void movesVeryMany() {
        Workshop shop(1);
        QCOMPARE(run(shop.project(), "transform.array",
                     obj({{"objects", "v1"},
                          {"kind", "grid"},
                          {"columns", 40},
                          {"rows", 40},
                          {"spacing", QJsonArray{2, 2}}})),
                 QString());
        QVERIFY(until([&] { return objectsIn(shop.project()) == 1600; }));
        action(shop.window, "Select All")->trigger();
        shop.key(Qt::Key_Up);
        shop.key(Qt::Key_Up);
        QVERIFY(isAt(shop.canvas().view(), "v1", {10, 12}));
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{});
        QVERIFY(isAt(shop.project().view(), "v1", {10, 12}));
        QVERIFY(isAt(shop.project().view(), "v1600", *placeOf(shop.canvas().view(), "v1600")));
        QCOMPARE(shop.known().size(), 1024); // a page

        // Someone else selects something first. Then the edit would be about other objects.
        QTest::keyPress(&shop.canvas(), Qt::Key_Up);
        QVERIFY(
            shop.agent->command("selection.set", obj({{"select", "v1"}})).contains(str("value")));
        QTest::keyRelease(&shop.canvas(), Qt::Key_Up);
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QCOMPARE(shop.messages.takeFirst(),
                 str("Another program changed the selection meanwhile. Nothing was moved."));
        QVERIFY(shop.settles());
        QVERIFY(isAt(shop.canvas().view(), "v1", {10, 12}));
        QVERIFY(until([&] { return shop.selected() == QStringList{str("v1")}; }));

        // On the way back it takes more than a page to read.
        QVERIFY(
            shop.agent->command("selection.set", obj({{"select", "all"}})).contains(str("value")));
        QVERIFY(until([&] { return shop.selected().size() == 1600; }));
        shop.key(Qt::Key_Delete);
        action(shop.window, "Delete")->trigger();
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(0));
        QCOMPARE(shop.messages, QStringList{});
    }

    // ---- Sheets and layers

    void changesLayers() {
        Workshop shop(1);
        const Lists lists{shop};
        const QString first = lists.names("layers").value(0);
        QCOMPARE(lists.names("layers").size(), 1);

        // A new one is above and active, and is one step to undo.
        action(shop.window, "Add Layer")->trigger();
        QVERIFY(until([&] { return lists.names("layers").size() == 2; }));
        QVERIFY(shop.settles());
        auto sheet = lists.sheets().front();
        QCOMPARE(sheet.activeLayer, sheet.layers[1].id);
        auto onSheet = rectangle(110);
        onSheet.insert(str("on"), str("s1"));
        QCOMPARE(run(shop.project(), "draw.rectangle", onSheet), QString());
        QVERIFY(shop.settles());
        QCOMPARE(lists.sheets().front().layers[1].drawables.size(), std::size_t(1));
        action(shop.window, "Undo")->trigger();
        action(shop.window, "Undo")->trigger();
        QVERIFY(lists.become("layers", {first}));
        action(shop.window, "Redo")->trigger();
        QVERIFY(until([&] { return lists.names("layers").size() == 2; }));

        lists.choose("layers", 0);
        action(shop.window, "Rename Layer")->trigger();
        lists.type("layers", "Kerf");
        QVERIFY(shop.settles());
        QCOMPARE(lists.sheets().front().layers[1].name, str("Kerf"));
        QTest::keyClick(&lists.list("layers"), Qt::Key_Down, Qt::AltModifier);
        QVERIFY(lists.become("layers", {first, str("Kerf")}));

        // What is hidden or locked cannot be picked.
        lists.choose("layers", 0);
        const auto shown = [&] { return lists.list("layers").topLevelItem(0); };
        for (const int column : {3, 4}) {
            const auto change = column == 3 ? Qt::Unchecked : Qt::Checked;
            shown()->setCheckState(column, change);
            QVERIFY(shop.settles());
            const auto layer = lists.sheets().front().layers[1];
            QVERIFY(column == 3 ? !layer.visible : layer.locked);
            shop.click({10, 25});
            QVERIFY(shop.selected().isEmpty());
            shown()->setCheckState(column, change == Qt::Checked ? Qt::Unchecked : Qt::Checked);
            QVERIFY(shop.settles());
        }
        shop.click({10, 25});
        QCOMPARE(shop.selected(), QStringList{str("v1")});

        lists.choose("layers", 1);
        action(shop.window, "Colour...")->trigger();
        auto* colours = shop.window.findChild<QColorDialog*>();
        QVERIFY(colours);
        colours->setCurrentColor(QColor(1, 2, 255));
        colours->accept();
        QTest::keyClick(&lists.list("layers"), Qt::Key_Return);
        QVERIFY(shop.settles());
        QVERIFY(lists.sheets().front().layers[0].colour == (doc::Colour{1, 2, 255}));
        QCOMPARE(lists.sheets().front().activeLayer, lists.sheets().front().layers[0].id);
        lists.choose("layers", 0);
        action(shop.window, "Merge into the One Below")->trigger();
        QVERIFY(lists.become("layers", {str("Kerf")}));
        QCOMPARE(lists.sheets().front().layers[0].drawables.size(), std::size_t(1));
        QCOMPARE(shop.messages, QStringList());
    }

    void layersOfTwo() {
        Workshop shop(1);
        const Lists lists{shop};
        const doc::Id id = lists.sheets().front().layers[0].id;
        QVERIFY(!shop.agent->command("layer.add", obj({{"sheet", "s1"}, {"name", "Upper"}}))
                     .contains(str("code")));
        const QString first = lists.names("layers").constLast();
        QVERIFY(lists.become("layers", {str("Upper"), first}));

        // Both name the same layer. The name of the one who was first stays.
        lists.choose("layers", 1);
        action(shop.window, "Rename Layer")->trigger();
        lists.type("layers", "Mi", false);
        (void)shop.agent->command("layer.rename", obj({{"id", id}, {"name", "Theirs"}}));
        (void)shop.agent->command("sheet.rename", obj({{"id", "s1"}, {"name", "Plate"}}));
        QVERIFY(lists.become("sheets", {str("Plate")}));
        lists.type("layers", "ne");
        QVERIFY(until([&] {
            shop.agent->pump();
            return shop.messages.size() == 1;
        }));
        QVERIFY2(shop.messages[0].startsWith(u"Another program changed this meanwhile."),
                 qPrintable(shop.messages[0]));
        QVERIFY(lists.become("layers", {str("Upper"), str("Theirs")}));

        // A check box shows what the host has, also after a refusal: the window has not read yet
        // that the layer is locked.
        shop.messages.clear();
        (void)shop.agent->sendCommand("layer.lock", obj({{"id", id}, {"locked", true}}));
        lists.list("layers").topLevelItem(1)->setCheckState(4, Qt::Checked);
        QVERIFY(shop.settles());
        QCOMPARE(lists.list("layers").topLevelItem(1)->checkState(4), Qt::Checked);
        QVERIFY(shop.messages.size() <= 1); // whoever was first

        // Not what came onto it after the question.
        lists.choose("layers", 1);
        (void)shop.agent->command("layer.lock", obj({{"id", id}, {"locked", false}}));
        QVERIFY(shop.settles());
        shop.messages.clear();
        action(shop.window, "Remove Layer")->trigger();
        auto* box = question(shop.window);
        QVERIFY(box && box->text().contains(u"Theirs"));
        const auto circle = obj({{"on", id}, {"centre", QJsonArray{300, 200}}, {"radius", 20}});
        QVERIFY(!shop.agent->command("draw.circle", circle).contains(str("code")));
        QVERIFY(shop.settles());
        QVERIFY(press(box, "Remove"));
        QVERIFY(until([&] {
            shop.agent->pump();
            return shop.messages.size() == 1;
        }));
        QCOMPARE(lists.sheets().front().layers.size(), std::size_t(2));
        action(shop.window, "Remove Layer")->trigger();
        QVERIFY(press(question(shop.window), "Remove"));
        QVERIFY(lists.become("layers", {str("Upper")}));
        QCOMPARE(objectsIn(shop.project()), std::size_t(0));
        QCOMPARE(shop.messages.size(), 1);
    }

    void changesSheets() {
        Workshop shop(1);
        const Lists lists{shop};
        const auto shown = [&] { return shop.canvas().sheet(); };
        const QString first = lists.names("sheets").value(0);
        // Goes to the one it made.
        action(shop.window, "Duplicate Sheet")->trigger();
        QVERIFY(until([&] { return shown() != str("s1"); }));
        const doc::Id second = shown();
        QCOMPARE(lists.sheets()[1].id, second);
        QCOMPARE(objectsIn(shop.project()), std::size_t(2));
        action(shop.window, "Rename Sheet")->trigger();
        lists.type("sheets", "Back");
        QVERIFY(lists.become("sheets", {first, str("Back")}));
        action(shop.window, "Move Sheet Up")->trigger();
        QVERIFY(lists.become("sheets", {str("Back"), first}));
        QCOMPARE(shown(), second);

        // A layer that came after the question.
        action(shop.window, "Remove Sheet")->trigger();
        auto* box = question(shop.window);
        QVERIFY(box);
        QVERIFY(!shop.agent->command("layer.add", obj({{"sheet", second}})).contains(str("code")));
        QVERIFY(shop.settles());
        QVERIFY(press(box, "Remove"));
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY(shop.settles());
        QCOMPARE(lists.sheets().size(), std::size_t(2));
        action(shop.window, "Remove Sheet")->trigger();
        QVERIFY(press(question(shop.window), "Remove"));
        QVERIFY(lists.become("sheets", {first}));
        QCOMPARE(shown(), str("s1"));
        QCOMPARE(shop.messages.size(), 1);

        action(shop.window, "Add Sheet")->trigger();
        QVERIFY(until([&] { return shown() != str("s1"); }));
        action(shop.window, "Sheet Size...")->trigger();
        auto* dialog = shop.window.findChild<SizeDialog*>();
        QVERIFY(dialog);
        dialog->findChild<QLineEdit*>(str("width"))->setText(str("120.5"));
        dialog->accept();
        QVERIFY(shop.settles());
        QCOMPARE(lists.sheets()[1].size.width, 120.5);
        QCOMPARE(lists.sheets()[0].size.width, 600.0);
        QTest::keyClick(&lists.list("sheets"), Qt::Key_Up);
        QCOMPARE(shown(), str("s1"));
    }

    // A held arrow key has moved them before they are deleted, not after.
    void deletesAfterTheNudge() {
        Workshop shop(1);
        shop.click({10, 25});
        QTest::keyPress(&shop.canvas(), Qt::Key_Up);
        action(shop.window, "Delete")->trigger();
        QTest::keyRelease(&shop.canvas(), Qt::Key_Up);
        QVERIFY(shop.settles());
        QCOMPARE(order(shop.canvas().view()), QStringList{QString()});
        QCOMPARE(shop.messages, QStringList{});
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.settles());
        QVERIFY(isAt(shop.project().view(), "v1", {10, 11}));
    }

    // ---- The order of the objects

    void movesToOtherLayers() {
        Workshop shop(3);
        const auto other = [&](const char* name, const QJsonObject& args) {
            return doneAt(shop.agent->command(name, args)) > 0;
        };
        const auto trigger = [&](const char* name) { action(shop.window, name)->trigger(); };
        for (const char* name : {"Cut & drill", "Top"})
            QVERIFY(other("layer.add", obj({{"sheet", "s1"}, {"name", name}})));
        QVERIFY(shop.settles());
        QVERIFY(until([&] { return layerIds(shop).size() == 3; }));
        const QStringList ids = layerIds(shop);

        // Off as long as nothing is selected.
        const auto areOn = [&](bool on) {
            for (const char* name :
                 {"Bring to Front", "Bring Forward", "Send Backward", "Send to Back",
                  "Move to Layer", "Move to Layer Above", "Move to Layer Below"})
                if (action(shop.window, name)->isEnabled() != on)
                    return false;
            return true;
        };
        QVERIFY(areOn(false));
        shop.click({210, 25});
        shop.click({10, 25}, Qt::ShiftModifier);
        QVERIFY(areOn(true));

        // Twice before the host has answered is two layers.
        QVERIFY(QTest::qWaitForWindowActive(&shop.window));
        shop.key(Qt::Key_PageUp, Qt::ShiftModifier);
        shop.key(Qt::Key_PageUp, Qt::ShiftModifier);
        QVERIFY(becomes(shop, {str("v2"), {}, str("v1 v3")}));
        QCOMPARE(shop.selected(), (QStringList{str("v1"), str("v3")}));
        trigger("Move to Layer Above");
        QCOMPARE(shop.messages, QStringList{str("There is no layer above.")});
        shop.messages.clear();
        trigger("Undo");
        QVERIFY(shop.settles());
        QCOMPARE(order(shop.canvas().view()), (QStringList{str("v2"), str("v1 v3"), {}}));

        // From different layers they gather next to the outermost, on top of what is there.
        trigger("Select All");
        trigger("Move to Layer Above");
        QVERIFY(becomes(shop, {{}, {}, str("v2 v1 v3")}));
        trigger("Undo");
        QVERIFY(shop.settles());
        shop.click({10, 25});
        shop.key(Qt::Key_PageDown, Qt::ShiftModifier);
        QVERIFY(becomes(shop, {str("v2 v1"), str("v3"), {}}));
        trigger("Move to Layer Below");
        QCOMPARE(shop.messages, QStringList{str("There is no layer below.")});
        shop.messages.clear();

        // What an arrow key does is not lost.
        QTest::keyPress(&shop.canvas(), Qt::Key_Up);
        trigger("Move to Layer Above");
        QTest::keyRelease(&shop.canvas(), Qt::Key_Up);
        QVERIFY(becomes(shop, {str("v2"), str("v3 v1"), {}}));
        QVERIFY(isAt(shop.project().view(), "v1", {10, 11}));

        // The menu lists the topmost first, and a locked one cannot be chosen.
        auto* menu = shop.window.findChild<QMenu*>(str("toLayer"));
        QVERIFY(menu);
        QVERIFY(other("layer.lock", obj({{"id", ids[2]}, {"locked", true}})));
        QVERIFY(shop.settles());
        emit menu->aboutToShow();
        QCOMPARE(menu->actions().size(), 3);
        QCOMPARE(menu->actions()[1]->text(), str("Cut && drill"));
        QVERIFY(!menu->actions()[0]->isEnabled() && menu->actions()[2]->isEnabled());
        menu->actions()[2]->trigger();
        QVERIFY(becomes(shop, {str("v2 v1"), str("v3"), {}}));
        QCOMPARE(shop.messages, QStringList{});

        // By the key the host refuses it, and they are back.
        shop.click({210, 25});
        shop.key(Qt::Key_PageUp, Qt::ShiftModifier);
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY2(shop.messages[0].contains(u"locked") &&
                     shop.messages[0].endsWith(u"Nothing was moved."),
                 qPrintable(shop.messages[0]));
        QCOMPARE(order(shop.canvas().view()), (QStringList{str("v2 v1"), str("v3"), {}}));
        shop.messages.clear();

        // The layer is another one by the time it is chosen, whether or not the window knows.
        for (const bool isKnown : {false, true}) {
            emit menu->aboutToShow();
            QVERIFY(shop.isDoneUnseen(
                "layer.rename", obj({{"id", ids[0]}, {"name", isKnown ? "Waste" : "Scrap"}})));
            if (isKnown)
                QVERIFY(shop.settles());
            menu->actions()[2]->trigger();
            QVERIFY(shop.settles());
            QCOMPARE(shop.messages.size(), 1);
            QVERIFY2(shop.messages[0].startsWith(
                         u"Another program changed this meanwhile: the layer ") &&
                         shop.messages[0].endsWith(u". Nothing was moved."),
                     qPrintable(shop.messages[0]));
            QCOMPARE(order(shop.canvas().view()), (QStringList{str("v2 v1"), str("v3"), {}}));
            shop.messages.clear();
        }
        // One that is on the layer already stays below the others there.
        shop.click({110, 25}, Qt::ShiftModifier);
        QCOMPARE(shop.selected(), (QStringList{str("v2"), str("v3")}));
        emit menu->aboutToShow();
        menu->actions()[2]->trigger();
        QVERIFY(becomes(shop, {str("v2 v1 v3"), {}, {}}));

        // Selected, but out of reach.
        QVERIFY(other("layer.show", obj({{"id", ids[0]}, {"visible", false}})));
        QVERIFY(shop.settles());
        trigger("Move to Layer Above");
        trigger("Bring to Front");
        QCOMPARE(shop.messages.size(), 2);
        QCOMPARE(shop.messages[0],
                 str("What is selected is on another sheet, or on a hidden or locked layer."));
        trigger("Select None");
        QVERIFY(areOn(false));
    }

    void changesTheOrder() {
        Workshop shop(4);
        const auto is = [&](const char* wanted) {
            return shop.settles() && order(shop.canvas().view()) == QStringList{str(wanted)};
        };
        QVERIFY(QTest::qWaitForWindowActive(&shop.window));
        shop.click({10, 25});
        shop.key(Qt::Key_PageUp, Qt::ControlModifier);
        shop.key(Qt::Key_PageUp, Qt::ControlModifier);
        QVERIFY(is("v2 v3 v1 v4"));
        shop.key(Qt::Key_PageDown, Qt::ControlModifier);
        QVERIFY(is("v2 v1 v3 v4"));
        shop.key(Qt::Key_PageUp, Qt::ControlModifier | Qt::ShiftModifier);
        QVERIFY(is("v2 v3 v4 v1"));
        shop.click({310, 25}, Qt::ShiftModifier);
        shop.key(Qt::Key_PageDown, Qt::ControlModifier | Qt::ShiftModifier);
        QVERIFY(is("v4 v1 v2 v3"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(is("v2 v3 v4 v1"));
        QCOMPARE(shop.selected(), (QStringList{str("v1"), str("v4")}));
        QCOMPARE(shop.messages, QStringList{});

        // The window has not heard of it yet.
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", "v1"}, {"by", QJsonArray{0, 50}}})));
        shop.key(Qt::Key_PageDown, Qt::ControlModifier);
        QVERIFY(is("v2 v3 v4 v1"));
        QCOMPARE(shop.messages, QStringList{str("Another program changed this meanwhile: v1. "
                                                "The order was not changed.")});
    }

    void importsDrawings_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QByteArray>("bytes");
        QTest::newRow("svg") << str("a.svg")
                             << QByteArray("<svg xmlns='http://www.w3.org/2000/svg' width='100mm' "
                                           "height='100mm' viewBox='0 0 100 100'>"
                                           "<path d='M10 90H40V70'/></svg>");
        QTest::newRow("dxf") << str("a.dxf")
                             << dxf(4, {{"0", {10, 10, 40, 10}}, {"0", {40, 10, 40, 30}}});
        QTest::newRow("pdf") << str("a.pdf")
                             << hobel::test::smallPdf({"10 10 m 40 10 l 40 30 l S"});
        QTest::newRow("ai") << str("a.ai") << hobel::test::smallPdf({"10 10 m 40 10 l 40 30 l S"});
        // 85.04 and 56.69 points are 30 and 20 mm.
        QTest::newRow("old ai") << str("old.ai")
                                << QByteArray("%!PS-Adobe-2.0 EPSF-1.2\n"
                                              "%%Creator: Adobe Illustrator 88(TM)\n%%EndSetup\n"
                                              "0 0 m 85.03937 0 L 85.03937 56.69291 L S\n"
                                              "%%Trailer\n%%EOF\n");
    }
    void importsDrawings() {
        QFETCH(QString, name);
        QFETCH(QByteArray, bytes);
        write(qPrintable(name), bytes);
        Workshop shop(1);
        const Camera camera = shop.canvas().camera();
        shop.click({10, 25});
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        const auto revision = shop.project().view()->revision;

        Import import(shop, file(qPrintable(name)));
        QVERIFY(import.isShown());
        QCOMPARE(import.dialog->windowTitle(), str("Import ") + name);
        QCOMPARE(import.size(), str("30 \xd7 20 mm"));
        QCOMPARE(import.warning(), QString());
        QVERIFY(!import.part<QSpinBox>("page").isVisible());
        QCOMPARE(import.part<QComboBox>("layersBy").isVisible(),
                 name.endsWith(u"pdf") || name.endsWith(u"ai"));
        // Until then nothing has changed.
        QCOMPARE(shop.project().view()->revision, revision);
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
        QVERIFY(import.isDone());

        const std::size_t made = name.endsWith(u"dxf") ? 2 : 1; // which nobody joined
        QVERIFY(until([&] { return shop.selected().size() == qsizetype(made); }));
        QVERIFY(!shop.selected().contains(str("v1")));
        QCOMPARE(objectsIn(shop.project()), 1 + made);
        QCOMPARE(shop.messages,
                 QStringList{str(made == 1 ? "1 object(s) imported." : "2 object(s) imported.")});
        QVERIFY(shop.settles());
        QCOMPARE(shop.known().size(), qsizetype(made));
        // All of it was in the picture.
        QVERIFY(shop.canvas().camera() == camera);
        QCOMPARE(QSettings().value(str("import/folder")).toString(), m_dir->path());

        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return objectsIn(shop.project()) == 1; }));
    }

    void offersAllKindsOfFiles() {
        Workshop shop(0);
        action(shop.window, "Import...")->trigger();
        auto* dialog = shop.window.findChild<QFileDialog*>();
        QVERIFY(dialog);
        QString filter = dialog->nameFilters().constFirst();
        const QStringList kinds = filter.remove(u')').section(u'(', 1).split(u' ');
        for (const char* kind : {"svg", "dxf", "dwg", "pdf", "ai", "eps", "ps", "cdr", "wmf"})
            QVERIFY2(kinds.contains(str("*.") + str(kind)), kind);
        dialog->reject();
    }

    void importsWherePeopleWant() {
        write("a.dxf", dxf(4, {{"0", {700, 10, 800, 60}}}));
        write("large.dxf", dxf(4, {{"0", {0, 0, 700, 60}}}));
        Workshop shop(0);
        const auto place = [&] {
            const QStringList ids = shop.selected();
            return ids.size() == 1 ? placeOf(shop.project().view(), qPrintable(ids[0]))
                                   : std::nullopt;
        };
        const Camera camera = shop.canvas().camera();
        for (const auto& [chosen, at, warning] :
             {std::tuple{"file", geom::Vec2{700, 10}, "All of it is outside the sheet."},
              {"corner", geom::Vec2{0, 0}, ""},
              {"centre", geom::Vec2{250, 175}, ""}}) {
            shop.window.findChild<QTreeWidget*>(str("sheets"))->setFocus();
            Import import(shop, file("a.dxf"));
            QVERIFY(import.isShown());
            import.choose("place", chosen);
            // Without reading again.
            QVERIFY(import.button().isEnabled());
            QCOMPARE(import.warning(), str(warning));
            QVERIFY(import.isDone());
            QVERIFY(until([&] {
                const auto is = place();
                return is && std::hypot(is->x - at.x, is->y - at.y) < 1e-6;
            }));
            // The first one was not to be seen where the picture was.
            QVERIFY(shop.canvas().camera() != camera);
            QVERIFY(shop.canvas().rect().contains(shop.at(at)));
        }
        // The keys are for what is new, wherever they went before.
        QVERIFY(shop.window.focusWidget() == &shop.canvas());
        Import large(shop, file("large.dxf"));
        QVERIFY(large.isShown());
        QCOMPARE(large.warning(), str("It is larger than the sheet, which has 600 \xd7 400 mm."));
        large.dialog->reject();
        QVERIFY(until([&] { return !large.dialog; }));
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(3));
    }

    void importSaysWhereItLands_data() {
        QTest::addColumn<QLineF>("line");
        QTest::addColumn<QString>("warning");
        const QString all = str("All of it is outside the sheet.");
        const QString part = str("Part of it is outside the sheet.");
        const QString larger = str("It is larger than the sheet, which has 600 \xd7 400 mm.");
        QTest::newRow("just fits") << QLineF(0, 0, 600, 400) << QString();
        QTest::newRow("too high") << QLineF(0, 0, 60, 500) << larger;
        QTest::newRow("left") << QLineF(-30, 10, -20, 60) << all;
        QTest::newRow("below") << QLineF(10, -60, 20, -50) << all;
        QTest::newRow("above") << QLineF(10, 410, 20, 460) << all;
        QTest::newRow("part left") << QLineF(-10, 10, 50, 60) << part;
        QTest::newRow("part below") << QLineF(10, -10, 20, 60) << part;
        QTest::newRow("part right") << QLineF(590, 10, 610, 60) << part;
        QTest::newRow("part above") << QLineF(10, 390, 20, 410) << part;
    }
    void importSaysWhereItLands() {
        QFETCH(QLineF, line);
        QFETCH(QString, warning);
        write("a.dxf", dxf(4, {{"0", line}}));
        Workshop shop(0);
        Import import(shop, file("a.dxf"));
        QVERIFY(import.isShown());
        QCOMPARE(import.warning(), warning);
        import.dialog->reject();
    }

    void importAsksForUnits() {
        write("a.dxf", dxf(0, {{"0", {0, 0, 10, 4}}}));
        Workshop shop(0);
        Import import(shop, file("a.dxf"));
        QVERIFY(import.isRefused());
        QVERIFY(import.warning().startsWith(u"The file does not say how large it is."));
        const auto& units = import.part<QComboBox>("units");
        QCOMPARE(units.itemText(units.findData(str("mm"))), str("Millimetres: 10 \xd7 4 mm"));
        QCOMPARE(units.itemText(units.findData(str("inch"))), typed("Inches: 254 \xd7 101.6 mm"));
        QCOMPARE(units.itemText(units.findData(str("point"))),
                 typed("Points (1/72 inch): 3.53 \xd7 1.41 mm"));
        import.choose("units", "inch");
        QCOMPARE(import.warning(), QString()); // which is not about this choice
        QVERIFY(import.isShown());
        QCOMPARE(import.size(), typed("254 \xd7 101.6 mm"));
        QCOMPARE(import.warning(), QString());
        import.choose("units", "cm");
        QVERIFY(!import.button().isEnabled());
        QVERIFY(import.isShown());
        QCOMPARE(import.size(), str("100 \xd7 40 mm"));

        // The answer to an earlier choice is there when the next is made.
        import.choose("units", "foot");
        QCoreApplication::processEvents(QEventLoop::ExcludeSocketNotifiers);
        QTest::qSleep(300);
        import.choose("units", "mm");
        QVERIFY(import.isShown());
        QCOMPARE(import.size(), str("10 \xd7 4 mm"));
        QVERIFY(import.isDone());
        QVERIFY(until([&] { return shop.selected().size() == 1; }));
    }

    void importsAPage() {
        QByteArray pdf = hobel::test::smallPdf({"0 0 m 10 10 l S",
                                                "/OC /A BDC 1 0 0 RG 0 0 m 20 10 l S "
                                                "0 0 1 RG 0 0 m 5 5 l S EMC",
                                                "0 0 m 30 10 l S"});
        // With a layer. That nothing is where the table says is repaired.
        pdf.replace("/Resources << >>", "/Resources << /Properties << /A 90 0 R >> >>");
        pdf.replace("/Type /Catalog", "/Type /Catalog /OCProperties << /OCGs [90 0 R] "
                                      "/D << /Order [90 0 R] >> >>");
        pdf.replace("xref\n0 ", "90 0 obj\n<< /Type /OCG /Name (Panel) >>\nendobj\nxref\n0 ");
        write("a.pdf", pdf);
        Workshop shop(0);
        Import import(shop, file("a.pdf"));
        QVERIFY(import.isShown());
        auto& page = import.part<QSpinBox>("page");
        QVERIFY(page.isVisible() && page.maximum() == 3);
        QCOMPARE(import.size(), str("10 \xd7 10 mm"));
        // The repair is told, but the other pages are no news.
        const QString notes = import.part<QPlainTextEdit>("notes").toPlainText();
        QVERIFY(!notes.isEmpty() && !notes.contains(str("pages")));
        // One that was typed is not taken yet, and has to be seen before it is imported.
        page.selectAll();
        QTest::keyClicks(&page, str("3"));
        QCOMPARE(page.value(), 1);
        import.button().click();
        QVERIFY(import.isShown());
        QCOMPARE(import.size(), str("30 \xd7 10 mm"));
        // The first answers come too late to count.
        page.setValue(1);
        page.setValue(2);
        QVERIFY(import.isShown());
        QCOMPARE(import.size(), str("20 \xd7 10 mm"));
        QCOMPARE(import.layers(), QStringList{str("Panel|2|new")});
        import.choose("layersBy", "colour");
        QVERIFY(import.isShown());
        QCOMPARE(import.layers().size(), 2);
        QVERIFY(import.isDone());
        QVERIFY(until([&] { return shop.selected().size() == 2; }));
        QCOMPARE(shop.project().view()->sheets[0].layers.size(), std::size_t(3));
    }

    // An old Illustrator file has no pages, but layers that can be sorted.
    void sortsAnOldFileByColour() {
        write("old.ai", "%!PS-Adobe-3.0 EPSF-3.0\n%%Creator: Adobe Illustrator(TM) 5.0\n"
                        "%AI5_FileFormat 1.2\n%%EndSetup\n"
                        "%AI5_BeginLayer\n1 1 1 1 0 0 0 79 128 255 Lb\n(Panel) Ln\n"
                        "1 0 0 XA\n0 0 m 72 0 L S\n0 1 0 XA\n0 72 m 72 72 L S\n"
                        "LB\n%AI5_EndLayer--\n%%Trailer\n%%EOF\n");
        Workshop shop(0);
        Import import(shop, file("old.ai"));
        QVERIFY(import.isShown());
        QVERIFY(!import.part<QSpinBox>("page").isVisible());
        QVERIFY(import.part<QComboBox>("layersBy").isVisible());
        QCOMPARE(import.layers(), QStringList{str("Panel|2|new")});
        import.choose("layersBy", "colour");
        QVERIFY(import.isShown());
        QCOMPARE(import.layers().size(), 2);
        QVERIFY(import.isDone());
        QVERIFY(until([&] { return shop.selected().size() == 2; }));
        QCOMPARE(shop.project().view()->sheets[0].layers.size(), std::size_t(3));
    }

    void importsToLayers() {
        write("a.dxf", dxf(4, {{"Cut", {0, 0, 10, 0}},
                               {"Cut", {0, 5, 10, 5}},
                               {"<b>Drill</b>", {0, 9, 9, 9}}}));
        Workshop shop(0);
        QCOMPARE(run(shop.project(), "layer.add", obj({{"sheet", "s1"}, {"name", "Cut"}})),
                 QString());
        QVERIFY(until([&] { return layerIds(shop).size() == 2; }));
        const QString cut = layerIds(shop)[1];
        {
            Import import(shop, file("a.dxf"));
            QVERIFY(import.isShown());
            QCOMPARE(import.layers(),
                     (QStringList{str("Cut|2|already on the sheet"), str("<b>Drill</b>|1|new")}));
            auto& merge = import.part<QCheckBox>("merge");
            QVERIFY(merge.isVisible() && merge.isChecked());
            merge.click();
            QVERIFY(import.isShown());
            QVERIFY(merge.isVisible());
            QCOMPARE(import.layers().filter(str("|new")).size(), 2);
            import.dialog->reject();
        }
        QCOMPARE(run(shop.project(), "layer.lock", obj({{"id", cut}})), QString());
        Import import(shop, file("a.dxf"));
        QVERIFY(import.isRefused());
        QVERIFY(import.part<QCheckBox>("merge").isVisible());
        QVERIFY2(
            import.warning().endsWith(u"Unlock it first, or do not use the layers of the sheet."),
            qPrintable(import.warning()));
        import.part<QCheckBox>("merge").click();
        QVERIFY(import.isShown());
        QVERIFY(import.isDone());
        QVERIFY(until([&] { return shop.selected().size() == 3; }));
        QCOMPARE(layerIds(shop).size(), 4);
    }

    void importSaysWhatIsMissing() {
        write("a.svg", "<svg xmlns='http://www.w3.org/2000/svg' width='100mm' height='100mm' "
                       "viewBox='0 0 100 100'><path d='M0 0H9'/><text>Hello</text></svg>");
        write("empty.svg", "<svg xmlns='http://www.w3.org/2000/svg' width='9mm' height='9mm' "
                           "viewBox='0 0 9 9'/>");
        write("bad.pdf", "%PDF-1.7\nnothing");
        write("other.txt", "Dear customer");
        Workshop shop(0);
        Import import(shop, file("a.svg"));
        QVERIFY(import.isShown());
        const auto& notes = import.part<QPlainTextEdit>("notes");
        QVERIFY2(notes.isVisible() && notes.toPlainText().contains(u"text"),
                 qPrintable(notes.toPlainText()));
        // It goes before it is imported.
        QVERIFY(QFile::remove(file("a.svg")));
        import.button().click();
        QVERIFY(import.isRefused());
        QVERIFY(!import.warning().isEmpty() && !notes.isVisible());
        // Names from the file must not be read as HTML.
        for (const char* label : {"warning", "size"})
            QCOMPARE(import.part<QLabel>(label).textFormat(), Qt::PlainText);
        QCOMPARE(import.size(), QString());
        QVERIFY(!import.part<QCheckBox>("merge").isVisible());
        QCOMPARE(import.layers(), QStringList{});
        import.dialog->reject();

        for (const char* name : {"empty.svg", "bad.pdf", "other.txt"}) {
            Import other(shop, file(name));
            QVERIFY2(other.isRefused(), name);
            QCOMPARE(other.size(), QString());
            other.dialog->reject();
        }
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(0));
        QCOMPARE(shop.messages, QStringList{});
    }

    void importsVeryManyLayers() {
        QList<std::pair<QByteArray, QLineF>> lines;
        for (int i = 0; i < 1030; ++i)
            lines.append({"L" + QByteArray::number(i), QLineF(0, i, 10, i)});
        write("layers.dxf", dxf(4, lines));
        Workshop shop(0);
        Import import(shop, file("layers.dxf"));
        QVERIFY(import.isShown());
        QCOMPARE(import.layers().size(), 1025);
        QVERIFY2(import.layers().last().startsWith(u"And 6 more"),
                 qPrintable(import.layers().last()));
        import.dialog->reject();
    }

    // More than the host names, and none of it in the picture.
    void importsVeryMany() {
        write("many.dxf", manyLines(3000));
        Workshop shop(1);
        Import import(shop, file("many.dxf"));
        QVERIFY(import.isShown());
        QCOMPARE(import.layers(), QStringList{str("Many|3000|new")});
        QVERIFY(import.isDone());
        QVERIFY(until([&] { return shop.selected().size() == 3000; }));
        QVERIFY(!shop.selected().contains(str("v1")));
        QVERIFY(shop.canvas().rect().contains(shop.at({1050, 15})));
    }

    // What nobody waits for any more is not read.
    void importReadsTheLastChoice() {
        write("many.dxf", manyLines(100000));
        Workshop shop(0);
        QElapsedTimer time;
        time.start();
        Import import(shop, file("many.dxf"));
        QVERIFY(import.isShown());
        const qint64 once = time.restart();
        for (const char* unit : {"cm", "m", "inch", "foot", "point", "pixel", "mm"})
            import.choose("units", unit);
        QVERIFY(import.isShown());
        QCOMPARE(import.layers(), QStringList{str("Many|100000|new")});
        QVERIFY2(time.elapsed() < 4 * once,
                 qPrintable(str("%1 and %2 ms").arg(once).arg(time.elapsed())));
        import.dialog->reject();
    }

    void importCanBeStopped() {
        write("many.dxf", manyLines(200000));
        Workshop shop(1);
        {
            // While it is read to be shown. The window goes on meanwhile.
            Import import(shop, file("many.dxf"));
            QVERIFY(import.dialog && !import.button().isEnabled());
            import.dialog->reject();
            QVERIFY(until([&] { return !import.dialog; }));
            QVERIFY(draw(shop.window, 0, 200));
        }
        Import import(shop, file("many.dxf"));
        QVERIFY(import.isShown());
        import.button().click();
        QVERIFY(!import.part<QComboBox>("place").isEnabled());
        import.dialog->reject();
        QVERIFY(import.dialog && import.dialog->isVisible()); // until the host has stopped
        QVERIFY(until([&] { return !import.dialog; }));
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(2));
        QCOMPARE(shop.messages, QStringList{});
    }

    void importEndsWithTheProject() {
        write("a.dxf", dxf(4, {{"0", {0, 0, 10, 4}}}));
        Workshop shop(1);
        Import import(shop, file("a.dxf"));
        QVERIFY(import.isShown());
        shop.window.project(0)->close();
        QVERIFY(until([&] { return !import.dialog; }));
        QVERIFY(question(shop.window)); // whether to save the rectangle
    }

    void importEndsWithTheHost() {
        write("many.dxf", manyLines(100000));
        for (const bool isImporting : {false, true}) {
            Workshop shop(0);
            Import import(shop, file("many.dxf"));
            if (isImporting) {
                QVERIFY(import.isShown());
                import.button().click();
            }
            QVERIFY(import.dialog);
            QVERIFY(killHost(shop.window.project(0)));
            QVERIFY(!import.dialog);
            QVERIFY(!action(shop.window, "Import...")->isEnabled());
        }
    }

    void exportsTheSheet_data() {
        QTest::addColumn<QString>("typed");
        QTest::addColumn<QString>("filter");
        QTest::addColumn<QString>("name");
        QTest::newRow("svg") << str("a.svg") << str("SVG drawings (*.svg)") << str("a.svg");
        QTest::newRow("dxf") << str("a.dxf") << str("DXF drawings (*.dxf)") << str("a.dxf");
        QTest::newRow("the name decides")
            << str("a.DXF") << str("SVG drawings (*.svg)") << str("a.DXF");
        QTest::newRow("no ending, svg") << str("a") << str("SVG drawings (*.svg)") << str("a.svg");
        QTest::newRow("no ending, dxf") << str("a") << str("DXF drawings (*.dxf)") << str("a.dxf");
        QTest::newRow("another ending")
            << str("a.2") << str("DXF drawings (*.dxf)") << str("a.2.dxf");
        QTest::newRow("a project")
            << str("a.hbl") << str("SVG drawings (*.svg)") << str("a.hbl.svg");
    }
    void exportsTheSheet() {
        QFETCH(QString, typed);
        QFETCH(QString, filter);
        QFETCH(QString, name);
        Workshop shop(2);
        const auto revision = shop.project().view()->revision;
        action(shop.window, "Export Sheet...")->trigger();
        auto* dialog = shop.window.findChild<QFileDialog*>();
        QVERIFY(dialog);
        QCOMPARE(dialog->windowTitle(), str("Export Sheet"));
        dialog->selectNameFilter(filter);
        QVERIFY(chooseFile(shop.window, file(qPrintable(typed))));
        QVERIFY(until([&] { return shop.messages.size() == 2; }));
        QCOMPARE(shop.messages, (QStringList{str("Exporting ") + name + str("..."),
                                             str("2 object(s) exported to ") + name + u'.'}));
        const QByteArray content = contentOf(qPrintable(name));
        QVERIFY(content.contains(name.endsWith(u"svg") ? "<svg" : "ENTITIES"));
        QCOMPARE(QDir(m_dir->path()).entryList(QDir::Files), QStringList{name});
        QVERIFY(!shop.window.findChild<QMessageBox*>());
        QCOMPARE(shop.project().view()->revision, revision);

        // The next time it begins with the same folder and format.
        action(shop.window, "Export Sheet...")->trigger();
        dialog = shop.window.findChild<QFileDialog*>();
        QVERIFY(dialog);
        QCOMPARE(dialog->directory().canonicalPath(), QDir(m_dir->path()).canonicalPath());
        QCOMPARE(dialog->selectedNameFilter(),
                 name.endsWith(u"svg") ? str("SVG drawings (*.svg)") : str("DXF drawings (*.dxf)"));
        dialog->reject();
    }

    void exportsWhatIsSelected() {
        Workshop shop(3);
        QVERIFY(!action(shop.window, "Export Selected...")->isEnabled());
        const auto exported = [&](const char* name) {
            const qsizetype before = shop.messages.size();
            action(shop.window, "Export Selected...")->trigger();
            return chooseFile(shop.window, file(name)) &&
                   until([&] { return shop.messages.size() == before + 2; });
        };
        shop.click({10, 25});
        shop.click({210, 25}, Qt::ShiftModifier);
        QCOMPARE(shop.selected(), (QStringList{str("v1"), str("v3")}));
        QVERIFY(action(shop.window, "Export Selected...")->isEnabled());
        QVERIFY(exported("two.svg"));
        QCOMPARE(contentOf("two.svg").count("<path") + contentOf("two.svg").count("<rect"), 2);
        QCOMPARE(shop.messages.last(), str("2 object(s) exported to two.svg."));

        // What is locked can be exported, though not changed.
        QCOMPARE(run(shop.project(), "layer.lock", obj({{"id", layerIds(shop)[0]}})), QString());
        QVERIFY(until([&] { return shop.project().view()->sheets[0].layers[0].locked; }));
        QVERIFY(exported("locked.svg"));
        QCOMPARE(shop.messages.last(), str("2 object(s) exported to locked.svg."));
        QCOMPARE(
            run(shop.project(), "layer.lock", obj({{"id", layerIds(shop)[0]}, {"locked", false}})),
            QString());
        QVERIFY(until([&] { return !shop.project().view()->sheets[0].layers[0].locked; }));

        // All of the sheet, but not what is on another one.
        action(shop.window, "Select All")->trigger();
        QCOMPARE(run(shop.project(), "sheet.duplicate", obj({{"id", "s1"}})), QString());
        QVERIFY(until([&] { return shop.project().view()->sheets.size() == 2; }));
        QVERIFY(exported("all.svg"));
        QCOMPARE(shop.messages.last(), str("3 object(s) exported to all.svg."));

        // All means the sheet, with what is drawn on it while the name is chosen.
        const qsizetype before = shop.messages.size();
        action(shop.window, "Export Selected...")->trigger();
        QCOMPARE(run(shop.project(), "draw.rectangle", rectangle(200)), QString());
        QVERIFY(chooseFile(shop.window, file("more.svg")));
        QVERIFY(until([&] { return shop.messages.size() == before + 2; }));
        QCOMPARE(shop.messages.last(), str("4 object(s) exported to more.svg."));

        Lists{shop}.choose("sheets", 1);
        action(shop.window, "Export Selected...")->trigger();
        QCOMPARE(shop.messages.last(), str("What is selected is on another sheet."));
        QVERIFY(!shop.window.findChild<QFileDialog*>());
    }

    // A held arrow key has moved them before they are exported.
    void exportsAfterTheNudge() {
        Workshop shop(1);
        shop.click({10, 25});
        double y = 10;
        for (const char* title : {"Export Sheet...", "Export Selected..."}) {
            QTest::keyPress(&shop.canvas(), Qt::Key_Up);
            QVERIFY(isAt(shop.canvas().view(), "v1", {10, y}));
            action(shop.window, title)->trigger();
            QVERIFY(isAt(shop.canvas().view(), "v1", {10, ++y}));
            QTest::keyRelease(&shop.canvas(), Qt::Key_Up);
            shop.window.findChild<QFileDialog*>()->reject();
            QVERIFY(until([&] { return !shop.window.findChild<QFileDialog*>(); }));
            shop.canvas().setFocus();
        }
        QVERIFY(shop.settles());
    }

    // Kinds of a newer version, whose names nobody here has chosen.
    void exportNamesTwelveKinds() {
        doc::Project project = hobel::test::emptyProject();
        std::vector<doc::ObjectPtr> objects;
        for (int i = 0; i < 15; ++i) {
            const doc::Id id = hobel::test::nextId(project, doc::IdKind::Object);
            doc::Object object = *hobel::test::square(id, 10 * i, 0, 5);
            doc::UnknownShape shape;
            shape.kind = str("<b>%1</b>").arg(i, 2, 10, QLatin1Char('0'));
            std::get<doc::Path>(object.content).live = shape;
            objects.push_back(std::make_shared<const doc::Object>(std::move(object)));
        }
        project.sheets = {hobel::test::sheet(
            str("s1"), str("S"), {hobel::test::layer(str("l1"), str("L"), std::move(objects))})};
        const io::HblEntries entries = io::hblEntries(project, {str("Newer"), str("9")});
        QVERIFY2(!entries.error, qPrintable(entries.error ? entries.error->message : QString()));
        QBuffer bytes;
        QVERIFY(bytes.open(QIODevice::WriteOnly));
        QVERIFY(!io::writeZip(bytes, entries.entries, io::hblLimits()));
        write("newer.hbl", bytes.data());

        MainWindow window(hosts());
        window.show();
        window.openProject(file("newer.hbl"));
        QVERIFY(shows(window, 0));
        action(window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(window, file("a.dxf")));
        QMessageBox* box = question(window);
        QVERIFY(box);
        QCOMPARE(box->textFormat(), Qt::PlainText);
        const QStringList lines = box->text().split(u'\n');
        QCOMPARE(lines.size(), 3 + 12 + 1);
        QCOMPARE(lines[3], str("Objects of the kind \"<b>00</b>\" are in the file as outlines."));
        QVERIFY(lines[14].contains(u"<b>11</b>"));
        QCOMPARE(lines[15], str("And 3 more."));
    }

    void exportRemembersTheFolder() {
        Workshop shop(1);
        for (const char* folder : {"one", "two"}) {
            QVERIFY(QDir(m_dir->path()).mkdir(str(folder)));
            action(shop.window, "Export Sheet...")->trigger();
            QVERIFY(chooseFile(shop.window, file(folder) + str("/a.svg")));
            QCOMPARE(QSettings().value(str("export/folder")).toString(), file(folder));
        }
        // Qt has its own idea of the last one.
        QSettings().setValue(str("export/folder"), file("one"));
        action(shop.window, "Export Sheet...")->trigger();
        const auto* dialog = shop.window.findChild<QFileDialog*>();
        QVERIFY(dialog);
        QCOMPARE(dialog->directory().absolutePath(), file("one"));
        QVERIFY(shop.settles());
    }

    // Each sheet has its name in that of the file, without what a file cannot be called.
    void proposesAName() {
        Workshop shop(1);
        const auto proposed = [&] {
            action(shop.window, "Export Sheet...")->trigger();
            auto* dialog = shop.window.findChild<QFileDialog*>();
            if (!dialog || dialog->selectedFiles().isEmpty())
                return QString();
            const QString name = QFileInfo(dialog->selectedFiles().constFirst()).fileName();
            dialog->reject();
            (void)until([&] { return !shop.window.findChild<QFileDialog*>(); });
            return name;
        };
        QCOMPARE(proposed(), str("Untitled"));
        QCOMPARE(run(shop.project(), "sheet.rename", obj({{"id", "s1"}, {"name", "Top 1/2: a"}})),
                 QString());
        QCOMPARE(run(shop.project(), "sheet.add", obj({{"name", "Other"}})), QString());
        QVERIFY(until([&] { return shop.project().view()->sheets.size() == 2; }));
        QCOMPARE(proposed(), str("Untitled - Top 1_2_ a"));
    }

    void exportAsksBeforeItReplaces() {
        write("a.svg", "mine");
        write("b.svg", "mine too");
        Workshop shop(2);
        const auto begin = [&] {
            action(shop.window, "Export Sheet...")->trigger();
            return chooseFile(shop.window, file("a.svg"));
        };
        QVERIFY(begin());
        QMessageBox* box = question(shop.window);
        QVERIFY(box);
        QCOMPARE(box->text(), str("There is a file named a.svg already."));
        QVERIFY(press(box, "Cancel"));
        QVERIFY(shop.settles());
        QCOMPARE(contentOf("a.svg"), QByteArray("mine"));

        QVERIFY(begin());
        QVERIFY(press(question(shop.window), "Choose Another Name..."));
        QCOMPARE(shop.window.findChild<QFileDialog*>()->selectedFiles(), QStringList{file("a")});
        QVERIFY(chooseFile(shop.window, file("b.svg")));
        box = question(shop.window);
        QVERIFY(box && box->text().contains(u"b.svg"));
        QVERIFY(press(box, "Overwrite"));
        QVERIFY(until([&] { return contentOf("b.svg").contains("<svg"); }));
        QCOMPARE(contentOf("a.svg"), QByteArray("mine"));

        // Another name does not mean other objects.
        shop.click({10, 25});
        action(shop.window, "Export Selected...")->trigger();
        QVERIFY(chooseFile(shop.window, file("a.svg")));
        QVERIFY(press(question(shop.window), "Choose Another Name..."));
        QVERIFY(chooseFile(shop.window, file("c.svg")));
        QVERIFY(
            until([&] { return shop.messages.last() == str("1 object(s) exported to c.svg."); }));
    }

    void exportSaysWhatChanged() {
        Workshop shop(1);
        QCOMPARE(run(shop.project(), "draw.curve",
                     obj({{"on", layerIds(shop)[0]},
                          {"points", QJsonArray{QJsonArray{0, 100}, QJsonArray{30, 150},
                                                QJsonArray{60, 50}, QJsonArray{90, 100}}}})),
                 QString());
        action(shop.window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(shop.window, file("a.dxf")));
        QMessageBox* box = question(shop.window);
        QVERIFY(box);
        QCOMPARE(box->text(), str("2 object(s) exported to a.dxf.\n\n"
                                  "Not exactly as in the project:\n"
                                  "Curves are in the file as arcs, within 0.001 mm."));
        QVERIFY(contentOf("a.dxf").contains("ENTITIES"));
        QVERIFY(press(box, "OK"));

        // A folder that is not there. Windows keeps it while the dialog looks into it, and then
        // there is a folder in the place of the file.
        shop.messages.clear();
        QVERIFY(QDir(m_dir->path()).mkdir(str("gone")));
        action(shop.window, "Export Sheet...")->trigger();
        auto* dialog = shop.window.findChild<QFileDialog*>();
        QVERIFY(dialog);
        connect(dialog, &QFileDialog::accepted, this, [this] {
            const QDir dir(m_dir->path());
            // Wine says that it is gone, and it still takes the file.
            dir.rmdir(str("gone"));
            if (dir.exists(str("gone")))
                dir.mkdir(str("gone/a.dxf"));
        });
        QVERIFY(chooseFile(shop.window, file("gone/a.dxf")));
        box = question(shop.window);
        QVERIFY(box && box->text().startsWith(u"a.dxf was not exported."));
        QCOMPARE(shop.messages, QStringList{str("Exporting a.dxf...")});
    }

    // With the layer they are one more than an edit may name.
    void movesManyToALayer() {
        Workshop shop(1);
        QCOMPARE(run(shop.project(), "transform.array",
                     obj({{"objects", "v1"},
                          {"kind", "grid"},
                          {"columns", 32},
                          {"rows", 32},
                          {"spacing", QJsonArray{2, 2}}})),
                 QString());
        QCOMPARE(run(shop.project(), "layer.add", obj({{"sheet", "s1"}})), QString());
        QVERIFY(until([&] { return layerIds(shop).size() == 2; }));
        const auto on = [&](std::size_t layer) {
            return shop.canvas().view()->sheets.front().layers[layer].drawables.size();
        };
        QCOMPARE(on(0), std::size_t(1024));
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Move to Layer Above")->trigger();
        QCOMPARE(on(1), std::size_t(1024));
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{});
        QCOMPARE(on(1), std::size_t(1024));

        // Then too the layer must be as it was.
        auto* menu = shop.window.findChild<QMenu*>(str("toLayer"));
        emit menu->aboutToShow();
        QVERIFY(doneAt(shop.agent->command(
                    "layer.rename", obj({{"id", layerIds(shop)[0]}, {"name", "Waste"}}))) > 0);
        menu->actions()[1]->trigger();
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY2(shop.messages[0].contains(u"the layer "), qPrintable(shop.messages[0]));
        QCOMPARE(on(1), std::size_t(1024));
    }

    // ---- Cleaning up paths

    // A triangle of three lines. One corner is half a millimetre open.
    void joinsLines() {
        Workshop shop(0);
        line(shop, {100, 100}, {150, 100});
        line(shop, {150, 100.5}, {150, 150});
        line(shop, {150, 150}, {100, 100});
        QVERIFY(!action(shop.window, "Join > By Coincident Nodes...")->isEnabled());
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Join > By Coincident Nodes...")->trigger();
        const Below panel{shop};
        QVERIFY(panel.path());
        QCOMPARE(panel.number().text(), numberText(0.01));
        QVERIFY(panel.number().hasFocus());
        QVERIFY(panel.says("Pairs of ends joined: 2. Outlines that are open: 1."));
        panel.number().setText(numberText(0.6));
        QVERIFY(
            panel.says("Pairs of ends joined: 3. Outlines closed: 1. Outlines that are open: 0."));
        // So far nothing was done.
        QCOMPARE(objectsIn(shop.project()), std::size_t(3));
        const auto revision = shop.project().view()->revision;
        QTest::keyClick(&panel.number(), Qt::Key_Return);
        QVERIFY(!panel.path());
        QVERIFY(shop.canvas().hasFocus());
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{str("Pairs of ends joined: 3. Outlines closed: 1. "
                                                "Outlines that are open: 0.")});
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
        QCOMPARE(shop.project().view()->revision, revision + 1);
        const auto& joined = *shop.project().view()->sheets[0].layers[0].drawables[0];
        QCOMPARE(joined.contours.size(), std::size_t(1));
        QVERIFY(joined.contours[0].closed());
        QVERIFY(until([&] { return shop.selected() == QStringList{joined.id}; }));

        // One step, and the number is there again the next time.
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return objectsIn(shop.project()) == 3; }));
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Join > By Coincident Nodes...")->trigger();
        QCOMPARE(panel.number().text(), numberText(0.6));
        // Closing asks for another one.
        action(shop.window, "Close > By Coincident Nodes...")->trigger();
        QCOMPARE(panel.number().text(), numberText(0.01));
        QCOMPARE(shop.window.findChildren<PathPanel*>().size(), 2); // one waits to be deleted
        QVERIFY(until([&] { return shop.window.findChildren<PathPanel*>().size() == 1; }));
    }

    // Two lines far apart, at once and in one step, and what became of them closed again.
    void joinsTwoAndCloses() {
        Workshop shop(0);
        line(shop, {100, 100}, {150, 100});
        line(shop, {200, 200}, {200, 150});
        using Kind = geom::Segment::Kind;
        const auto segments = [&] { return contoursOf(shop, 0).at(0).segments(); };
        const auto undo = [&](std::size_t objects) {
            action(shop.window, "Undo")->trigger();
            return until([&] { return objectsIn(shop.project()) == objects; });
        };
        for (const char* title :
             {"Join > With a Line", "Join > With a Smooth Line", "Join > By Moving Endpoints"}) {
            action(shop.window, "Select All")->trigger();
            const auto revision = shop.project().view()->revision;
            action(shop.window, title)->trigger();
            QVERIFY(!Below{shop}.path());
            QVERIFY(shop.settles());
            QCOMPARE(objectsIn(shop.project()), std::size_t(1));
            QCOMPARE(shop.project().view()->revision, revision + 1);
            QCOMPARE(shop.messages.takeLast(),
                     str("Pairs of ends joined: 1. Outlines that are open: 1."));
            const bool isMoved = str(title).contains(u"Moving");
            QCOMPARE(segments().size(), std::size_t(isMoved ? 2 : 3));
            QCOMPARE(segments()[1].kind(),
                     str(title).contains(u"Smooth") ? Kind::Cubic : Kind::Line);
            QVERIFY(undo(2));
        }
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Join > With a Line")->trigger();
        QVERIFY(shop.settles());
        for (const char* title :
             {"Close > With a Line", "Close > With a Smooth Line", "Close > By Moving Endpoints"}) {
            action(shop.window, "Select All")->trigger();
            action(shop.window, title)->trigger();
            QVERIFY(shop.settles());
            QCOMPARE(shop.messages.takeLast(), str("Outlines closed: 1."));
            QVERIFY(contoursOf(shop, 0).at(0).closed());
            QCOMPARE(segments().size(), std::size_t(str(title).contains(u"Moving") ? 3 : 4));
            QCOMPARE(segments().back().kind(),
                     str(title).contains(u"Smooth") ? Kind::Cubic : Kind::Line);
            action(shop.window, "Undo")->trigger();
            QVERIFY(until([&] { return !contoursOf(shop, 0).at(0).closed(); }));
        }
        // One alone cannot be joined.
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Join > With a Line")->trigger();
        QVERIFY(shop.settles());
        QVERIFY2(shop.messages.last().endsWith(u"Nothing was joined."),
                 qPrintable(shop.messages.last()));
    }

    // Many at once, and only those whose ends nearly meet.
    void closesWhatNearlyMeets() {
        Workshop shop(0);
        for (const double gap : {1.0, 20.0}) {
            const double left = 100 + 5 * gap;
            const QJsonArray points{QJsonArray{left, 100}, QJsonArray{left + 50, 100},
                                    QJsonArray{left + 50, 150}, QJsonArray{left, 100 + gap}};
            QCOMPARE(run(shop.project(), "draw.polyline",
                         obj({{"on", layerIds(shop)[0]}, {"points", points}})),
                     QString());
        }
        QVERIFY(hasObjects(shop, 2));
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Close > By Coincident Nodes...")->trigger();
        const Below panel{shop};
        QCOMPARE(panel.apply().text(), str("Close By Coincident Nodes"));
        QVERIFY(!panel.path()->findChild<QComboBox*>());
        QVERIFY(panel.says("There is nothing to close."));
        panel.number().setText(numberText(1.5));
        QVERIFY(panel.says("Outlines closed: 1."));
        QCOMPARE(panel.part<QLabel>("left").text(),
                 str("Left open, as their ends are further apart: 1."));
        QTest::keyClick(&panel.number(), Qt::Key_Return);
        QVERIFY(shop.settles());
        QVERIFY(contoursOf(shop, 0).at(0).closed());
        QCOMPARE(contoursOf(shop, 0).at(0).segments().size(), std::size_t(3));
        QVERIFY(!contoursOf(shop, 1).at(0).closed());
    }

    void pathPanelFollows() {
        Workshop shop(0);
        line(shop, {100, 100}, {150, 100});
        line(shop, {150, 100}, {150, 150});
        line(shop, {150, 100}, {200, 100});
        line(shop, {300, 100}, {350, 100});
        shop.click({125, 100});
        action(shop.window, "Join > By Coincident Nodes...")->trigger();
        const Below panel{shop};
        QVERIFY(panel.says("There are no ends to join."));
        QVERIFY(!panel.apply().isEnabled());
        QVERIFY(!panel.part<QLabel>("left").isVisible());
        QTest::keyClick(&panel.number(), Qt::Key_Return);
        QVERIFY(panel.path());
        // Moved, but the host does not know yet, so there is nothing new to ask it.
        shop.key(Qt::Key_Up);
        QCOMPARE(panel.part<QLabel>("result").text(), str("There are no ends to join."));
        shop.key(Qt::Key_Down);
        QVERIFY(shop.settles());
        shop.click({150, 125}, Qt::ShiftModifier);
        QVERIFY(panel.says("Pairs of ends joined: 1. Outlines that are open: 1."));
        QVERIFY(panel.apply().isEnabled());
        // A third end at the same place.
        shop.click({175, 100}, Qt::ShiftModifier);
        QVERIFY(panel.says("There are no ends to join."));
        QCOMPARE(panel.part<QLabel>("left").text(),
                 str("Places left alone, as more than two ends meet: 1."));
        QVERIFY(panel.part<QLabel>("left").isVisible());
        QCOMPARE(shop.canvas().places(), (std::vector<geom::Vec2>{{150, 100}}));
        panel.number().setText(str("a"));
        QCOMPARE(shop.canvas().places(), std::vector<geom::Vec2>{});
        panel.number().setText(str("0"));
        QVERIFY(panel.says("There are no ends to join."));
        // What others do counts too.
        QVERIFY(doneAt(shop.agent->command("arrange.delete", obj({{"objects", "v3"}}))) > 0);
        QVERIFY(panel.says("Pairs of ends joined: 1. Outlines that are open: 1."));
        QCOMPARE(shop.canvas().places(), std::vector<geom::Vec2>{});
        const auto move = [&](double x) {
            return doneAt(shop.agent->command(
                       "transform.move", obj({{"objects", "v2"}, {"by", QJsonArray{x, 0}}}))) > 0;
        };
        QVERIFY(move(10));
        QVERIFY(panel.says("There are no ends to join."));
        QVERIFY(move(-10));
        QVERIFY(panel.says("Pairs of ends joined: 1. Outlines that are open: 1."));

        // An answer that comes too late. The timer that asks runs out while this program reads
        // nothing, and the number changes before it does.
        panel.number().setText(str("0.02"));
        QTest::qSleep(300);
        QCoreApplication::processEvents(QEventLoop::ExcludeSocketNotifiers);
        panel.number().setText(str("a"));
        QVERIFY(shop.settles());
        QCOMPARE(panel.part<QLabel>("result").text(),
                 str("This needs a number that is not below 0."));

        for (const char* wrong : {"", "a", "-1"}) {
            panel.number().setText(str(wrong));
            QCOMPARE(panel.part<QLabel>("result").text(),
                     str("This needs a number that is not below 0."));
            QVERIFY(!panel.apply().isEnabled());
            QTest::keyClick(&panel.number(), Qt::Key_Return);
            QVERIFY(panel.path());
        }
        panel.number().setText(str("0"));
        QVERIFY(panel.says("Pairs of ends joined: 1. Outlines that are open: 1."));
        action(shop.window, "Select None")->trigger();
        QVERIFY(panel.says("Select what it should be done with."));
        QVERIFY(!panel.apply().isEnabled());
        QTest::keyClick(&panel.number(), Qt::Key_Escape);
        QVERIFY(!panel.path());
        QVERIFY(shop.canvas().hasFocus());
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{});
        QCOMPARE(objectsIn(shop.project()), std::size_t(3));
    }

    void removesDoubled() {
        Workshop shop(1);
        QCOMPARE(run(shop.project(), "draw.rectangle", rectangle()), QString());
        QCOMPARE(run(shop.project(), "layer.add", obj({{"sheet", "s1"}})), QString());
        QVERIFY(until([&] { return layerIds(shop).size() == 2; }));
        QJsonObject other = rectangle();
        other.insert(str("on"), layerIds(shop)[1]);
        QCOMPARE(run(shop.project(), "draw.rectangle", other), QString());
        QVERIFY(until([&] { return objectsIn(shop.project()) == 3; }));
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Remove Doubled...")->trigger();
        const Below panel{shop};
        QVERIFY(panel.says("Outlines removed: 1. Less to cut: 160 mm."));
        QCOMPARE(shop.canvas().places().size(), std::size_t(1));
        panel.part<QCheckBox>("acrossLayers").setChecked(true);
        QVERIFY(panel.says("Outlines removed: 2. Less to cut: 320 mm."));
        QCOMPARE(shop.canvas().places().size(), std::size_t(2));
        panel.apply().click();
        QVERIFY(shop.canvas().places().empty());
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{str("Outlines removed: 2. Less to cut: 320 mm.")});
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));

        // Along a part of one side.
        line(shop, {20, 10}, {40, 10});
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Remove Doubled...")->trigger();
        QVERIFY(!panel.part<QCheckBox>("acrossLayers").isChecked());
        QVERIFY(panel.says("Nothing is drawn twice.")); // it is on the other layer
        panel.part<QCheckBox>("acrossLayers").setChecked(true);
        QVERIFY(panel.says("Outlines removed: 1. Less to cut: 20 mm."));
    }

    void removesOnlyWholeOnes() {
        Workshop shop(1);
        line(shop, {0, 10}, {40, 10});
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Remove Doubled...")->trigger();
        const Below panel{shop};
        QVERIFY(panel.says("Outlines shortened: 1. Less to cut: 30 mm."));
        panel.part<QCheckBox>("wholeOnly").setChecked(true);
        QVERIFY(panel.says("Nothing is drawn twice."));
    }

    void breaksApart_data() {
        QTest::addColumn<QString>("title");
        QTest::addColumn<int>("objects");
        QTest::newRow("lines") << str("Break Apart into Lines and Curves") << 4;
        QTest::newRow("outlines") << str("Break Apart into Outlines") << 1;
    }
    void breaksApart() {
        QFETCH(QString, title);
        QFETCH(int, objects);
        Workshop shop(2);
        shop.click({10, 25});
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        action(shop.window, qPrintable(title))->trigger();
        QVERIFY(!shop.window.findChild<PathPanel*>());
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(objects + 1));
        // All that it became, and nothing else.
        QVERIFY(until([&] { return shop.selected().size() == objects; }));
        QVERIFY(!shop.selected().contains(str("v2")));
        QCOMPARE(shop.messages,
                 QStringList{objects == 4 ? str("Objects from it: 4.")
                                          : str("There is nothing to break apart.")});
    }

    // ---- Shapes

    void unites() {
        Workshop shop(0);
        rectangleAt(shop, {10, 10}, 50, 30);
        rectangleAt(shop, {40, 20}, 50, 30);
        QVERIFY(!action(shop.window, "Unite")->isEnabled());
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Unite")->trigger();
        QVERIFY(!shop.window.findChild<PathPanel*>());
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
        QCOMPARE(contoursOf(shop, 0).size(), std::size_t(1));
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 90.00,50.00"));
        QCOMPARE(shop.messages, QStringList{str("They are one path now.")});
        QVERIFY(until([&] { return shop.selected() == QStringList{str("v1")}; }));
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return objectsIn(shop.project()) == 2; }));
    }

    void intersects() {
        Workshop shop(0);
        rectangleAt(shop, {10, 10}, 50, 30);
        rectangleAt(shop, {40, 20}, 50, 30);
        rectangleAt(shop, {200, 10}, 50, 30);
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Intersect")->trigger();
        QVERIFY(until([&] { return shop.messages.size() == 1; }));
        QVERIFY2(shop.messages[0].endsWith(u"Nothing was changed."), qPrintable(shop.messages[0]));
        QCOMPARE(objectsIn(shop.project()), std::size_t(3));
        shop.click({200, 25});
        action(shop.window, "Delete")->trigger();
        QVERIFY(shop.settles());
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Intersect")->trigger();
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
        QCOMPARE(frameOf(shop, 0), str("40.00,20.00 60.00,40.00"));
    }

    void subtracts() {
        Workshop shop(0);
        rectangleAt(shop, {10, 10}, 200, 100); // a board and two holes
        rectangleAt(shop, {20, 20}, 10, 10);
        rectangleAt(shop, {150, 50}, 10, 10);
        shop.click({10, 60});
        action(shop.window, "Subtract...")->trigger();
        const Below panel{shop};
        QVERIFY(panel.says("Select what is to be cut as well as what cuts it."));
        QVERIFY(!panel.apply().isEnabled());
        action(shop.window, "Select All")->trigger();
        QVERIFY(panel.says("Objects cut: 1."));
        panel.apply().click();
        QVERIFY(shop.settles());
        QCOMPARE(order(shop.project().view()), QStringList{str("v1 v2")});
        QCOMPARE(contoursOf(shop, 0).size(), std::size_t(2));
        QCOMPARE(shop.messages, QStringList{str("Objects cut: 1.")});
        QVERIFY(until([&] { return shop.selected() == (QStringList{str("v1"), str("v2")}); }));
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return objectsIn(shop.project()) == 3; }));

        action(shop.window, "Select All")->trigger();
        action(shop.window, "Subtract...")->trigger();
        auto& cutters = panel.part<QComboBox>("cutters");
        QCOMPARE(cutters.currentIndex(), 0);
        cutters.setCurrentIndex(1);
        panel.part<QCheckBox>("keepCutters").setChecked(true);
        QVERIFY(panel.says("Objects cut: 1."));
        panel.apply().click();
        QVERIFY(shop.settles());
        QCOMPARE(order(shop.project().view()), QStringList{str("v1 v2 v3")});
        QCOMPARE(contoursOf(shop, 0).size(), std::size_t(3));
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return contoursOf(shop, 0).size() == 1; }));

        // What decides is what lies on top, and neither choice is kept.
        shop.click({10, 60});
        action(shop.window, "Bring to Front")->trigger();
        QVERIFY(shop.settles());
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Subtract...")->trigger();
        QCOMPARE(panel.part<QComboBox>("cutters").currentIndex(), 0);
        QVERIFY(!panel.part<QCheckBox>("keepCutters").isChecked());
        QVERIFY(panel.says("Objects of which nothing is left: 2."));
        QVERIFY(panel.apply().isEnabled());
        panel.part<QComboBox>("cutters").setCurrentIndex(1);
        QVERIFY(panel.says("Objects of which nothing is left: 1."));
    }

    // More than an edit may name.
    void subtractsVeryMany() {
        Workshop shop(0);
        rectangleAt(shop, {5, 5}, 590, 390);
        rectangleAt(shop, {10, 10}, 4, 4);
        QCOMPARE(run(shop.project(), "transform.array",
                     obj({{"objects", "v2"},
                          {"kind", "grid"},
                          {"columns", 50},
                          {"rows", 22},
                          {"spacing", QJsonArray{10, 10}}})),
                 QString());
        QVERIFY(until([&] { return objectsIn(shop.project()) == 1101; }));
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Subtract...")->trigger();
        const Below panel{shop};
        panel.part<QComboBox>("cutters").setCurrentIndex(1);
        QVERIFY(panel.says("Objects cut: 1."));
        panel.apply().click();
        QVERIFY(until([&] { return objectsIn(shop.project()) == 1; }));
        QCOMPARE(contoursOf(shop, 0).size(), std::size_t(1101));
        QVERIFY(until([&] { return shop.selected() == QStringList{str("v1")}; }));
    }

    void offsets() {
        Workshop shop(2);
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Offset...")->trigger();
        const Below panel{shop};
        QVERIFY(panel.says("New outlines: 2."));
        panel.number().setText(str("x"));
        QVERIFY(panel.says("Distance: This needs a number above 0."));
        panel.number().setText(numberText(20));
        QVERIFY(panel.says("New outlines: 2."));
        panel.number().setText(str("-20"));
        QVERIFY(panel.says("Distance: This needs a number above 0."));
        const auto choose = [&](const char* list, const char* title) {
            auto& box = panel.part<QComboBox>(list);
            box.setCurrentIndex(box.findText(str(title)));
        };
        choose("side", "Inwards");
        panel.number().setText(str("20"));
        QVERIFY(panel.says("Nothing is left at this distance."));
        QVERIFY(!panel.apply().isEnabled());
        panel.number().setText(numberText(2.5));
        QVERIFY(panel.says("New outlines: 2."));
        QTest::keyClick(&panel.number(), Qt::Key_Return);
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(4));
        QCOMPARE(frameOf(shop, 1), str("12.50,12.50 57.50,37.50"));
        // Those that are new, to go on with.
        const auto& now = shop.project().view()->sheets[0].layers[0].drawables;
        QStringList made{now[1]->id, now[3]->id};
        made.sort();
        QVERIFY(until([&] { return shop.selected() == made; }));
        action(shop.window, "Offset...")->trigger();
        QCOMPARE(panel.number().text(), numberText(2.5));
        QCOMPARE(panel.part<QComboBox>("side").currentText(), str("Inwards"));
        QTest::keyClick(&panel.number(), Qt::Key_Escape);
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return objectsIn(shop.project()) == 2; }));
        // Both sides, and a square is a square again.
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Offset...")->trigger();
        choose("side", "Both sides");
        choose("corners", "Sharp");
        QVERIFY(panel.says("New outlines: 4."));
        QTest::keyClick(&panel.number(), Qt::Key_Return);
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(6));
        QCOMPARE(frameOf(shop, 1), str("7.50,7.50 62.50,42.50"));
        QCOMPARE(frameOf(shop, 2), str("12.50,12.50 57.50,37.50"));
        for (const std::size_t i : {std::size_t{1}, std::size_t{2}})
            QCOMPARE(contoursOf(shop, i).at(0).segments().size(), std::size_t(4));
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return objectsIn(shop.project()) == 2; }));
        // The other two put something at the corners.
        for (const auto& [corners, kind] : {std::pair{"Bevelled", geom::Segment::Kind::Line},
                                            std::pair{"Round", geom::Segment::Kind::Arc}}) {
            action(shop.window, "Select All")->trigger();
            action(shop.window, "Offset...")->trigger();
            choose("side", "Outwards");
            choose("corners", corners);
            QVERIFY(panel.says("New outlines: 2."));
            QTest::keyClick(&panel.number(), Qt::Key_Return);
            QVERIFY(shop.settles());
            const auto& segments = contoursOf(shop, 1).at(0).segments();
            QCOMPARE(segments.size(), std::size_t(8));
            QCOMPARE(std::ranges::count(segments, kind, &geom::Segment::kind),
                     kind == geom::Segment::Kind::Line ? 8 : 4);
            action(shop.window, "Undo")->trigger();
            QVERIFY(until([&] { return objectsIn(shop.project()) == 2; }));
        }
    }

    // Those get lines beside them, or an outline.
    void offsetsOpenLines() {
        Workshop shop(0);
        QCOMPARE(run(shop.project(), "draw.line",
                     obj({{"on", layerIds(shop)[0]},
                          {"from", QJsonArray{10, 20}},
                          {"to", QJsonArray{60, 20}}})),
                 QString());
        QVERIFY(until([&] { return objectsIn(shop.project()) == 1; }));
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Offset...")->trigger();
        const Below panel{shop};
        const auto choose = [&](const char* list, const char* title) {
            auto& box = panel.part<QComboBox>(list);
            box.setCurrentIndex(box.findText(str(title)));
        };
        panel.number().setText(str("5"));
        choose("lines", "Lines on both sides");
        QVERIFY(panel.says("New outlines: 2."));
        choose("lines", "Outline around");
        choose("ends", "Flat");
        QVERIFY(panel.says("New outlines: 1."));
        QTest::keyClick(&panel.number(), Qt::Key_Return);
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(2));
        QCOMPARE(frameOf(shop, 1), str("10.00,15.00 60.00,25.00"));
        QVERIFY(contoursOf(shop, 1).at(0).closed());
    }

    // Earlier the sign of the distance said the side.
    void offsetsAfterAnOlderVersion() {
        QSettings().remove(str("path")); // it did not know the other two
        QSettings().setValue(str("path/offset-distance"), -2.5);
        Workshop shop(1);
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Offset...")->trigger();
        const Below panel{shop};
        QCOMPARE(panel.number().text(), numberText(5.0));
        QVERIFY(panel.says("New outlines: 1."));
        QTest::keyClick(&panel.number(), Qt::Key_Escape);
    }

    void turnsAtOnce_data() {
        QTest::addColumn<QString>("title");
        QTest::addColumn<QString>("frame");
        QTest::newRow("left") << str("Rotate a Quarter to the Left")
                              << str("110.00,-10.00 140.00,40.00");
        QTest::newRow("right") << str("Rotate a Quarter to the Right")
                               << str("30.00,90.00 60.00,140.00");
        QTest::newRow("sideways") << str("Mirror Left and Right")
                                  << str("110.00,10.00 160.00,40.00");
        QTest::newRow("over") << str("Mirror Top and Bottom") << str("10.00,90.00 60.00,120.00");
    }
    // About the centre of everything selected.
    void turnsAtOnce() {
        QFETCH(QString, title);
        Workshop shop(2);
        rectangleAt(shop, {10, 100}, 20, 20);
        action(shop.window, "Select All")->trigger();
        action(shop.window, title.toLatin1().constData())->trigger();
        QVERIFY(shop.settles());
        QTEST(frameOf(shop, 0), "frame");
        QCOMPARE(shop.messages, QStringList());
        QCOMPARE(shop.selected().size(), 3);
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return frameOf(shop, 0) == str("10.00,10.00 60.00,40.00"); }));
        QCOMPARE(frameOf(shop, 2), str("10.00,100.00 30.00,120.00"));
    }

    void rotates() {
        Workshop shop(2);
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Rotate...")->trigger();
        const Below panel{shop};
        QCOMPARE(panel.number().text(), str("45"));
        panel.number().setText(str("90"));
        QVERIFY(panel.says("Together they will measure 30 \xd7 150 mm."));
        panel.number().setText(str("361"));
        QVERIFY(panel.says("This needs a number from -360 to 360."));
        QVERIFY(!panel.apply().isEnabled());
        panel.number().setText({});
        QVERIFY(panel.says("This needs a number from -360 to 360."));
        panel.number().setText(str("0"));
        QVERIFY(panel.says("Nothing changes at this angle."));
        QVERIFY(!panel.apply().isEnabled());
        panel.number().setText(str("-90,0"));
        QVERIFY(panel.says("Together they will measure 30 \xd7 150 mm."));
        QTest::keyClick(&panel.number(), Qt::Key_Return);
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("70.00,50.00 100.00,100.00"));
        QCOMPARE(shop.messages, QStringList());
        QCOMPARE(shop.selected(), (QStringList{str("v1"), str("v2")}));
        action(shop.window, "Rotate...")->trigger();
        QCOMPARE(panel.number().text(), str("-90"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return frameOf(shop, 0) == str("10.00,10.00 60.00,40.00"); }));
    }

    void scales() {
        Workshop shop(2);
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Scale...")->trigger();
        const Below panel{shop};
        auto& height = panel.part<QLineEdit>("height");
        QCOMPARE(panel.number().text(), str("100"));
        QCOMPARE(height.text(), QString());
        QVERIFY(panel.says("Nothing changes at this size."));
        panel.number().setText(str("200"));
        QVERIFY(panel.says("Together they will measure 300 \xd7 60 mm."));
        height.setText(str("0"));
        QVERIFY(panel.says("Height: This needs a number above 0."));
        height.setText(str("50"));
        QVERIFY(panel.says("Together they will measure 300 \xd7 15 mm."));
        panel.apply().click();
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("-65.00,17.50 35.00,32.50"));
        // It would be wrong for most of what comes next.
        action(shop.window, "Scale...")->trigger();
        QCOMPARE(panel.number().text(), str("100"));
        QCOMPARE(panel.part<QLineEdit>("height").text(), QString());
        panel.number().setText(str("50"));
        QVERIFY(panel.says("Together they will measure 150 \xd7 7.5 mm.") ||
                panel.says("Together they will measure 150 \xd7 7,5 mm."));
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return frameOf(shop, 0) == str("10.00,10.00 60.00,40.00"); }));
    }

    void slants() {
        Workshop shop(2);
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Slant...")->trigger();
        const Below panel{shop};
        panel.number().setText(str("90"));
        QVERIFY(panel.says("Vertical lines, to the right: This needs a number from -85 to 85."));
        panel.number().setText(str("45"));
        QVERIFY(panel.says("Together they will measure 180 \xd7 30 mm."));
        panel.apply().click();
        QVERIFY(shop.settles());
        // The upper edge goes to the right.
        QCOMPARE(frameOf(shop, 0), str("-5.00,10.00 75.00,40.00"));
        QCOMPARE(contoursOf(shop, 0)[0].segments().size(), std::size_t(4));
        action(shop.window, "Slant...")->trigger();
        panel.number().setText(str("0"));
        QVERIFY(panel.says("Nothing changes at these angles."));
        panel.part<QLineEdit>("upwards").setText(str("45"));
        QVERIFY(panel.says("Together they will measure 180 \xd7 210 mm."));
    }

    void aligns() {
        Workshop shop(2);
        rectangleAt(shop, {10, 100}, 20, 20);
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Align...")->trigger();
        const Below panel{shop};
        QVERIFY(panel.says(""));
        QVERIFY(panel.apply().isEnabled());
        panel.apply().click();
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 1), str("10.00,10.00 60.00,40.00"));
        action(shop.window, "Align...")->trigger();
        QVERIFY(panel.says("They are lined up like this already."));
        QVERIFY(!panel.apply().isEnabled());
        panel.part<QComboBox>("edge").setCurrentIndex(5);
        panel.part<QComboBox>("to").setCurrentIndex(1);
        QVERIFY(panel.says(""));
        panel.apply().click();
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("10.00,370.00 60.00,400.00"));
        QCOMPARE(frameOf(shop, 2), str("10.00,380.00 30.00,400.00"));
        action(shop.window, "Align...")->trigger();
        QCOMPARE(panel.part<QComboBox>("edge").currentIndex(), 5);
        QCOMPARE(panel.part<QComboBox>("to").currentIndex(), 1);
    }

    void cutsTheLeftover() {
        QSettings().remove(str("path"));
        Workshop shop(1);
        action(shop.window, "Select None")->trigger();
        QAction* cut = action(shop.window, "Cut Leftover...");
        QVERIFY(until([&] { return shop.selected().isEmpty() && cut->isEnabled(); }));
        cut->trigger();
        Below panel{shop};
        QCOMPARE(panel.number().text(), str("20"));
        auto& turns = panel.part<QCheckBox>("allowCorner");
        QVERIFY(!turns.isChecked());
        // The rectangle ends at 60, 40, and the sheet is 600 x 400.
        QVERIFY(panel.says("Leftover up to the line: 520 \xd7 400 mm."));
        panel.number().setText(str("30"));
        QVERIFY(panel.says("Leftover up to the line: 510 \xd7 400 mm."));
        // It follows what is drawn, though nothing is selected.
        rectangleAt(shop, {0, 0}, 500, 20);
        QVERIFY(panel.says("Leftover up to the line: 600 \xd7 330 mm."));
        rectangleAt(shop, {0, 0}, 20, 390);
        QVERIFY(panel.says("Leftover up to the line: 70 \xd7 400 mm. An L-shaped line would keep "
                           "550 \xd7 330 mm."));
        turns.click();
        QVERIFY(panel.says("Leftover up to the line: 550 \xd7 330 mm."));
        const std::size_t before = objectsIn(shop.project());
        panel.apply().click();
        QVERIFY(shop.settles());
        QVERIFY(until([&] { return objectsIn(shop.project()) == before + 1; }));
        QVERIFY(!panel.path());
        QVERIFY(until([&] { return shop.selected().size() == 1; }));
        QCOMPARE(shop.messages.last(), str("Leftover up to the line: 550 \xd7 330 mm."));

        // Both choices are there the next time, and the line is not drawn twice.
        cut->trigger();
        QCOMPARE(panel.number().text(), str("30"));
        QVERIFY(panel.part<QCheckBox>("allowCorner").isChecked());
        QVERIFY(panel.says("The line is there already. Leftover up to the line: 550 \xd7 330 mm."));
        QVERIFY(!panel.apply().isEnabled());
        panel.path()->findChild<QCheckBox*>(str("allowCorner"))->click();
        QTest::keyClick(&panel.number(), Qt::Key_Return);
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), before + 1);
        action(shop.window, "Undo")->trigger();
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return objectsIn(shop.project()) == before; }));
        QSettings().remove(str("path"));
    }

    // Review of M5-17: with a part as large as the sheet there is no line, and none was there.
    void chopsACoveredSheet() {
        QSettings().remove(str("path"));
        Workshop shop(2);
        rectangleAt(shop, {0, 0}, 600, 400);
        action(shop.window, "Select None")->trigger();
        QAction* chop = action(shop.window, "Chop Contour...");
        QVERIFY(until([&] { return shop.selected().isEmpty() && chop->isEnabled(); }));
        chop->trigger();
        QVERIFY(until([&] {
            const auto labels = shop.window.findChildren<QLabel*>();
            return std::ranges::any_of(labels, [](const QLabel* l) {
                return l->text().contains(str("leave no room for a line"));
            });
        }));
        for (const QLabel* label : shop.window.findChildren<QLabel*>())
            QVERIFY2(!label->text().contains(str("The lines are there already")),
                     qPrintable(label->text()));
        QSettings().remove(str("path"));
    }

    // The sheet is 600 x 400, and two rectangles of 50 x 30 are at 10, 10 and 110, 10.
    void chopsTheContour() {
        QSettings().remove(str("path"));
        Workshop shop(2);
        action(shop.window, "Select None")->trigger();
        QAction* chop = action(shop.window, "Chop Contour...");
        QVERIFY(until([&] { return shop.selected().isEmpty() && chop->isEnabled(); }));
        chop->trigger();
        Below panel{shop};
        auto& perX = panel.part<QLineEdit>("perX");
        auto& perY = panel.part<QLineEdit>("perY");
        QCOMPARE(perX.text(), str("2"));
        QCOMPARE(perY.text(), str("1"));
        QCOMPARE(panel.number().text(), str("10"));
        QVERIFY(panel.says("Lines: 3."));
        // A bar from edge to edge is in the way of every upright line.
        rectangleAt(shop, {0, 300}, 600, 20);
        QVERIFY(panel.says("Lines: 3. Lines that stop at a part, where the waste may still hang "
                           "together: 2."));
        perX.setText(str("0"));
        QVERIFY(panel.says("Lines: 1."));
        perY.setText(str("2"));
        QVERIFY(panel.says("Lines: 2."));
        panel.number().setText(str("12"));
        const std::size_t before = objectsIn(shop.project());
        panel.apply().click();
        QVERIFY(shop.settles());
        QVERIFY(until([&] { return objectsIn(shop.project()) == before + 2; }));
        QVERIFY(!panel.path());
        QVERIFY(until([&] { return shop.selected().size() == 2; }));
        QCOMPARE(shop.messages.last(), str("Lines: 2."));

        // All three are there the next time, and nothing is drawn twice.
        chop->trigger();
        QCOMPARE(panel.part<QLineEdit>("perX").text(), str("0"));
        QCOMPARE(panel.part<QLineEdit>("perY").text(), str("2"));
        QCOMPARE(panel.number().text(), str("12"));
        QVERIFY(panel.says("The lines are there already. Lines: 2."));
        QVERIFY(!panel.apply().isEnabled());
        QTest::keyClick(&panel.number(), Qt::Key_Escape);
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return objectsIn(shop.project()) == before; }));
        QSettings().remove(str("path"));
    }

    // The panel is about the sheet that is shown, whatever becomes of that.
    void leftoverFollowsTheSheet() {
        QSettings().remove(str("path"));
        Workshop shop(1);
        QCOMPARE(run(shop.project(), "sheet.add", obj({{"name", "Other"}})), QString());
        QVERIFY(until([&] { return shop.project().view()->sheets.size() == 2; }));
        const auto objectsOn = [&](std::size_t sheet) {
            std::size_t n = 0;
            for (const auto& layer : shop.project().view()->sheets.at(sheet).layers)
                n += layer.drawables.size();
            return n;
        };
        action(shop.window, "Cut Leftover...")->trigger();
        const Below panel{shop};
        QVERIFY(panel.says("Leftover up to the line: 520 \xd7 400 mm."));
        Lists{shop}.choose("sheets", 1);
        QVERIFY(until([&] { return shop.canvas().sheet() != str("s1"); }));
        QVERIFY(panel.path());
        QVERIFY(panel.says("Nothing is drawn on this sheet, so there is nothing to cut off."));
        QVERIFY(!panel.apply().isEnabled());
        QTest::keyClick(&panel.number(), Qt::Key_Return);
        QVERIFY(panel.path());
        // Another program draws there, and the panel sees it.
        const doc::Id other = shop.canvas().sheet();
        const doc::Id on = shop.project().view()->sheets.at(1).layers.at(0).id;
        QVERIFY(
            doneAt(shop.agent->command(
                "draw.rectangle",
                obj({{"on", on}, {"corner", QJsonArray{0, 0}}, {"size", QJsonArray{600, 100}}}))) >
            0);
        QVERIFY(panel.says("Leftover up to the line: 600 \xd7 280 mm."));
        QTest::keyClick(&panel.number(), Qt::Key_Return);
        QVERIFY(shop.settles());
        QVERIFY(until([&] { return objectsOn(1) == 2; }));
        QCOMPARE(objectsOn(0), std::size_t(1));
        QCOMPARE(shop.canvas().sheet(), other);

        // Deleted while the panel is open: it is about the one that is shown then.
        action(shop.window, "Cut Leftover...")->trigger();
        QVERIFY(doneAt(shop.agent->command("sheet.remove", obj({{"id", other}}))) > 0);
        QVERIFY(until([&] { return shop.canvas().sheet() == str("s1"); }));
        QVERIFY(panel.path());
        QVERIFY(panel.says("Leftover up to the line: 520 \xd7 400 mm."));
        QSettings().remove(str("path"));
    }

    // Deleted before the command arrives.
    void leftoverOfASheetThatIsGone() {
        QSettings().remove(str("path"));
        Workshop shop(1);
        QCOMPARE(run(shop.project(), "sheet.add", obj({{"name", "Other"}})), QString());
        QVERIFY(until([&] { return shop.project().view()->sheets.size() == 2; }));
        action(shop.window, "Cut Leftover...")->trigger();
        const Below panel{shop};
        QVERIFY(panel.says("Leftover up to the line: 520 \xd7 400 mm."));
        QVERIFY(shop.isDoneUnseen("sheet.remove", obj({{"id", "s1"}})));
        panel.apply().click();
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QVERIFY(shop.settles());
        QVERIFY2(shop.messages.last().contains(str("No line was drawn.")),
                 qPrintable(shop.messages.last()));
        QCOMPARE(shop.project().view()->sheets.size(), std::size_t(1));
        QCOMPARE(objectsIn(shop.project()), std::size_t(0));
        QVERIFY(action(shop.window, "Cut Leftover...")->isEnabled());
    }

    // Twice before the first answer, and then taken back at once.
    void cutsTheLeftoverInAHurry() {
        QSettings().remove(str("path"));
        Workshop shop(1);
        QAction* cut = action(shop.window, "Cut Leftover...");
        const Below panel{shop};
        for (int i = 0; i < 2; ++i) {
            cut->trigger();
            panel.number().setText(str(i == 0 ? "20" : "30"));
            QTest::keyClick(&panel.number(), Qt::Key_Return);
            QVERIFY(!panel.path());
        }
        QVERIFY(shop.settles());
        QVERIFY(until([&] { return objectsIn(shop.project()) == 2; }));
        QCOMPARE(shop.messages.last(), str("Leftover up to the line: 510 \xd7 400 mm."));
        cut->trigger();
        panel.number().setText(str("40"));
        QTest::keyClick(&panel.number(), Qt::Key_Return);
        action(shop.window, "Undo")->trigger();
        action(shop.window, "Undo")->trigger();
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.settles());
        QVERIFY(until([&] { return objectsIn(shop.project()) == 1; }));
        QCOMPARE(shop.project().view()->sheets[0].layers.size(), std::size_t(1));
        QSettings().remove(str("path"));
    }

    // The host is gone while the panel is open.
    void leftoverAfterACrash() {
        Workshop shop(1);
        action(shop.window, "Cut Leftover...")->trigger();
        const Below panel{shop};
        QVERIFY(panel.apply().isEnabled());
        ProjectTab* tab = shop.window.project(0);
        QVERIFY(killHost(tab));
        if (panel.path())
            panel.apply().click();
        QVERIFY(!action(shop.window, "Cut Leftover...")->isEnabled());
        QVERIFY(press(tab, "Reopen"));
        QVERIFY(shows(shop.window, 0));
        QVERIFY(!panel.path());
    }

    // Everything was taken off the sheet, and all of it is free.
    void leftoverOfAnEmptiedSheet() {
        QSettings().remove(str("path"));
        Workshop shop(1);
        QCOMPARE(run(shop.project(), "path.cut-leftover", obj({{"sheet", "s1"}, {"distance", 20}})),
                 QString());
        QCOMPARE(run(shop.project(), "arrange.delete", obj({{"objects", "v1"}})), QString());
        QVERIFY(shop.settles());
        action(shop.window, "Cut Leftover...")->trigger();
        const Below panel{shop};
        const auto& shown = panel.part<QLabel>("result");
        QVERIFY(until([&] {
            shop.agent->pump();
            return shown.text() != str("Looking...");
        }));
        QVERIFY2(!shown.text().contains(str("No leftover is possible")), qPrintable(shown.text()));
    }

    // The line has a corner, and without one there is none.
    void leftoverWithoutItsCorner() {
        QSettings().remove(str("path"));
        Workshop shop(0);
        rectangleAt(shop, {0, 0}, 600, 50);
        rectangleAt(shop, {0, 0}, 50, 400);
        QCOMPARE(run(shop.project(), "path.cut-leftover",
                     obj({{"sheet", "s1"}, {"distance", 20}, {"allow_corner", true}})),
                 QString());
        QVERIFY(shop.settles());
        action(shop.window, "Cut Leftover...")->trigger();
        const Below panel{shop};
        const auto& shown = panel.part<QLabel>("result");
        QVERIFY(until([&] {
            shop.agent->pump();
            return shown.text() != str("Looking...");
        }));
        // It must not say in one breath that there is none, and how large it would be.
        QVERIFY2(!shown.text().contains(str("No leftover is possible")) ||
                     !shown.text().contains(str("would keep")),
                 qPrintable(shown.text()));
    }

    // The other tools of the panel still need something selected.
    void otherToolsStillNeedASelection() {
        Workshop shop(1);
        action(shop.window, "Select None")->trigger();
        QVERIFY(until([&] { return shop.selected().isEmpty(); }));
        QVERIFY(until([&] { return !action(shop.window, "Offset...")->isEnabled(); }));
        action(shop.window, "Cut Leftover...")->trigger();
        const Below panel{shop};
        action(shop.window, "Select All")->trigger();
        QVERIFY(until([&] { return action(shop.window, "Offset...")->isEnabled(); }));
        action(shop.window, "Offset...")->trigger();
        QVERIFY(panel.path());
        action(shop.window, "Select None")->trigger();
        QVERIFY(panel.says("Select what it should be done with."));
        QTest::keyClick(&panel.number(), Qt::Key_Escape);
        QVERIFY(!panel.path());
    }

    // The sheet is 600 by 400 mm. What is selected keeps its places in relation to each other.
    void centresOnTheSheet() {
        Workshop shop(2);
        rectangleAt(shop, {10, 100}, 20, 20);
        action(shop.window, "Select All")->trigger();
        QAction* centre = action(shop.window, "Centre on Sheet");
        QCOMPARE(centre->shortcut(), QKeySequence(Qt::Key_F9));
        QTest::keyClick(&shop.window, Qt::Key_F9);
        QVERIFY(shop.settles());
        // The box around all three was from 10, 10 to 160, 120.
        QCOMPARE(frameOf(shop, 0), str("225.00,145.00 275.00,175.00"));
        QCOMPARE(frameOf(shop, 1), str("325.00,145.00 375.00,175.00"));
        QCOMPARE(frameOf(shop, 2), str("225.00,235.00 245.00,255.00"));
        QCOMPARE(shop.selected().size(), 3);
        QCOMPARE(shop.messages, QStringList());

        const auto revision = shop.project().view()->revision;
        centre->trigger();
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, revision);

        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return frameOf(shop, 0) == str("10.00,10.00 60.00,40.00"); }));
        QCOMPARE(frameOf(shop, 2), str("10.00,100.00 30.00,120.00"));
    }

    // The key, with whatever else is going on in the window.
    void centresAtAnyMoment() {
        Workshop shop(3);
        QAction* centre = action(shop.window, "Centre on Sheet");
        action(shop.window, "Select None")->trigger();
        QVERIFY(until([&] { return !centre->isEnabled(); }));
        const auto revision = shop.project().view()->revision;
        QTest::keyClick(&shop.window, Qt::Key_F9);
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, revision);

        // What the arrow keys do comes first, and is a step of its own.
        shop.click({10, 25});
        QVERIFY(until([&] { return centre->isEnabled(); }));
        shop.key(Qt::Key_Right);
        shop.key(Qt::Key_F9);
        QVERIFY(until([&] { return frameOf(shop, 0) == str("275.00,185.00 325.00,215.00"); }));
        QCOMPARE(frameOf(shop, 1), str("110.00,10.00 160.00,40.00"));
        shop.key(Qt::Key_F9);
        QVERIFY(until([&] { return shop.messages.contains(str("It is in the middle already.")); }));
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return frameOf(shop, 0).startsWith(u"11.00,10.00"); }));

        // The keyboard is in a field for numbers, and one object is locked meanwhile.
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Transform Tool")->trigger();
        const Numbers numbers{shop};
        numbers.field("toX").setFocus();
        QTest::keyClick(&numbers.field("toX"), Qt::Key_F9);
        QVERIFY(until([&] { return frameOf(shop, 2) == str("374.50,185.00 424.50,215.00"); }));
        QCOMPARE(frameOf(shop, 0), str("175.50,185.00 225.50,215.00"));
        QCOMPARE(run(shop.project(), "layer.lock", obj({{"id", layerIds(shop)[0]}})), QString());
        const auto locked = shop.project().view()->revision;
        QTest::keyClick(&shop.window, Qt::Key_F9);
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, locked);
    }

    // Old files have names in capitals. This is the dialog of Qt, not one of a desktop.
    void listsNamesInCapitals() {
        QTemporaryDir folder;
        for (const char* name : {"A.WMF", "b.Dwg", "c.eps", "d.txt"}) {
            QFile file(folder.filePath(str(name)));
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
        Workshop shop(0);
        action(shop.window, "Import...")->trigger();
        auto* dialog = shop.window.findChild<QFileDialog*>();
        QVERIFY(dialog);
        dialog->setDirectory(folder.path());
        const auto* list = dialog->findChild<QListView*>(str("listView"));
        QVERIFY(list);
        const auto listed = [&] {
            QStringList names;
            for (int row = 0; row < list->model()->rowCount(list->rootIndex()); ++row)
                names << list->model()->index(row, 0, list->rootIndex()).data().toString();
            names.sort();
            return names;
        };
        QVERIFY(until([&] { return listed().size() == 3; }));
        QCOMPARE(listed(), (QStringList{str("A.WMF"), str("b.Dwg"), str("c.eps")}));
        dialog->reject();
    }

    void distributes() {
        Workshop shop(2);
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Distribute...")->trigger();
        const Below panel{shop};
        QVERIFY(panel.says("Nothing has to move. The first and the last stay, so it takes three."));
        QVERIFY(!panel.apply().isEnabled());
        rectangleAt(shop, {260, 10}, 100, 30);
        action(shop.window, "Select All")->trigger();
        QVERIFY(panel.says(""));
        panel.apply().click();
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 1), str("147.50,10.00 197.50,40.00"));
        action(shop.window, "Distribute...")->trigger();
        panel.part<QComboBox>("by").setCurrentIndex(1);
        QVERIFY(panel.says(""));
        panel.apply().click();
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 1), str("135.00,10.00 185.00,40.00"));
    }

    // Everything new that is selected, from the lower left to the upper right corner.
    static QString selectedFrame(Workshop& shop) {
        geom::Bounds all;
        const QStringList ids = shop.selected();
        for (const auto& one : shop.project().view()->sheets[0].layers[0].drawables)
            if (ids.contains(one->id))
                for (const geom::Contour& contour : one->contours)
                    all.include(contour.bounds());
        return str("%1,%2 %3,%4").arg(all.min.x).arg(all.min.y).arg(all.max.x).arg(all.max.y);
    }

    void duplicates() {
        Workshop shop(2);
        shop.click({10, 25});
        action(shop.window, "Duplicate")->trigger();
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(3));
        QCOMPARE(shop.messages, QStringList{str("New objects: 1.")});
        QVERIFY(until([&] { return shop.selected() == QStringList{str("v3")}; }));
        QCOMPARE(selectedFrame(shop), str("20,20 70,50"));
        // Again, from the copy.
        action(shop.window, "Duplicate")->trigger();
        QVERIFY(until([&] { return shop.selected() == QStringList{str("v4")}; }));
        QCOMPARE(selectedFrame(shop), str("30,30 80,60"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return objectsIn(shop.project()) == 3; }));
    }

    void copiesInAGrid() {
        Workshop shop(2);
        shop.click({10, 25});
        action(shop.window, "Copies in a Grid...")->trigger();
        const Below panel{shop};
        QVERIFY(panel.says("New objects: 1."));
        auto& columns = panel.part<QLineEdit>("columns");
        columns.setText(str("1.5"));
        QVERIFY(panel.says("Columns: This needs a whole number from 1 to 10001."));
        columns.setText(str("0"));
        QVERIFY(panel.says("Columns: This needs a whole number from 1 to 10001."));
        columns.setText(str("1"));
        QVERIFY(panel.says("One column and one row are what is there already."));
        QVERIFY(!panel.apply().isEnabled());
        columns.setText(str("2"));
        panel.part<QLineEdit>("rows").setText(str("3"));
        panel.part<QLineEdit>("right").setText(str("60"));
        panel.part<QLineEdit>("up").setText(str("-40"));
        QVERIFY(panel.says("New objects: 5."));
        panel.apply().click();
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(7));
        // With the first one.
        QVERIFY(until([&] { return shop.selected().size() == 6; }));
        QVERIFY(shop.selected().contains(str("v1")));
        QCOMPARE(selectedFrame(shop), str("10,-70 120,40"));
        action(shop.window, "Copies in a Grid...")->trigger();
        QCOMPARE(panel.part<QLineEdit>("rows").text(), str("3"));
        QCOMPARE(panel.part<QLineEdit>("right").text(), str("60"));
        QCOMPARE(panel.part<QLineEdit>("up").text(), str("-40"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return objectsIn(shop.project()) == 2; }));
    }

    void copiesInACircle() {
        Workshop shop(1);
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Copies in a Circle...")->trigger();
        const Below panel{shop};
        QVERIFY(panel.says("New objects: 5."));
        panel.part<QLineEdit>("count").setText(str("1"));
        QVERIFY(panel.says("How many, with the first: This needs a whole number from 2 to 10001."));
        panel.part<QLineEdit>("count").setText(str("2"));
        panel.part<QLineEdit>("centreX").setText(str("100"));
        panel.part<QLineEdit>("centreY").setText(str("120"));
        panel.part<QLineEdit>("step").setText(str("400"));
        QVERIFY(panel.says("Angle between them: This needs a number from -360 to 360."));
        panel.part<QLineEdit>("step").setText(str("90"));
        QVERIFY(panel.part<QCheckBox>("turn").isChecked());
        QVERIFY(panel.says("New objects: 1."));
        panel.apply().click();
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 1), str("180.00,30.00 210.00,80.00"));
        QVERIFY(until([&] { return shop.selected() == (QStringList{str("v1"), str("v2")}); }));
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return objectsIn(shop.project()) == 1; }));

        action(shop.window, "Copies in a Circle...")->trigger();
        QCOMPARE(panel.part<QLineEdit>("centreX").text(), str("100"));
        QCOMPARE(panel.part<QLineEdit>("centreY").text(), str("120"));
        // A full turn again.
        QCOMPARE(panel.part<QLineEdit>("step").text(), QString());
        panel.part<QCheckBox>("turn").setChecked(false);
        QVERIFY(panel.says("New objects: 1."));
        panel.apply().click();
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 1), str("140.00,200.00 190.00,230.00"));
        action(shop.window, "Copies in a Circle...")->trigger();
        QVERIFY(!panel.part<QCheckBox>("turn").isChecked());
    }

    void groups() {
        Workshop shop(3);
        shop.click({10, 25});
        shop.click({110, 25}, Qt::ShiftModifier);
        action(shop.window, "Group")->trigger();
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(2));
        QVERIFY(until([&] { return shop.selected() == QStringList{str("v4")}; }));
        action(shop.window, "Ungroup")->trigger();
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(3));
        QVERIFY(until([&] { return shop.selected() == (QStringList{str("v1"), str("v2")}); }));
        QCOMPARE(shop.messages,
                 (QStringList{str("They are one group now."), str("Objects from it: 2.")}));
        action(shop.window, "Ungroup")->trigger();
        QVERIFY(until([&] { return shop.messages.size() == 3; }));
        QCOMPARE(shop.messages.back(), str("Object v1 is not a group. Nothing was ungrouped."));
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return objectsIn(shop.project()) == 2; }));
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return objectsIn(shop.project()) == 3; }));
    }

    void makesPaths() {
        Workshop shop(2);
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Turn into Paths")->trigger();
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 60.00,40.00"));
        action(shop.window, "Turn into Paths")->trigger();
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, (QStringList{str("Shapes and texts made into paths: 2."),
                                             str("They are paths already.")}));
        QCOMPARE(shop.selected().size(), 2);
    }

    void turnsNothingThatChanged() {
        Workshop shop(2);
        action(shop.window, "Select All")->trigger();
        QVERIFY(shop.settles());
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", str("v1")}, {"by", QJsonArray{5, 0}}})));
        action(shop.window, "Rotate a Quarter to the Left")->trigger();
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QCOMPARE(shop.messages, QStringList{str("Another program changed this meanwhile: v1. "
                                                "Nothing was turned.")});
        QVERIFY(until([&] { return frameOf(shop, 0) == str("15.00,10.00 65.00,40.00"); }));
    }

    void turnsByKeys() {
        Workshop shop(2);
        QVERIFY(QTest::qWaitForWindowActive(&shop.window));
        action(shop.window, "Select All")->trigger();
        shop.key(Qt::Key_L, Qt::ControlModifier);
        QVERIFY(until([&] { return frameOf(shop, 0) == str("70.00,-50.00 100.00,0.00"); }));
        shop.key(Qt::Key_R, Qt::ControlModifier);
        QVERIFY(until([&] { return frameOf(shop, 0) == str("10.00,10.00 60.00,40.00"); }));
        shop.key(Qt::Key_D, Qt::ControlModifier);
        QVERIFY(until([&] { return shop.selected() == (QStringList{str("v3"), str("v4")}); }));
        shop.key(Qt::Key_G, Qt::ControlModifier);
        QVERIFY(until([&] { return shop.selected() == QStringList{str("v5")}; }));
        shop.key(Qt::Key_G, Qt::ControlModifier | Qt::ShiftModifier);
        QVERIFY(until([&] { return shop.selected() == (QStringList{str("v3"), str("v4")}); }));
    }

    void cutsCorners_data() {
        QTest::addColumn<QString>("title");
        QTest::addColumn<QString>("frame");
        QTest::addColumn<int>("segments");
        QTest::newRow("round") << str("Round Corners...") << str("10.00,10.00 60.00,40.00") << 8;
        QTest::newRow("bevel") << str("Bevel Corners...") << str("10.00,10.00 60.00,40.00") << 8;
        // The centre of the cutter is 3 mm from the corner, on the bisector and on the longer edge.
        // An arc of a dogbone has the old corner in its middle, where it is parted.
        QTest::newRow("dogbone") << str("Dogbones...") << str("9.12,9.12 60.88,40.88") << 12;
        QTest::newRow("t-bone") << str("T-Bones...") << str("10.00,7.00 60.00,43.00") << 8;
    }
    void cutsCorners() {
        QFETCH(QString, title);
        QFETCH(QString, frame);
        QFETCH(int, segments);
        Workshop shop(2);
        shop.click({10, 25});
        action(shop.window, qPrintable(title))->trigger();
        const Below panel{shop};
        const bool isBone = title.contains(str("Bones")) || title.contains(str("bones"));
        if (isBone) {
            // Around a part the cutter reaches each corner.
            QVERIFY(panel.says("There is no corner that the cutter leaves."));
            panel.part<QComboBox>("side").setCurrentIndex(1);
        }
        QVERIFY(panel.says("Corners changed: 4."));
        panel.number().setText(str("60"));
        QVERIFY(panel.becomes("left", "Corners left alone, as an edge is too short: 4."));
        QVERIFY(!panel.apply().isEnabled());
        panel.number().setText(str("0"));
        QVERIFY(panel.says(isBone ? "Radius of the cutter: This needs a number above 0."
                                  : "This needs a number above 0."));
        panel.number().setText(str("3"));
        if (isBone) {
            panel.part<QLineEdit>("clearance").setText(str("-1"));
            QVERIFY(panel.says("Added to it: This needs a number that is not below 0."));
            panel.part<QLineEdit>("clearance").setText(str("0"));
        }
        QVERIFY(panel.says("Corners changed: 4."));
        panel.apply().click();
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{str("Corners changed: 4.")});
        QCOMPARE(contoursOf(shop, 0)[0].segments().size(), std::size_t(segments));
        QCOMPARE(frameOf(shop, 0), frame);
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return contoursOf(shop, 0)[0].segments().size() == 4; }));

        // The cutter is the same the next time.
        action(shop.window, qPrintable(title))->trigger();
        QCOMPARE(panel.number().text(), str("3"));
        if (isBone)
            QCOMPARE(panel.part<QComboBox>("side").currentIndex(), 1);
    }

    // ---- Single corners

    static bool sameEnds(const geom::Segment& a, const geom::Segment& b) {
        const auto near = [](geom::Vec2 p, geom::Vec2 q) { return geom::distance(p, q) < 1e-6; };
        return near(a.pointAt(0.5), b.pointAt(0.5)) &&
               ((near(a.start(), b.start()) && near(a.end(), b.end())) ||
                (near(a.start(), b.end()) && near(a.end(), b.start())));
    }
    // Clicks there. What was marked is then a part of the object, in one step.
    static void doesWhatItShows(Workshop& shop, std::size_t object, geom::Vec2 at) {
        shop.go(at + geom::Vec2{0.0, 60.0});
        shop.go(at);
        const auto cut = shop.canvas().piece();
        QVERIFY(cut && shop.canvas().marks().corner);
        QCOMPARE(shop.canvas().cursor().shape(), Qt::PointingHandCursor);
        const auto revision = shop.project().view()->revision;
        shop.messages.clear();
        shop.click(at);
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{str("Corners changed: 1.")});
        QCOMPARE(shop.project().view()->revision, revision + 1);
        for (const geom::Segment& marked : cut->segments())
            QVERIFY(std::ranges::any_of(contoursOf(shop, object), [&](const auto& contour) {
                return std::ranges::any_of(contour.segments(), [&](const geom::Segment& one) {
                    return sameEnds(one, marked);
                });
            }));
    }

    void cutsOneCorner_data() {
        QTest::addColumn<QString>("title");
        QTest::addColumn<QString>("frame");
        QTest::newRow("round") << str("Round Corners...") << str("10.00,10.00 60.00,40.00");
        QTest::newRow("bevel") << str("Bevel Corners...") << str("10.00,10.00 60.00,40.00");
        QTest::newRow("dogbone") << str("Dogbones...") << str("10.00,10.00 60.88,40.88");
    }
    void cutsOneCorner() {
        QFETCH(QString, title);
        QFETCH(QString, frame);
        Workshop shop(2);
        // Nothing is selected, and nothing needs to be.
        QVERIFY(action(shop.window, qPrintable(title))->isEnabled());
        QVERIFY(!action(shop.window, "Join > By Coincident Nodes...")->isEnabled());
        action(shop.window, qPrintable(title))->trigger();
        const Below panel{shop};
        QVERIFY(panel.path());
        QVERIFY(panel.says("For all corners of an object, select it."));
        QVERIFY(panel.part<QLabel>("hint").isVisible());
        panel.number().setText(str("3"));
        doesWhatItShows(shop, 0, {60, 40});
        QCOMPARE(frameOf(shop, 0), frame);
        QCOMPARE(shop.selected(), QStringList{});
        // The strip stays for the next one.
        QVERIFY(panel.path());
        doesWhatItShows(shop, 1, {110, 10});
        doesWhatItShows(shop, 0, {10, 10});

        // Elsewhere a click selects, and then it is about all corners again.
        shop.click({10, 25});
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        QVERIFY(panel.path());
        for (int i = 0; i < 3; ++i)
            action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return contoursOf(shop, 0)[0].segments().size() == 4; }));
        QCOMPARE(contoursOf(shop, 1)[0].segments().size(), std::size_t(4));

        // The number is remembered, also without the button.
        QTest::keyClick(&panel.number(), Qt::Key_Escape);
        QVERIFY(!panel.path());
        shop.go({200, 200});
        shop.go({60, 40});
        QVERIFY(!shop.canvas().piece() && !shop.canvas().marks().corner);
        action(shop.window, qPrintable(title))->trigger();
        QCOMPARE(panel.number().text(), str("3"));
    }

    void cutsTBones() {
        Workshop shop(0);
        rectangleAt(shop, {100, 100}, 100, 100);
        QCOMPARE(run(shop.project(), "draw.polyline",
                     obj({{"on", "l1"},
                          {"points", QJsonArray{QJsonArray{400, 100}, QJsonArray{470, 170},
                                                QJsonArray{400, 240}, QJsonArray{330, 170}}},
                          {"closed", true}})),
                 QString());
        QVERIFY(hasObjects(shop, 2));
        action(shop.window, "T-Bones...")->trigger();
        const Below panel{shop};
        panel.number().setText(str("5"));
        const QString first = panel.part<QLabel>("hint").text();

        // The top and then the right: it sticks out upwards. The other way round, to the right.
        shop.click({140, 200});
        QCOMPARE(shop.canvas().marks().sides.size(), std::size_t(1));
        QVERIFY(panel.part<QLabel>("hint").text() != first);
        doesWhatItShows(shop, 0, {200, 140});
        QCOMPARE(frameOf(shop, 0), str("100.00,100.00 200.00,205.00"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return contoursOf(shop, 0)[0].segments().size() == 4; }));
        shop.click({200, 140});
        doesWhatItShows(shop, 0, {140, 200});
        QCOMPARE(frameOf(shop, 0), str("100.00,100.00 205.00,200.00"));

        // One that stands on its tip: the lower right side, then the upper right one.
        shop.click({435, 135});
        doesWhatItShows(shop, 1, {435, 205});
        geom::Bounds all;
        for (const geom::Contour& contour : contoursOf(shop, 1))
            all.include(contour.bounds());
        // The centre lies 5 mm from the tip on the first side.
        QVERIFY(std::abs(all.max.x - (470.0 - 5.0 / std::numbers::sqrt2 + 5.0)) < 1e-6);
        QVERIFY(std::abs(all.max.y - 240.0) < 1e-6);
        QCOMPARE(shop.selected(), QStringList{});
    }

    void letsGoOfTheFirstSide() {
        Workshop shop(2);
        action(shop.window, "T-Bones...")->trigger();
        const Below panel{shop};
        const auto held = [&] { return shop.canvas().marks().sides.size(); };
        const QString hint = panel.part<QLabel>("hint").text();
        const auto revision = shop.project().view()->revision;
        shop.click({30, 40});
        shop.click({35, 40});
        QCOMPARE(shop.messages, QStringList{str("This is the same side.")});
        // Of another object, or on the other side.
        shop.messages.clear();
        shop.click({110, 25});
        shop.click({30, 10});
        QCOMPARE(shop.messages.size(), 2);
        QCOMPARE(shop.messages[0], shop.messages[1]);
        QVERIFY(shop.canvas().marks().sides.size() == 2 && !shop.canvas().piece());
        // Where there is nothing it is only a click.
        shop.click({85, 60});
        QCOMPARE(held(), std::size_t(1));

        shop.key(Qt::Key_Escape);
        QCOMPARE(held(), std::size_t(0));
        QCOMPARE(panel.part<QLabel>("hint").text(), hint);
        QVERIFY(panel.path());
        shop.click({30, 40});
        QTest::keyClick(&panel.number(), Qt::Key_Escape);
        QVERIFY(panel.path());
        QTest::keyClick(&panel.number(), Qt::Key_Escape);
        QVERIFY(!panel.path());
        QCOMPARE(held(), std::size_t(0));

        // Someone else changes it.
        action(shop.window, "T-Bones...")->trigger();
        shop.click({30, 40});
        shop.go({85, 60});
        QCOMPARE(held(), std::size_t(1));
        shop.agent->command("transform.move",
                            obj({{"objects", str("v1")}, {"by", QJsonArray{0, 100}}}));
        QVERIFY(until([&] { return held() == 0; }));
        QCOMPARE(panel.part<QLabel>("hint").text(), hint);
        QCOMPARE(shop.project().view()->revision, revision + 1);
        // Another tool, and the strip and all of it is gone.
        shop.click({130, 40});
        QCOMPARE(held(), std::size_t(1));
        action(shop.window, "Rectangle")->trigger();
        QVERIFY(!panel.path());
        QCOMPARE(held(), std::size_t(0));
        // It does not come back either.
        action(shop.window, "T-Bones...")->trigger();
        shop.go({130, 60});
        QCOMPARE(held(), std::size_t(0));
        // With the second click it is done with, even before the host has answered.
        panel.number().setText(str("3"));
        shop.click({130, 40});
        QCOMPARE(held(), std::size_t(1));
        shop.click({160, 25});
        QTest::keyClick(&panel.number(), Qt::Key_Escape);
        QVERIFY(!panel.path());
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, revision + 2);
    }

    void saysWhyACornerIsLeft() {
        Workshop shop(1);
        line(shop, {200, 100}, {250, 100});
        action(shop.window, "Round Corners...")->trigger();
        const Below panel{shop};
        panel.number().setText(str("40"));
        const auto revision = shop.project().view()->revision;
        shop.go({60, 40});
        QVERIFY(shop.canvas().marks().corner && !shop.canvas().piece());
        shop.click({60, 40});
        QCOMPARE(shop.messages, QStringList{str("A side of this corner is too short for it.")});
        shop.messages.clear();
        panel.number().setText(str("x"));
        shop.click({60, 40});
        QCOMPARE(shop.messages, QStringList{str("This needs a number above 0.")});
        // It follows what is typed while the pointer stays.
        panel.number().setText(str("4"));
        QVERIFY(shop.canvas().piece());
        const double length = shop.canvas().piece()->length();
        panel.number().setText(str("8"));
        QVERIFY(std::abs(shop.canvas().piece()->length() - 2.0 * length) < 1e-9);
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, revision);

        // It is about what was seen.
        shop.messages.clear();
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", str("v1")}, {"by", QJsonArray{5, 0}}})));
        shop.click({60, 40});
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QCOMPARE(shop.messages, QStringList{str("Another program changed this meanwhile: v1. "
                                                "No corner was rounded.")});
    }

    // Clicks that come before the last one is done, and double clicks.
    void cutsCornersFast() {
        Workshop shop(1);
        action(shop.window, "Round Corners...")->trigger();
        Below{shop}.number().setText(str("3"));
        const auto revision = shop.project().view()->revision;
        shop.click({60, 40});
        const auto marked = shop.canvas().piece();
        shop.go({10, 10});
        // Until it is done.
        if (shop.project().view()->revision == revision) {
            QVERIFY(marked && shop.canvas().piece() == marked);
            QCOMPARE(shop.canvas().marks().corner, (geom::Vec2{60, 40}));
        }
        shop.click({10, 10});
        QVERIFY(until([&] { return shop.project().view()->revision == revision + 2; }));
        QVERIFY(shop.settles());
        QCOMPARE(contoursOf(shop, 0)[0].segments().size(), std::size_t(6));
        const QPoint at = shop.at({60, 10});
        QTest::mouseClick(&shop.canvas(), Qt::LeftButton, {}, at);
        QTest::mouseDClick(&shop.canvas(), Qt::LeftButton, {}, at);
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, revision + 3);
        QCOMPARE(shop.selected(), QStringList{});

        // One that waits is given up with the strip, also if there is a new one at once.
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return shop.project().view()->revision == revision + 4; }));
        shop.click({60, 10});
        shop.click({10, 40});
        shop.key(Qt::Key_Escape);
        QVERIFY(Below{shop}.path());
        action(shop.window, "Round Corners...")->trigger();
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, revision + 5);
    }

    // A click acts on the corner that was to be seen, whatever else is on its way.
    void cutsCornersAfterOwnChanges() {
        Workshop shop(1);
        const QString changed =
            str("What was clicked has changed meanwhile. The corner was left as it was.");
        action(shop.window, "Round Corners...")->trigger();
        Below{shop}.number().setText(str("3"));
        shop.click({60, 40});
        QVERIFY(shop.settles());
        QCOMPARE(contoursOf(shop, 0)[0].segments().size(), std::size_t(5));

        // The undo does not touch this one.
        action(shop.window, "Undo")->trigger();
        shop.click({10, 10});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QVERIFY(!shop.messages.contains(changed));
        shop.messages.clear();
        QCOMPARE(lengthOf(shop), 160.0 - 6.0 + 1.5 * std::numbers::pi);

        // Here it puts another corner of the same object there.
        QCOMPARE(run(shop.project(), "transform.move",
                     obj({{"objects", str("v1")}, {"by", QJsonArray{50, 0}}})),
                 QString());
        QVERIFY(shop.settles());
        const double before = lengthOf(shop);
        shop.go({60, 40});
        QVERIFY(shop.canvas().piece());
        action(shop.window, "Undo")->trigger();
        shop.click({60, 40});
        shop.go({200, 200});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(std::exchange(shop.messages, {}), QStringList{changed});
        QVERIFY(!shop.canvas().marks().corner);
        QCOMPARE(lengthOf(shop), before);

        // Nothing stays marked on another sheet, or when the pointer has left.
        shop.go({60, 40});
        QVERIFY(shop.canvas().piece());
        QVERIFY(shop.canvas().marks().corner);
        action(shop.window, "Undo")->trigger(); // of the first one
        action(shop.window, "Redo")->trigger();
        QEvent leave(QEvent::Leave);
        QCoreApplication::sendEvent(&shop.canvas(), &leave);
        QVERIFY(shop.settles());
        QVERIFY(!shop.canvas().piece());
        QVERIFY(!shop.canvas().marks().corner);
        QCOMPARE(shop.messages, QStringList{});
        action(shop.window, "Duplicate Sheet")->trigger();
        QVERIFY(until([&] { return shop.canvas().sheet() != str("s1"); }));
        QVERIFY(shop.settles());
        shop.click({60, 40});
        QVERIFY(shop.canvas().marks().corner);
        Lists{shop}.choose("sheets", 0);
        QVERIFY(!shop.canvas().marks().corner);
    }

    // The first click for the next corner can come before the last corner is done.
    void keepsASideMeanwhile() {
        Workshop shop(2);
        action(shop.window, "T-Bones...")->trigger();
        Below{shop}.number().setText(str("3"));
        shop.click({30, 40});
        shop.click({60, 25});
        shop.click({130, 40});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(shop.canvas().marks().sides.size(), std::size_t(1));
        QCOMPARE(shop.messages.size(), 1); // of the first
        shop.click({160, 25});
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages.size(), 2);
        QCOMPARE(shop.messages[0], shop.messages[1]);
        QVERIFY(contoursOf(shop, 1)[0].segments().size() > 4);
        // Also of the object that is about to become another one.
        const std::size_t before = contoursOf(shop, 0)[0].segments().size();
        shop.click({30, 10});
        shop.click({10, 25});
        shop.click({60, 20});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(shop.canvas().marks().sides.size(), std::size_t(1));
        QCOMPARE(shop.messages.size(), 3);
        QVERIFY(contoursOf(shop, 0)[0].segments().size() > before);
        shop.click({30, 10});
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages.size(), 4);
        QCOMPARE(shop.messages[2], shop.messages[3]);
    }

    // ---- Single corners, by the reviewer

    static std::size_t segmentsOf(Workshop& shop, std::size_t object) {
        std::size_t n = 0;
        for (const geom::Contour& contour : contoursOf(shop, object))
            n += contour.segments().size();
        return n;
    }

    // Two parts of one object that touch at their corners. One cut is shown, so one is made.
    void cutsOnlyWhatIsShown_data() {
        QTest::addColumn<QString>("title");
        QTest::addColumn<bool>("isBySides");
        QTest::newRow("round") << str("Round Corners...") << false;
        QTest::newRow("bevel") << str("Bevel Corners...") << false;
        QTest::newRow("dogbone") << str("Dogbones...") << false;
        QTest::newRow("t-bone") << str("T-Bones...") << true;
    }
    void cutsOnlyWhatIsShown() {
        QFETCH(QString, title);
        QFETCH(bool, isBySides);
        Workshop shop(0);
        rectangleAt(shop, {100, 100}, 100, 100);
        rectangleAt(shop, {200, 200}, 100, 100);
        QCOMPARE(run(shop.project(), "arrange.group", obj({{"objects", "v1 v2"}})), QString());
        QVERIFY(hasObjects(shop, 1));
        QCOMPARE(contoursOf(shop, 0).size(), std::size_t(2));
        action(shop.window, qPrintable(title))->trigger();
        Below{shop}.number().setText(str("5"));
        const auto old = contoursOf(shop, 0);
        geom::Vec2 at{200, 200};
        if (isBySides) {
            shop.click({150, 200});
            at = {200, 150};
        }
        shop.go({150, 350});
        shop.go(at);
        QVERIFY(shop.canvas().piece());
        shop.click(at);
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        const auto& now = contoursOf(shop, 0);
        QCOMPARE(int(now[0] != old[0]) + int(now[1] != old[1]), 1);
        QCOMPARE(shop.messages, QStringList{str("Corners changed: 1.")});
    }

    // Two parts with a side in common: the corner is of the one the first side belongs to.
    void tBonesBesideAnother() {
        Workshop shop(0);
        rectangleAt(shop, {100, 100}, 100, 100);
        rectangleAt(shop, {200, 100}, 100, 100);
        action(shop.window, "T-Bones...")->trigger();
        Below{shop}.number().setText(str("5"));
        shop.click({150, 200});
        shop.click({200, 150});
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{str("Corners changed: 1.")});
        QCOMPARE(frameOf(shop, 0), str("100.00,100.00 200.00,205.00"));
    }

    // Of a part with all other corners rounded, both sides of the last one are one line.
    void tBonesTheLastCorner() {
        Workshop shop(0);
        rectangleAt(shop, {100, 100}, 100, 100);
        QCOMPARE(run(shop.project(), "corner.fillet",
                     obj({{"objects", "v1"},
                          {"radius", 10},
                          {"at", QJsonArray{QJsonArray{100, 100}, QJsonArray{200, 100},
                                            QJsonArray{100, 200}}}})),
                 QString());
        QVERIFY(until([&] { return segmentsOf(shop, 0) == 7; }));
        action(shop.window, "T-Bones...")->trigger();
        Below{shop}.number().setText(str("5"));
        shop.click({150, 200});
        shop.click({200, 150});
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{str("Corners changed: 1.")});
        QCOMPARE(frameOf(shop, 0), str("100.00,100.00 200.00,205.00"));
    }

    // The first side is clicked before the host has answered to a move, and the second after.
    void sideOfWhatWasJustMoved() {
        Workshop shop(1);
        shop.click({10, 25});
        action(shop.window, "T-Bones...")->trigger();
        Below{shop}.number().setText(str("3"));
        shop.key(Qt::Key_Right, Qt::ShiftModifier);
        QVERIFY(shop.settles());
        const double by = contoursOf(shop, 0)[0].bounds().min.x - 10.0;
        shop.key(Qt::Key_Right, Qt::ShiftModifier);
        shop.click({35 + 2 * by, 40});
        QCOMPARE(shop.canvas().marks().sides.size(), std::size_t(1));
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList());
        shop.click({60 + 2 * by, 25});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{str("Corners changed: 1.")});
    }

    // Four parts that touch. Each side of a corner is one that another part has too, but only one
    // part has both.
    void tBonesAmongFour() {
        for (int part = 0; part < 4; ++part) {
            Workshop shop(0);
            for (const geom::Vec2 at : {geom::Vec2{100, 100}, {200, 100}, {100, 200}, {200, 200}})
                rectangleAt(shop, at, 100, 100);
            action(shop.window, "T-Bones...")->trigger();
            Below{shop}.number().setText(str("5"));
            shop.click({200, part < 2 ? 150.0 : 250.0});
            shop.click({part % 2 ? 250.0 : 150.0, 200});
            QVERIFY(shop.settles());
            QVERIFY(shop.settles());
            QVERIFY2(shop.messages == QStringList{str("Corners changed: 1.")},
                     qPrintable(QString::number(part) + shop.messages.join(u'|')));
            for (int i = 0; i < 4; ++i)
                QCOMPARE(segmentsOf(shop, std::size_t(i)) > 4, i == part);
        }
    }

    // Whoever clicks faster than the host answers may lose a corner, but does not get another.
    void tBonesFast() {
        Workshop shop(2);
        action(shop.window, "T-Bones...")->trigger();
        Below{shop}.number().setText(str("3"));
        shop.click({30, 40});
        shop.click({60, 25});
        shop.click({130, 40});
        shop.click({160, 25});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        // The next one is to stick out below.
        shop.click({130, 10});
        shop.click({110, 25});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QVERIFY2(frameOf(shop, 1).startsWith(str("110.00,7.00")), qPrintable(frameOf(shop, 1)));
    }

    // A first side is held while an own change of its object is on its way, and Undo goes back
    // through the clicks one by one.
    void sidesOfWhatIsChanging() {
        Workshop shop(2);
        action(shop.window, "T-Bones...")->trigger();
        Below{shop}.number().setText(str("3"));
        // Four corners as fast as anybody can click: of those that wait only the last counts, but
        // no side is taken for one of another pair.
        shop.click({30, 40});
        shop.click({60, 25}); // is sent
        shop.click({30, 10});
        shop.click({10, 25}); // waits
        shop.click({20, 40}); // a first side
        QCOMPARE(shop.canvas().marks().sides.size() > 0, true);
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(shop.messages,
                 (QStringList{str("Corners changed: 1."), str("Corners changed: 1.")}));
        QCOMPARE(frameOf(shop, 0), str("10.00,7.00 60.00,43.00"));
        QCOMPARE(shop.canvas().marks().sides.size(), std::size_t(1));
        shop.click({10, 25});
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages.size(), 3);
        QCOMPARE(frameOf(shop, 0), str("10.00,7.00 60.00,43.00"));

        // Undo takes back the side, which came last, and not the corner that waits.
        shop.click({40, 10});
        shop.click({60, 22}); // is sent
        shop.click({130, 40});
        shop.click({160, 25}); // waits, unless the host was quick
        shop.click({130, 10}); // a first side
        action(shop.window, "Undo")->trigger();
        shop.go({85, 60});
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(shop.messages.size(), 5);
        QCOMPARE(shop.canvas().marks().sides.size(), std::size_t(0));
        QCOMPARE(frameOf(shop, 1), str("110.00,10.00 160.00,43.00"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return segmentsOf(shop, 1) == 4; }));
    }

    // A click that waits is carried out whatever is clicked after it, also if that cuts nothing.
    void everyClickCuts() {
        Workshop shop(2);
        action(shop.window, "T-Bones...")->trigger();
        Below{shop}.number().setText(str("3"));
        const auto revision = shop.project().view()->revision;
        shop.click({30, 40});
        shop.click({60, 25}); // is sent
        shop.click({30, 10});
        shop.click({10, 25}); // waits
        shop.click({130, 40});
        shop.click({130, 10}); // makes no corner with it
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, revision + 2);
        QCOMPARE(frameOf(shop, 1), str("110.00,10.00 160.00,40.00"));
    }

    // If the first side has gone meanwhile, the window says so.
    void saysThatTheSideIsGone() {
        Workshop shop(1);
        action(shop.window, "T-Bones...")->trigger();
        Below{shop}.number().setText(str("3"));
        shop.click({30, 40});
        QCOMPARE(shop.canvas().marks().sides.size(), std::size_t(1));
        QCOMPARE(run(shop.project(), "transform.move",
                     obj({{"objects", "v1"}, {"by", QJsonArray{100, 0}}})),
                 QString());
        QVERIFY(shop.settles());
        shop.go({85, 60});
        QCOMPARE(shop.canvas().marks().sides.size(), std::size_t(0));
        QCOMPARE(shop.messages,
                 QStringList{str("The side that was clicked first has changed. Click it again.")});
    }

    // The corner that is shown is the one that is treated, also deep in a group, and one that
    // another program has changed meanwhile is left alone.
    void cornersOfANestedGroup() {
        Workshop shop(0);
        for (const geom::Vec2 at : {geom::Vec2{200, 200}, {100, 100}, {200, 100}, {100, 200}})
            rectangleAt(shop, at, 100, 100);
        for (const char* objects : {"v3 v1", "v5 v2", "v4 v6"})
            QCOMPARE(run(shop.project(), "arrange.group", obj({{"objects", objects}})), QString());
        QVERIFY(hasObjects(shop, 1));
        action(shop.window, "Bevel Corners...")->trigger();
        Below{shop}.number().setText(str("5"));
        // All four have a corner in the middle. One after another they are cut there.
        for (std::size_t round = 0; round < 4; ++round) {
            const auto old = contoursOf(shop, 0);
            shop.go({150, 350});
            shop.go({200, 200});
            QVERIFY(shop.canvas().piece());
            const geom::Vec2 cut = shop.canvas().piece()->segments()[0].pointAt(0.5);
            shop.click({200, 200});
            QVERIFY(shop.settles());
            QVERIFY(shop.settles());
            const auto& now = contoursOf(shop, 0);
            int changed = 0;
            for (std::size_t i = 0; i < 4; ++i) {
                if (now[i] == old[i])
                    continue;
                ++changed;
                const geom::ContourPlace place = geom::nearestPlace(now[i], cut);
                QVERIFY(geom::distance(now[i].segments()[place.segment].pointAt(place.t), cut) <
                        1e-6);
            }
            QCOMPARE(changed, 1);
        }
        QCOMPARE(shop.messages.size(), 4);

        // A child gets more segments before the window can know. The numbers have moved on.
        shop.messages.clear();
        shop.go({350, 350});
        shop.go({300, 300});
        QVERIFY(shop.canvas().piece());
        const std::size_t old = segmentsOf(shop, 0);
        QVERIFY(shop.isDoneUnseen(
            "corner.chamfer",
            obj({{"objects", "v7"}, {"distance", 7}, {"at", QJsonArray{QJsonArray{200, 100}}}})));
        shop.click({300, 300});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QVERIFY(!shop.messages.contains(str("Corners changed: 1.")));
        QCOMPARE(segmentsOf(shop, 0), old + 2);
    }

    // The first corner is refused, as another program was quicker. The one that waits and the
    // side after it are of another object, and stay what they are.
    void sidesAfterARefusal() {
        Workshop shop(2);
        action(shop.window, "T-Bones...")->trigger();
        Below{shop}.number().setText(str("3"));
        shop.click({30, 40});
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", "v1"}, {"by", QJsonArray{0, 100}}})));
        shop.click({60, 25}); // is refused
        shop.click({130, 40});
        shop.click({160, 25}); // waits
        shop.click({130, 10}); // a first side
        for (int i = 0; i < 4; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(shop.messages.count(str("Corners changed: 1.")), 1);
        QCOMPARE(frameOf(shop, 0), str("10.00,110.00 60.00,140.00"));
        QCOMPARE(frameOf(shop, 1), str("110.00,10.00 160.00,43.00"));
        QCOMPARE(shop.canvas().marks().sides.size(), std::size_t(1));
        shop.click({110, 25});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 1), str("110.00,7.00 160.00,43.00"));
    }

    // While a corner waits and a side is held: Escape gives up the side, the corner is still cut,
    // and leaving the strip gives up both.
    void escapeWhileACornerWaits() {
        for (const int times : {1, 2}) {
            Workshop shop(2);
            action(shop.window, "T-Bones...")->trigger();
            Below{shop}.number().setText(str("3"));
            shop.click({30, 40});
            shop.click({60, 25}); // is sent
            shop.click({130, 40});
            shop.click({160, 25}); // waits
            shop.click({130, 10}); // a first side
            for (int i = 0; i < times; ++i)
                QTest::keyClick(&Below{shop}.number(), Qt::Key_Escape);
            shop.go({85, 60});
            for (int i = 0; i < 4; ++i)
                QVERIFY(shop.settles());
            QCOMPARE(frameOf(shop, 0), str("10.00,10.00 60.00,43.00"));
            QCOMPARE(frameOf(shop, 1), times == 1 ? str("110.00,10.00 160.00,43.00")
                                                  : str("110.00,10.00 160.00,40.00"));
            QCOMPARE(shop.canvas().marks().sides.size(), std::size_t(0));
            QCOMPARE(Below{shop}.path() == nullptr, times == 2);
        }
    }

    // A side is clicked while Undo or Redo of its object is on its way.
    void sideDuringUndo() {
        Workshop shop(1);
        action(shop.window, "T-Bones...")->trigger();
        Below{shop}.number().setText(str("3"));
        shop.click({30, 40});
        shop.click({60, 25});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        for (const char* what : {"Undo", "Redo", "Undo"}) {
            shop.messages.clear();
            action(shop.window, what)->trigger();
            shop.click({30, 10});
            for (int i = 0; i < 3; ++i)
                QVERIFY(shop.settles());
            QCOMPARE(shop.messages, QStringList());
            QCOMPARE(shop.canvas().marks().sides.size(), std::size_t(1));
            // The mark is that of the outline as it is now.
            QVERIFY(std::abs(shop.canvas().marks().sides[0].length() - 50.0) < 1e-6);
            action(shop.window, "Undo")->trigger(); // only the side
            shop.go({85, 60});
            QVERIFY(shop.settles());
            QCOMPARE(shop.canvas().marks().sides.size(), std::size_t(0));
        }
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 60.00,40.00"));
        // And both, with a corner that comes of them.
        action(shop.window, "Redo")->trigger();
        shop.click({30, 10});
        shop.click({10, 25});
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("10.00,7.00 60.00,43.00"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return frameOf(shop, 0) == str("10.00,10.00 60.00,43.00"); }));
    }

    // An outline that crosses itself so that neither side is the inside.
    void dogbonesOfABowTie() {
        Workshop shop(0);
        QCOMPARE(run(shop.project(), "draw.polyline",
                     obj({{"on", "l1"},
                          {"points", QJsonArray{QJsonArray{100, 100}, QJsonArray{200, 200},
                                                QJsonArray{200, 100}, QJsonArray{100, 200}}},
                          {"closed", true}})),
                 QString());
        QVERIFY(hasObjects(shop, 1));
        action(shop.window, "Dogbones...")->trigger();
        Below{shop}.number().setText(str("3"));
        shop.go({150, 350});
        shop.go({200, 200});
        const bool isShown = shop.canvas().piece().has_value();
        shop.click({200, 200});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(segmentsOf(shop, 0) > 4, isShown);
    }

    // The button does what it did before there were clicks: all corners of what is selected.
    void clicksLeaveTheButtonAlone_data() { cutsOnlyWhatIsShown_data(); }
    void clicksLeaveTheButtonAlone() {
        QFETCH(QString, title);
        QFETCH(bool, isBySides);
        Workshop shop(3);
        shop.click({10, 25});
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        action(shop.window, qPrintable(title))->trigger();
        const Below panel{shop};
        panel.number().setText(str("3"));
        if (auto* side = panel.path()->findChild<QComboBox*>(str("side")))
            side->setCurrentIndex(side->findData(str("inside")));
        const auto others = contoursOf(shop, 1);
        if (isBySides)
            shop.click({130, 40}); // a side that is held means nothing to the button
        const auto revision = shop.project().view()->revision;
        panel.apply().click();
        QVERIFY(!panel.path());
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, revision + 1);
        QCOMPARE(shop.messages, QStringList{str("Corners changed: 4.")});
        QCOMPARE(contoursOf(shop, 1), others);
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        QVERIFY(shop.canvas().marks().sides.empty() && !shop.canvas().piece());
        // And a click is only a click again.
        shop.click({110, 25});
        QCOMPARE(shop.selected(), QStringList{str("v2")});
    }

    // Neither a frame, nor Shift, nor a hidden or locked layer has to do with corners.
    void cornersAndOtherClicks() {
        Workshop shop(2);
        action(shop.window, "Round Corners...")->trigger();
        Below{shop}.number().setText(str("3"));
        const auto revision = shop.project().view()->revision;
        shop.click({60, 40}, Qt::ShiftModifier);
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        shop.press({5, 60});
        for (const geom::Vec2 p : {geom::Vec2{60, 40}, geom::Vec2{110, 10}, geom::Vec2{165, 5}})
            shop.go(p);
        shop.release({165, 5});
        QCOMPARE(shop.selected(), (QStringList{str("v1"), str("v2")}));
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, revision);
        const auto finds = [&](const char* command, const char* what, bool value) {
            const auto before = shop.project().view()->revision;
            shop.agent->command(command, obj({{"id", "l1"}, {what, value}}));
            if (!until([&] { return shop.project().view()->revision > before; }))
                qFatal("not done");
            shop.go({85, 60});
            shop.go({60, 40});
            return shop.canvas().piece() && shop.canvas().marks().corner;
        };
        QVERIFY(!finds("layer.lock", "locked", true));
        shop.click({60, 40});
        QVERIFY(finds("layer.lock", "locked", false));
        QVERIFY(!finds("layer.show", "visible", false));
        shop.click({60, 40});
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, revision + 3);
    }

    // The corner is found from the same distance on the screen, however far in or out.
    void cornersAtAnyScale() {
        Workshop shop(0);
        rectangleAt(shop, {300, 200}, 100, 50); // its corner is in the middle and stays there
        action(shop.window, "Round Corners...")->trigger();
        Below{shop}.number().setText(str("0.01"));
        for (const double factor : {1.0, 0.25, 8.0, 10.0, 25.0}) {
            shop.canvas().zoomBy(factor);
            const QPoint corner = shop.at({300, 200});
            for (const int away : {0, 3, 9}) {
                QTest::mouseMove(&shop.canvas(), corner - QPoint(200, 100));
                QTest::mouseMove(&shop.canvas(), corner - QPoint(away, 0));
                QCOMPARE(shop.canvas().piece().has_value(), away < 5);
            }
        }
        const auto old = contoursOf(shop, 0);
        shop.click({300, 200});
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{str("Corners changed: 1.")});
        QCOMPARE(segmentsOf(shop, 0), std::size_t(5));
    }

    // An object that was just moved can be cut at once, where it is to be seen.
    void cornersOfWhatWasMoved() {
        Workshop shop(1);
        shop.click({10, 25});
        action(shop.window, "T-Bones...")->trigger();
        Below{shop}.number().setText(str("3"));
        shop.key(Qt::Key_Right, Qt::ShiftModifier);
        QVERIFY(shop.settles());
        const double by = contoursOf(shop, 0)[0].bounds().min.x - 10.0;
        QVERIFY(by > 0.0);
        // Once more, and the two clicks before the host has answered.
        shop.key(Qt::Key_Right, Qt::ShiftModifier);
        shop.click({35 + 2 * by, 40});
        shop.click({60 + 2 * by, 25});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{str("Corners changed: 1.")});
        QCOMPARE(contoursOf(shop, 0)[0].bounds().min.x, 10.0 + 2 * by);
        QVERIFY(std::abs(contoursOf(shop, 0)[0].bounds().max.y - 43.0) < 1e-6);

        // A side is let go of when its object is moved, and nothing is cut with it.
        shop.click({20 + 2 * by, 40});
        QCOMPARE(shop.canvas().marks().sides.size(), std::size_t(1));
        const std::size_t old = segmentsOf(shop, 0);
        shop.key(Qt::Key_Right, Qt::ShiftModifier);
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        shop.click({10 + 3 * by, 25});
        QVERIFY(shop.settles());
        QCOMPARE(shop.canvas().marks().sides.size(), std::size_t(1));
        QCOMPARE(segmentsOf(shop, 0), old);
    }

    // To the person a click is what was done last, also while it waits or only keeps a side.
    void undoTakesBackACornerClick() {
        Workshop shop(1);
        action(shop.window, "Round Corners...")->trigger();
        Below{shop}.number().setText(str("3"));
        const double corner = 6.0 - 1.5 * std::numbers::pi; // what one takes away
        shop.click({60, 40});
        shop.click({10, 10}); // waits
        action(shop.window, "Undo")->trigger();
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QVERIFY(std::abs(lengthOf(shop) - (160.0 - corner)) < 1e-9);

        // As it is an edit, there is nothing to redo after it.
        shop.messages.clear();
        action(shop.window, "Undo")->trigger();
        shop.click({10, 10});
        action(shop.window, "Redo")->trigger();
        QCOMPARE(shop.messages, QStringList{str("Nothing to redo.")});
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QVERIFY(std::abs(lengthOf(shop) - (160.0 - corner)) < 1e-9);

        action(shop.window, "T-Bones...")->trigger();
        const auto held = [&] { return shop.canvas().marks().sides.size(); };
        const auto revision = shop.project().view()->revision;
        shop.click({40, 40});
        shop.go({85, 60});
        QCOMPARE(held(), std::size_t(1));
        action(shop.window, "Undo")->trigger();
        QCOMPARE(held(), std::size_t(0));
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, revision);
        // The click on a side is no edit, so Redo still has something.
        shop.messages.clear();
        action(shop.window, "Undo")->trigger();
        shop.click({40, 40});
        action(shop.window, "Redo")->trigger();
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QVERIFY(!shop.messages.contains(str("Nothing to redo.")));
        QCOMPARE(shop.project().view()->revision, revision + 2);
    }

    // Whoever goes on meanwhile keeps what they selected.
    void selectsOthersMeanwhile() {
        Workshop shop(2);
        shop.click({10, 25});
        action(shop.window, "Break Apart into Lines and Curves")->trigger();
        shop.click({110, 25});
        QVERIFY(shop.settles());
        QVERIFY(until([&] { return shop.messages.size() == 1; }));
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(5));
        QCOMPARE(shop.selected(), QStringList{str("v2")});
    }

    void saysWhatIsLeft() {
        Workshop shop(0);
        line(shop, {100, 100}, {150, 100});
        line(shop, {150, 100}, {150, 150});
        line(shop, {150, 100}, {200, 100});
        line(shop, {300, 100}, {350, 100});
        line(shop, {350, 100}, {400, 100});
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Join > By Coincident Nodes...")->trigger();
        const Below panel{shop};
        QVERIFY(panel.says("Pairs of ends joined: 1. Outlines that are open: 4."));
        panel.apply().click();
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages,
                 QStringList{str("Pairs of ends joined: 1. Outlines that are open: 4. "
                                 "Places left alone, as more than two ends meet: 1.")});
    }

    // A move that has not ended counts as well.
    void checksWhatIsMoving() {
        Workshop shop(1);
        action(shop.window, "Select All")->trigger();
        QTest::keyPress(&shop.canvas(), Qt::Key_Up);
        action(shop.window, "Check Sheet")->trigger();
        QTest::keyRelease(&shop.canvas(), Qt::Key_Up);
        const Below panel{shop};
        QVERIFY(panel.finds("Nothing was found that would go wrong."));
        QVERIFY(shop.settles());
        QVERIFY(isAt(shop.project().view(), "v1", {10, 11}));
        QVERIFY(panel.part<QLabel>("old").isHidden());
    }

    void simplifies() {
        Workshop shop(0);
        QCOMPARE(run(shop.project(), "draw.polyline",
                     obj({{"on", layerIds(shop)[0]},
                          {"points", QJsonArray{QJsonArray{0, 0}, QJsonArray{50, 0.05},
                                                QJsonArray{100, 0}, QJsonArray{100, 50}}}})),
                 QString());
        QVERIFY(until([&] { return objectsIn(shop.project()) == 1; }));
        action(shop.window, "Select All")->trigger();
        const Below panel{shop};
        for (const char* title : {"Fit Arcs...", "Simplify..."}) {
            action(shop.window, title)->trigger();
            panel.number().setText(str("0"));
            QCOMPARE(panel.part<QLabel>("result").text(), str("This needs a number above 0."));
            panel.number().setText(numberText(0.1));
            QVERIFY(panel.says("Lines and curves: 3 before, 2 after."));
        }
        panel.apply().click();
        QVERIFY(shop.settles());
        QCOMPARE(
            shop.project().view()->sheets[0].layers[0].drawables[0]->contours[0].segments().size(),
            std::size_t(2));
    }

    // Someone else moves a line while the person presses the button.
    void refusesToJoinWhatMoved() {
        Workshop shop(0);
        line(shop, {100, 100}, {150, 100});
        line(shop, {150, 100}, {150, 150});
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Join > By Coincident Nodes...")->trigger();
        const Below panel{shop};
        QVERIFY(panel.says("Pairs of ends joined: 1. Outlines that are open: 1."));
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", "v1"}, {"by", QJsonArray{0, 0.001}}})));
        panel.apply().click();
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY2(shop.messages[0].startsWith(u"Another program changed this meanwhile") &&
                     shop.messages[0].endsWith(u"Nothing was joined."),
                 qPrintable(shop.messages[0]));
        QCOMPARE(objectsIn(shop.project()), std::size_t(2));
    }

    void checksTheSheet() {
        Workshop shop(1);
        QCOMPARE(run(shop.project(), "draw.rectangle", rectangle()), QString());
        line(shop, {300, 200}, {350, 200});
        line(shop, {580, 50}, {620, 50});
        QVERIFY(!shop.window.findChild<CheckPanel*>());
        action(shop.window, "Check Sheet")->trigger();
        const Below panel{shop};
        QVERIFY(panel.finds("Found: 4. Click to select, double-click to look closer."));
        const auto& list = panel.findings();
        QStringList kinds;
        for (int i = 0; i < list.topLevelItemCount(); ++i)
            kinds << list.topLevelItem(i)->text(0);
        QCOMPARE(kinds, (QStringList{str("Outside the sheet (1)"), str("Drawn twice (1)"),
                                     str("Open outlines (2)")}));
        QCOMPARE(list.topLevelItem(0)->child(0)->text(1), str("20 mm over the edge"));
        QCOMPARE(list.topLevelItem(2)->child(1)->text(1), str("40 mm apart"));

        // One finding, then all of a kind.
        list.topLevelItem(1)->child(0)->setSelected(true);
        QCOMPARE(shop.selected(), (QStringList{str("v1"), str("v2")}));
        QCOMPARE(shop.canvas().places().size(), std::size_t(1));
        panel.findings().clearSelection();
        list.topLevelItem(2)->setSelected(true);
        QCOMPARE(shop.selected(), (QStringList{str("v3"), str("v4")}));
        QCOMPARE(shop.canvas().places().size(), std::size_t(2));
        const double scale = shop.canvas().camera().scale();
        emit panel.findings().itemDoubleClicked(list.topLevelItem(2)->child(0), 0);
        QVERIFY(shop.canvas().camera().scale() > 5.0 * scale);
        // The next one is outside of what is shown now.
        const auto isShown = [&](geom::Vec2 place) {
            return shop.canvas().rect().contains(shop.canvas().camera().toCanvas(place).toPoint());
        };
        QVERIFY(!isShown({620, 50}));
        panel.findings().clearSelection();
        list.topLevelItem(0)->child(0)->setSelected(true);
        QCOMPARE(shop.canvas().places().size(), std::size_t(1));
        QVERIFY(isShown(shop.canvas().places()[0]));
        panel.findings().clearSelection();
        list.topLevelItem(2)->setSelected(true);

        // It is about the project as it was.
        QVERIFY(panel.part<QLabel>("old").isHidden());
        shop.canvas().removeSelected();
        QVERIFY(shop.settles());
        QVERIFY(!panel.part<QLabel>("old").isHidden());
        QVERIFY(press(shop.window.findChild<CheckPanel*>(), "Check Again"));
        QVERIFY(shop.canvas().places().empty());
        QVERIFY(panel.finds("Found: 1. Click to select, double-click to look closer."));
        QVERIFY(panel.part<QLabel>("old").isHidden());
        QVERIFY(list.topLevelItem(0)->isExpanded());

        // With the tool beside it.
        list.topLevelItem(0)->child(0)->setSelected(true);
        action(shop.window, "Remove Doubled...")->trigger();
        QVERIFY(panel.says("Outlines removed: 1. Less to cut: 160 mm."));
        panel.apply().click();
        QVERIFY(shop.settles());
        QVERIFY(press(shop.window.findChild<CheckPanel*>(), "Check Again"));
        QVERIFY(panel.finds("Nothing was found that would go wrong."));
        QVERIFY(press(shop.window.findChild<CheckPanel*>(), "Close"));
        QVERIFY(until([&] { return !shop.window.findChild<CheckPanel*>(); }));
    }

    void panelsAndKeys() {
        Workshop shop(1);
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Check Sheet")->trigger();
        const Below panel{shop};
        QVERIFY(panel.finds("Nothing was found that would go wrong."));
        action(shop.window, "Remove Doubled...")->trigger();
        QVERIFY(press(shop.window.findChild<PathPanel*>(), "Cancel"));
        QVERIFY(shop.canvas().hasFocus());
        QTest::keyClick(&panel.findings(), Qt::Key_Escape);
        QVERIFY(until([&] { return !shop.window.findChild<CheckPanel*>(); }));

        // Nothing of what is selected can be changed.
        QVERIFY(doneAt(shop.agent->command("layer.lock", obj({{"id", "l1"}}))) > 0);
        QVERIFY(shop.settles());
        QVERIFY(until([&] { return !shop.window.findChild<PathPanel*>(); }));
        QVERIFY(action(shop.window, "Join > By Coincident Nodes...")->isEnabled());
        action(shop.window, "Join > By Coincident Nodes...")->trigger();
        QVERIFY(!shop.window.findChild<PathPanel*>());
        QCOMPARE(shop.messages.size(), 1);
    }

    // The answer to an earlier look is there when the next is asked for.
    void lateCheck() {
        Workshop shop(0);
        line(shop, {300, 200}, {350, 200});
        line(shop, {700, 200}, {750, 200});
        action(shop.window, "Check Sheet")->trigger();
        const Below panel{shop};
        QVERIFY(panel.finds("Found: 3. Click to select, double-click to look closer."));
        QVERIFY(press(shop.window.findChild<CheckPanel*>(), "Check Again"));
        QCoreApplication::processEvents();
        QTest::qSleep(300);
        QVERIFY(press(shop.window.findChild<CheckPanel*>(), "Check Again"));
        QVERIFY(shop.settles());
        QVERIFY(panel.finds("Found: 3. Click to select, double-click to look closer."));
        QCOMPARE(panel.findings().topLevelItemCount(), 2);
        QVERIFY(panel.findings().isEnabled());
        QCOMPARE(panel.findings().topLevelItem(0)->child(0)->text(1), str("all of it"));
        panel.findings().topLevelItem(0)->child(0)->setSelected(true);
        QCOMPARE(shop.canvas().places().size(), std::size_t(1));
        QVERIFY(press(shop.window.findChild<CheckPanel*>(), "Close"));
        QVERIFY(shop.canvas().places().empty());
    }

    void panelsFitSmallScreens() {
        const auto client = ready(ProjectPath::untitled(), Mode::New);
        for (const auto tools : {pathTools(), shapeTools(), transformTools(), arrangeTools()})
            for (const PathTool& tool : tools) {
                const PathPanel panel(*client, tool);
                const int width = panel.minimumSizeHint().width();
                QVERIFY2(width > 0 && width <= 1000,
                         qPrintable(str("%1: %2").arg(QLatin1String(tool.title)).arg(width)));
            }
    }

    void previewRefused() {
        const auto client = ready(ProjectPath::untitled(), Mode::New);
        PathPanel panel(*client, pathTools()[0]);
        const auto* result = panel.findChild<QLabel*>(str("result"));
        const auto* apply = panel.findChild<QPushButton*>(str("apply"));
        panel.take({str("v99")});
        QCOMPARE(result->text(), str("Looking..."));
        QVERIFY(apply->isEnabled());
        QVERIFY(until([&] { return result->text() != str("Looking..."); }));
        QVERIFY2(result->text().contains(u"v99"), qPrintable(result->text()));
        QVERIFY(!apply->isEnabled());
    }

    void checkRefused() {
        const auto client = ready(ProjectPath::untitled(), Mode::New);
        CheckPanel panel(*client);
        const auto* found = panel.findChild<QLabel*>(str("found"));
        panel.check(str("s99"));
        QCOMPARE(found->text(), str("Checking..."));
        QVERIFY(until([&] { return found->text() != str("Checking..."); }));
        QVERIFY2(found->text().contains(u"s99"), qPrintable(found->text()));
        QVERIFY(!panel.findChild<QTreeWidget*>()->isEnabled());
    }

    // More than is looked at and listed. Whoever closes the panel does not wait for it.
    void looksAtVeryMany() {
        QList<std::pair<QByteArray, QLineF>> lines;
        for (int i = 0; i < 3300; ++i) // every box meets every other
            lines.append({"L", QLineF(10, 10 + 0.012 * i, 590, 350 + 0.012 * i)});
        write("long.dxf", dxf(4, lines));
        Workshop shop(0);
        QCOMPARE(run(shop.project(), "project.import",
                     obj({{"sheet", "s1"}, {"file", file("long.dxf")}})),
                 QString());
        QVERIFY(shop.settles());

        QElapsedTimer time;
        time.start();
        action(shop.window, "Check Sheet")->trigger();
        const Below panel{shop};
        QVERIFY(panel.finds("Found: 3300. Click to select, double-click to look closer. There was "
                            "too much to look at everything."));
        const qint64 check = time.elapsed();
        const auto& open = *panel.findings().topLevelItem(0);
        QCOMPARE(open.childCount(), 1025);
        QCOMPARE(open.child(1024)->text(0), str("And 2276 more"));
        QVERIFY(press(shop.window.findChild<CheckPanel*>(), "Check Again"));
        QTest::qWait(20); // It is on its way.
        time.start();
        QVERIFY(press(shop.window.findChild<CheckPanel*>(), "Close"));
        QVERIFY(shop.settles());
        QVERIFY2(time.elapsed() < check / 2,
                 qPrintable(str("%1 of %2 ms").arg(time.elapsed()).arg(check)));

        action(shop.window, "Select All")->trigger();
        time.start();
        action(shop.window, "Remove Doubled...")->trigger();
        QVERIFY(until([&] { return panel.part<QLabel>("result").text() != str("Looking..."); }));
        const qint64 preview = time.elapsed();
        QVERIFY(press(shop.window.findChild<PathPanel*>(), "Cancel"));
        QVERIFY(until([&] { return !shop.window.findChild<PathPanel*>(); }));
        action(shop.window, "Remove Doubled...")->trigger();
        QTest::qWait(200);
        time.start();
        QVERIFY(press(shop.window.findChild<PathPanel*>(), "Cancel"));
        QVERIFY(shop.settles());
        QVERIFY2(time.elapsed() < preview / 2,
                 qPrintable(str("%1 of %2 ms").arg(time.elapsed()).arg(preview)));
    }

    // The list goes with its sheet, and both panels with the project.
    void panelsGo() {
        Workshop shop(1);
        QCOMPARE(run(shop.project(), "sheet.add", obj({{"name", "Other"}})), QString());
        line(shop, {300, 200}, {350, 200});
        QVERIFY(until([&] { return shop.project().view()->sheets.size() == 2; }));
        action(shop.window, "Check Sheet")->trigger();
        const Below panel{shop};
        QVERIFY(panel.finds("Found: 1. Click to select, double-click to look closer."));
        const Lists lists{shop};
        lists.choose("sheets", 1);
        QVERIFY(until([&] { return !shop.window.findChild<CheckPanel*>(); }));
        // Only the sheet that is shown.
        action(shop.window, "Check Sheet")->trigger();
        QVERIFY(panel.finds("Nothing was found that would go wrong."));

        lists.choose("sheets", 0);
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Check Sheet")->trigger();
        action(shop.window, "Join > By Coincident Nodes...")->trigger();
        QVERIFY(shop.window.findChild<CheckPanel*>() && shop.window.findChild<PathPanel*>());
        killHost(shop.window.project(0));
        QVERIFY(until([&] { return shop.project().state() == State::Ended; }));
        QVERIFY(until([&] {
            return !shop.window.findChild<CheckPanel*>() && !shop.window.findChild<PathPanel*>();
        }));
        QVERIFY(!action(shop.window, "Check Sheet")->isEnabled());
    }

    // ---- Drawing

    // From the corner of one rectangle at (60, 40) to one of the other, to which it snaps.
    void drawsByMouse_data() {
        QTest::addColumn<QString>("tool");
        QTest::addColumn<double>("y");
        QTest::addColumn<QString>("frame");
        const auto row = [](const char* tool, double y, const char* frame) {
            QTest::newRow(tool) << str(tool) << y << str(frame);
        };
        row("Rectangle", 10, "60.00,10.00 110.00,40.00");
        row("Circle", 40, "10.00,-10.00 110.00,90.00");
        row("Ellipse", 10, "10.00,10.00 110.00,70.00");
        row("Polygon", 40, "16.70,-10.00 103.30,90.00");
        row("Star", 40, "12.45,-0.45 107.55,90.00");
        row("Line", 10, "60.00,10.00 110.00,40.00");
        row("Curve", 10, "60.00,10.00 110.00,40.00");
    }
    void drawsByMouse() {
        QFETCH(QString, tool);
        QFETCH(double, y);
        QFETCH(QString, frame);
        Workshop shop(2);
        QVERIFY(shop.settles());
        const auto before = shop.project().view()->revision;
        action(shop.window, tool.toLatin1())->trigger();
        const Strip strip{shop};
        QVERIFY(strip.panel());
        QVERIFY(shop.canvas().hasFocus());
        QVERIFY(action(shop.window, tool.toLatin1())->isChecked());
        if (shop.canvas().drawing()->tool().hasPoints()) {
            shop.click({60, 40});
            shop.click({110, y});
            shop.key(Qt::Key_Return);
        } else {
            shop.press({60, 40});
            shop.go({80, 30});
            shop.go({110, y});
            shop.release({110, y});
        }
        isDrawn(shop, before, frame);
        // The tool stays in the hand.
        QVERIFY(strip.panel());
        QVERIFY(shop.canvas().drawing());
    }

    void drawsByNumbers_data() {
        QTest::addColumn<QString>("tool");
        QTest::addColumn<QString>("numbers");
        QTest::addColumn<QString>("last");
        QTest::addColumn<QString>("frame");
        const auto row = [](const char* tool, const char* numbers, const char* last,
                            const char* frame) {
            QTest::newRow(tool) << str(tool) << str(numbers) << str(last) << str(frame);
        };
        row("Rectangle", "x 200.5 y 100 width 60.25 height 30 radius 5", "radius",
            "200.50,100.00 260.75,130.00");
        row("Circle", "x 200 y 100 diameter 35.5", "diameter", "182.25,82.25 217.75,117.75");
        row("Arc", "x 200 y 100 end-x 260 end-y 100 radius 30", "radius",
            "200.00,70.00 260.00,100.00");
        row("Ellipse", "x 200 y 100 width 60 height 10", "height", "170.00,95.00 230.00,105.00");
        row("Polygon", "x 200 y 100 radius 50 vertices 4 angle 0", "angle",
            "150.00,50.00 250.00,150.00");
        row("Star", "x 200 y 100 radius 50 inner 50 tips 4 angle 0", "angle",
            "150.00,50.00 250.00,150.00");
    }
    void drawsByNumbers() {
        QFETCH(QString, tool);
        QFETCH(QString, numbers);
        QFETCH(QString, last);
        QFETCH(QString, frame);
        Workshop shop(2);
        QVERIFY(shop.settles());
        const auto before = shop.project().view()->revision;
        action(shop.window, tool.toLatin1())->trigger();
        const Strip strip{shop};
        strip.type(numbers);
        QVERIFY(strip.button("finish").isEnabled());
        QVERIFY(shop.canvas().drawing()->outline());
        strip.enter(last.toLatin1());
        isDrawn(shop, before, frame);
        // Return again makes no second one on top of it.
        QVERIFY(!strip.button("finish").isEnabled());
        strip.enter(last.toLatin1());
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(3));
        // Only a number has to change, and the button is as good.
        strip.type(str("x 300"));
        strip.button("finish").click();
        QVERIFY(hasObjects(shop, 4));
    }

    void linesByNumbers() {
        Workshop shop(2);
        QVERIFY(shop.settles());
        const auto before = shop.project().view()->revision;
        action(shop.window, "Line")->trigger();
        const Strip strip{shop};
        QVERIFY(!strip.number("length").isEnabled() && !strip.button("finish").isEnabled());
        strip.type(str("x 200 y 100"));
        strip.enter("y");
        QVERIFY(strip.number("length").isEnabled());
        strip.type(str("length 50.5 angle 0"));
        QCOMPARE(strip.number("x").text(), numberText(250.5));
        strip.enter("angle");
        strip.type(str("length 30 angle 90"));
        strip.button("point").click();
        QCOMPARE(shop.project().view()->revision, before);
        // Nothing is typed, so now it means the whole.
        strip.enter("angle");
        isDrawn(shop, before, str("200.00,100.00 250.50,130.00"));
        QCOMPARE(contoursOf(shop, 2)[0].segments().size(), std::size_t(2));

        // By hand and by numbers in turn, and closed with a click.
        action(shop.window, "Curve")->trigger();
        shop.click({60, 40});
        strip.type(str("length 100 angle 90"));
        strip.enter("angle");
        shop.click({110, 40});
        shop.click({60, 40});
        QVERIFY(hasObjects(shop, 4));
        QCOMPARE(frameOf(shop, 3), str("60.00,40.00 110.00,140.00"));
        QVERIFY(contoursOf(shop, 3)[0].closed());
    }

    void drawsArcs() {
        Workshop shop(2);
        QVERIFY(shop.settles());
        auto before = shop.project().view()->revision;
        action(shop.window, "Arc")->trigger();
        const Strip strip{shop};
        QVERIFY(strip.panel());
        // Between two corners, to which it snaps, and through a place in the open.
        shop.click({60, 40});
        shop.click({110, 40});
        shop.go({85, 90});
        shop.key(Qt::Key_5); // begins the radius
        QCOMPARE(strip.number("radius").text(), str("5"));
        QVERIFY(!strip.button("finish").isEnabled());
        strip.type(str("radius 25"));
        shop.click({85, 60});
        isDrawn(shop, before, str("60.00,40.00 110.00,65.00"));
        const geom::Contour made = contoursOf(shop, 2)[0];
        QCOMPARE(made.segments()[0].kind(), geom::Segment::Kind::Arc);
        QVERIFY(geom::distance(made.start(), {60, 40}) < 1e-9);
        QVERIFY(geom::distance(made.end(), {110, 40}) < 1e-9);
        // One step.
        action(shop.window, "Undo")->trigger();
        QVERIFY(hasObjects(shop, 2));

        // Dragged from end to end, and Undo takes back the end only.
        QVERIFY(shop.settles());
        shop.press({60, 40});
        shop.go({80, 30});
        shop.go({110, 40});
        shop.release({110, 40});
        shop.go({85, 60});
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.canvas().drawing()->isBegun());
        before = shop.project().view()->revision;
        strip.type(str("end-x 60 end-y 90 radius 25"));
        strip.enter("radius");
        isDrawn(shop, before, str("60.00,40.00 85.00,90.00"));
    }

    // ---- Texts

    void writesText() {
        QSettings().remove(str("draw"));
        Workshop shop(2);
        shop.canvas().setSnapping(false);
        QVERIFY(shop.settles());
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        // The keyboard is where the text is.
        QCOMPARE(QApplication::focusWidget(), &writing.text());
        QVERIFY(!writing.strip.button("finish").isEnabled());
        writing.write("Ab");
        QTest::keyClick(&writing.text(), Qt::Key_Return);
        writing.write("c d");
        QCOMPARE(shop.canvas().drawing()->lettering().text, str("Ab\nc d"));
        writing.strip.type(str("size 40 letter-spacing 10 line-spacing 150"));
        writing.choose("align", 1);
        QVERIFY(writing.hasLetters());
        QVERIFY(writing.strip.button("finish").isEnabled());
        shop.go({300, 200});
        const auto shown = *shop.canvas().drawing()->letters();
        const auto before = shop.project().view()->revision;
        shop.click({300, 200});
        QVERIFY(hasObjects(shop, 3));
        QCOMPARE(shop.project().view()->revision, before + 1);
        // What was in sight is what there is.
        const auto made = contoursOf(shop, 2);
        QCOMPARE(made.size(), shown.letters->contours.size());
        geom::Bounds all;
        for (const geom::Contour& one : made)
            all.include(one.bounds());
        QVERIFY(geom::distance(all.min, shown.letters->bounds.min + shown.at) < 1e-6);
        QVERIFY(geom::distance(all.max, shown.letters->bounds.max + shown.at) < 1e-6);
        const QJsonObject shape = writing.shape(2);
        QCOMPARE(shape[str("text")].toString(), str("Ab\nc d"));
        QCOMPARE(shape[str("family")].toString(), writing.family());
        QCOMPARE(shape[str("em")].toDouble(), 40.0);
        QCOMPARE(shape[str("align")].toString(), str("center"));
        QCOMPARE(shape[str("letter_spacing")].toDouble(), 0.1);
        QCOMPARE(shape[str("line_spacing")].toDouble(), 1.5);

        // The next one can be written right away. A second click does not make this one twice.
        QCOMPARE(writing.text().toPlainText(), QString());
        QCOMPARE(QApplication::focusWidget(), &writing.text());
        shop.click({300, 100});
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(3));
        action(shop.window, "Undo")->trigger();
        QVERIFY(hasObjects(shop, 2));
        QCOMPARE(shop.messages, QStringList{});
    }

    void writesTextByNumbers() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.write("H");
        writing.strip.type(str("x 100 y 50"));
        QVERIFY(writing.hasLetters());
        writing.strip.enter("y");
        QVERIFY(hasObjects(shop, 1));
        const QStringList corners = frameOf(shop, 0).split(u' ');
        QCOMPARE(corners[0].split(u',')[1], str("50.00")); // it stands on the line
        QVERIFY(corners[0].split(u',')[0].toDouble() >= 100.0);
        QCOMPARE(shop.messages, QStringList{});
    }

    void remembersHowTextIsWritten() {
        QSettings().remove(str("draw"));
        QString style;
        {
            Workshop shop(0);
            action(shop.window, "Text")->trigger();
            const Writing writing{shop};
            auto& styles = writing.box<QComboBox>("style");
            QVERIFY(styles.count() > 0 && !styles.currentText().isEmpty());
            writing.choose("style", styles.count() - 1);
            style = styles.currentText();
            writing.choose("align", 2);
            writing.write("H");
            // Leaving the tool does not lose what was written.
            action(shop.window, "Select")->trigger();
            action(shop.window, "Text")->trigger();
            QCOMPARE(writing.text().toPlainText(), str("H"));
            QCOMPARE(shop.canvas().drawing()->lettering().text, str("H"));
            // Only what was drawn with is remembered.
            QVERIFY(writing.box<QComboBox>("align").currentIndex() == 0);
            writing.choose("style", writing.box<QComboBox>("style").count() - 1);
            writing.choose("align", 2);
            writing.strip.type(str("size 30"));
            QVERIFY(writing.hasLetters());
            shop.click({300, 200});
            QVERIFY(hasObjects(shop, 1));
            QCOMPARE(writing.shape(0)[str("style")].toString(), style);
        }
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        QCOMPARE(writing.box<QComboBox>("style").currentText(), style);
        QCOMPARE(writing.box<QComboBox>("align").currentIndex(), 2);
        QCOMPARE(writing.strip.number("size").text(), str("30"));
        QCOMPARE(writing.text().toPlainText(), QString());
    }

    void keysInTheText() {
        QSettings().remove(str("draw"));
        Workshop shop(1);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        const auto key = [](Qt::Key which, Qt::KeyboardModifiers with = {}) {
            QTest::keyClick(QApplication::focusWidget(), which, with);
        };
        // Letters are no keys of the window, and Delete is about them.
        writing.write("n");
        key(Qt::Key_Backspace);
        writing.write("vn");
        key(Qt::Key_Home);
        key(Qt::Key_Delete);
        QCOMPARE(writing.text().toPlainText(), str("n"));
        QVERIFY(shop.canvas().drawing());
        // Undo is about the text as long as something is left of it.
        for (int i = 0; i < 10 && writing.text().document()->isUndoAvailable(); ++i)
            key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(writing.text().toPlainText(), QString());
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
        key(Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(hasObjects(shop, 0));
        key(Qt::Key_Escape);
        QVERIFY(until([&] { return !shop.canvas().drawing(); }));
    }

    void saysWhatIsWrongWithTheText() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        const QString hint = writing.strip.hint();
        writing.text().setPlainText(QString(QChar(0xE123)));
        QVERIFY(until([&] { return writing.strip.hint() != hint; }));
        QVERIFY(!writing.strip.button("finish").isEnabled());
        writing.text().setPlainText(str("H"));
        QVERIFY(writing.hasLetters());
        QCOMPARE(writing.strip.hint(), hint);
        writing.text().setPlainText(str("H").repeated(10001));
        QVERIFY(writing.strip.hint().contains(str("10000")));
        QVERIFY(!writing.strip.button("finish").isEnabled());
    }

    void changesTheNumbersOfAShape() {
        Workshop shop(2);
        const ShapeStrip strip{shop};
        action(shop.window, "Change Shape")->trigger();
        QCOMPARE(strip.shows(), str("nothing"));
        QVERIFY(strip.hint().contains(str("Click a shape")));
        QVERIFY(!strip.canApply());
        shop.click({10, 20});
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        QVERIFY(!strip.canApply());
        const auto before = shop.project().view()->revision;
        strip.type("width", "80.5");
        QVERIFY(strip.canApply());
        strip.type("radius", "5");
        QTest::keyClick(&strip.field("radius"), Qt::Key_Return);
        // Its corner stays, and both numbers are one step.
        QVERIFY(strip.brings("10.00,10.00 90.50,40.00"));
        QCOMPARE(shop.project().view()->revision, before + 1);
        QVERIFY(strip.becomes("Rectangle width 80.5 height 30 radius 5"));
        QVERIFY(!strip.canApply());
        QCOMPARE(QApplication::focusWidget(), &strip.field("radius"));
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        // Undo is about the project again, with the keyboard still in the number.
        QTest::keyClick(&strip.field("radius"), Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(strip.brings("10.00,10.00 60.00,40.00"));
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        // The other one has its own.
        strip.type("width", "7");
        shop.click({110, 20});
        QVERIFY(until([&] { return strip.panel()->shape()->id() == str("v2"); }));
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        shop.click({10, 20}, Qt::ShiftModifier);
        QVERIFY(strip.becomes("nothing"));
        QVERIFY(strip.hint().contains(str("one shape")));
        // What was typed about the first one waits for it.
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY(shop.messages.front().contains(str("not applied yet")));
        shop.click({10, 20});
        QVERIFY(strip.becomes("Rectangle width 7 height 30 radius 0"));
        QVERIFY(strip.canApply());
        QCOMPARE(shop.messages.size(), 1);
    }

    // Closing asks about what waits for a shape that is not selected. The window cannot tell a
    // deleted one from one in a group, so it asks about both.
    void closesWithAWaitingNumber_data() {
        QTest::addColumn<bool>("isGone");
        QTest::newRow("there") << false;
        QTest::newRow("gone") << true;
    }
    void closesWithAWaitingNumber() {
        QFETCH(const bool, isGone);
        Workshop shop(2);
        const ShapeStrip strip{shop};
        action(shop.window, "Change Shape")->trigger();
        shop.click({10, 20});
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        strip.type("width", "7");
        shop.click({110, 20});
        QVERIFY(until([&] { return strip.panel()->shape()->id() == str("v2"); }));
        if (isGone)
            QVERIFY(shop.isDoneUnseen("arrange.delete", {{str("objects"), str("v1")}}));
        QVERIFY(shop.settles());
        QVERIFY(
            shop.isDoneUnseen("project.save-as", {{str("path"), m_dir->filePath(str("w.hbl"))}}));
        QVERIFY(shop.settles());
        shop.agent.reset();
        action(shop.window, "Close Project")->trigger();
        QVERIFY(until([&] { return !shop.window.project(0) || question(shop.window); }));
        QVERIFY(shop.window.project(0));
        QPointer<QMessageBox> box = question(shop.window);
        QVERIFY2(box->text().contains(str("typed about a shape")), qPrintable(box->text()));
        QVERIFY(press(box, "Cancel"));
        QVERIFY(until([&] { return !box; }));
        if (isGone)
            action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return objectsIn(shop.project()) == 2; }));
        shop.click({10, 20});
        QVERIFY(
            until([&] { return strip.shows() == str("Rectangle width 7 height 30 radius 0"); }));
    }

    void opensAShapeByDoubleClick() {
        Workshop shop(2);
        const ShapeStrip strip{shop};
        const Nodes hand{shop};
        hand.doubleClick({10, 20});
        shop.release({10, 20});
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        QCOMPARE(QApplication::focusWidget(), &strip.field("width"));
        QCOMPARE(strip.field("width").selectedText(), str("50"));
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 60.00,40.00"));
        // The next one too, and beside them it is no question.
        hand.doubleClick({110, 20});
        shop.release({110, 20});
        QVERIFY(until([&] { return strip.panel()->shape()->id() == str("v2"); }));
        QVERIFY(until([&] { return QApplication::focusWidget() == &strip.field("width"); }));
        QTest::keyClick(&strip.field("width"), Qt::Key_Escape);
        QVERIFY(!strip.panel());
        QCOMPARE(QApplication::focusWidget(), &shop.canvas());
        hand.doubleClick({300, 300});
        shop.release({300, 300});
        QVERIFY(!strip.panel());
        // Other tools have their own use for it.
        shop.click({10, 20});
        action(shop.window, "Transform Tool")->trigger();
        hand.doubleClick({10, 20});
        shop.release({10, 20});
        QVERIFY(!strip.panel());
        shop.key(Qt::Key_Escape);
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Offset...")->trigger();
        const Below below{shop};
        QVERIFY(below.path());
        hand.doubleClick({10, 20});
        shop.release({10, 20});
        QVERIFY(!strip.panel());
        QVERIFY(below.path());
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{});
    }

    void shapeNumbersWaitForWhatIsBefore() {
        Workshop shop(1);
        const ShapeStrip strip{shop};
        shop.click({10, 20});
        action(shop.window, "Change Shape")->trigger();
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        // Where it is has nothing to do with them.
        strip.type("width", "20");
        shop.key(Qt::Key_Right);
        strip.part<QPushButton>("apply")->click();
        QVERIFY(strip.brings("11.00,10.00 31.00,40.00"));
        QCOMPARE(shop.messages, QStringList{});
        // But what comes of this one could be another size.
        strip.type("width", "40");
        action(shop.window, "Undo")->trigger();
        strip.part<QPushButton>("apply")->click();
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY(shop.messages.front().contains(str("still being worked out")));
        QVERIFY(strip.brings("11.00,10.00 61.00,40.00"));
        strip.enter("width", "40");
        QVERIFY(strip.brings("11.00,10.00 51.00,40.00"));
        QCOMPARE(shop.messages.size(), 1);
        // The last of these finds nothing to do, so there is no new picture after it.
        for (const char* step : {"Undo", "Redo", "Redo"})
            action(shop.window, step)->trigger();
        QVERIFY(shop.settles());
        // They are asked for again after that, and until they are here it says so.
        QVERIFY(until([&] {
            shop.agent->pump();
            strip.enter("width", "30");
            return frameOf(shop, 0) == str("11.00,10.00 41.00,40.00");
        }));
    }

    // What is left waiting changes nothing, so no new picture comes that they could follow.
    void shapeNumbersAfterTheLastThatWaited() {
        Workshop shop(1);
        savedOnce(shop);
        takeTool(shop);
        turnAndWiden(Numbers{shop});
        action(shop.window, "Save")->trigger();
        const ShapeStrip strip{shop};
        action(shop.window, "Change Shape")->trigger();
        QCOMPARE(strip.shows(), str("nothing"));
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        QCOMPARE(frameOf(shop, 0), str("-20.00,10.00 10.00,60.00"));
        QCOMPARE(shop.messages,
                 QStringList{str("What was still waiting to be done was left out.")});
    }

    void shapeNumbersFollowTheProject() {
        Workshop shop(1);
        const ShapeStrip strip{shop};
        shop.click({10, 20});
        action(shop.window, "Change Shape")->trigger();
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        // What is being typed stays when another program changes the rest.
        strip.type("height", "25");
        QVERIFY(doneAt(shop.agent->command(
                    "shape.rectangle",
                    obj({{"object", str("v1")}, {"width", 100}, {"radius", 3}}))) > 0);
        QVERIFY(strip.becomes("Rectangle width 100 height 25 radius 3"));
        QTest::keyClick(&strip.field("height"), Qt::Key_Return);
        QVERIFY(strip.brings("10.00,10.00 110.00,35.00"));
        // Stretched, it has no corner radius, and the keyboard does not stay in what is off.
        strip.field("radius").setFocus();
        QVERIFY(
            doneAt(shop.agent->command(
                "transform.scale",
                obj({{"objects", str("v1")}, {"x", 2}, {"y", 1}, {"about", QJsonArray{10, 10}}}))) >
            0);
        QVERIFY(strip.becomes("Rectangle width 200 height 25 radius -"));
        QCOMPARE(QApplication::focusWidget(), &strip.field("width"));
        QVERIFY(strip.hint().contains(str("stretched")));
        strip.enter("width", "50");
        QVERIFY(strip.brings("10.00,10.00 60.00,35.00"));
        // Gone, and there again.
        QVERIFY(doneAt(shop.agent->command("arrange.delete", obj({{"objects", str("v1")}}))) > 0);
        QVERIFY(strip.becomes("nothing"));
        QCOMPARE(QApplication::focusWidget(), &shop.canvas());
        QCOMPARE(shop.messages, QStringList{});
    }

    void refusedShapeNumbersAreKept() {
        Workshop shop(1);
        const ShapeStrip strip{shop};
        shop.click({10, 20});
        action(shop.window, "Change Shape")->trigger();
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        strip.enter("width", "0");
        QVERIFY(strip.hint().contains(str("above 0")));
        QVERIFY(!strip.canApply());
        strip.enter("width", "wide");
        QVERIFY(strip.hint().contains(str("above 0")));
        // Beyond what a sheet can have, so the host refuses it.
        strip.enter("width", "2000000000");
        QVERIFY(until([&] {
            shop.agent->pump();
            return shop.messages.size() == 1;
        }));
        QVERIFY(shop.settles());
        QVERIFY(strip.becomes("Rectangle width 2000000000 height 30 radius 0"));
        QVERIFY(strip.canApply());
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 60.00,40.00"));
        strip.enter("width", "20");
        QVERIFY(strip.brings("10.00,10.00 30.00,40.00"));
        QVERIFY(strip.becomes("Rectangle width 20 height 30 radius 0"));
        QCOMPARE(shop.messages.size(), 1);
    }

    void changesAText() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.write("Hl");
        writing.strip.type(str("x 100 y 50 size 50"));
        QVERIFY(writing.hasLetters());
        const QString family = writing.family();
        writing.strip.enter("y");
        QVERIFY(hasObjects(shop, 1));
        QVERIFY(shop.settles());
        const auto before = shop.project().view()->revision;

        const ShapeStrip strip{shop};
        QTest::keyClick(&shop.canvas(), Qt::Key_F2);
        QVERIFY(strip.becomes("Text size 50 letter-spacing 0 line-spacing 120"));
        auto& words = *strip.part<QPlainTextEdit>("text");
        QCOMPARE(words.toPlainText(), str("Hl"));
        QCOMPARE(QApplication::focusWidget(), &words);
        QCOMPARE(strip.part<QFontComboBox>("family")->currentFont().family(), family);
        QVERIFY(!strip.canApply());
        // Return is a new line here.
        QTest::keyClick(&words, Qt::Key_Return);
        QTest::keyClicks(&words, str("i"));
        strip.type("size", "20");
        words.setFocus();
        QTest::keyClick(&words, Qt::Key_Return, Qt::ControlModifier);
        QVERIFY(until([&] {
            shop.agent->pump();
            return shop.project().view()->revision == before + 1;
        }));
        QVERIFY(strip.becomes("Text size 20 letter-spacing 0 line-spacing 120"));
        QJsonObject shape = writing.shape(0);
        QCOMPARE(shape[str("text")].toString(), str("Hl\ni"));
        QCOMPARE(shape[str("em")].toDouble(), 20.0);
        QCOMPARE(shape[str("family")].toString(), family);
        QCOMPARE(words.toPlainText(), str("Hl\ni"));
        QVERIFY(!strip.canApply());

        // A letter that no font has: the text is not lost.
        words.selectAll();
        words.insertPlainText(QString(QChar(0xE123)));
        QTest::keyClick(&words, Qt::Key_Return, Qt::ControlModifier);
        QVERIFY(until([&] {
            shop.agent->pump();
            return shop.messages.size() == 1;
        }));
        QVERIFY(shop.settles());
        QCOMPARE(words.toPlainText(), QString(QChar(0xE123)));
        QVERIFY(strip.canApply());
        // An empty one is not a text.
        words.clear();
        QVERIFY(!strip.canApply());
        QVERIFY(strip.hint().contains(str("at least one letter")));
        // Undo takes back what was written, and then what was done.
        QCOMPARE(writing.shape(0)[str("text")].toString(), str("Hl\ni"));
    }

    void anotherFontForAText() {
        Workshop shop(0);
        QVERIFY(doneAt(shop.agent->command("draw.text", obj({{"on", str("l1")},
                                                             {"text", str("Hl")},
                                                             {"family", str("DejaVu Sans")},
                                                             {"weight", 700},
                                                             {"em", 50},
                                                             {"align", str("right")},
                                                             {"at", QJsonArray{200, 50}}}))) > 0);
        QVERIFY(hasObjects(shop, 1));
        const ShapeStrip strip{shop};
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Change Shape")->trigger();
        QVERIFY(strip.becomes("Text size 50 letter-spacing 0 line-spacing 120"));
        // It was made by its weight, and the box knows styles by their names.
        auto& styles = *strip.part<QComboBox>("style");
        QCOMPARE(styles.currentText(), str("Bold"));
        QCOMPARE(strip.part<QComboBox>("align")->currentData().toString(), str("right"));
        strip.enter("size", "40");
        QVERIFY(strip.becomes("Text size 40 letter-spacing 0 line-spacing 120"));
        const Writing writing{shop};
        QCOMPARE(writing.shape(0)[str("weight")].toInt(), 700);
        QCOMPARE(writing.shape(0)[str("style")].toString(), QString());
        const int book = styles.findText(str("Book"));
        QVERIFY(book >= 0);
        styles.setCurrentIndex(book);
        emit styles.activated(book);
        QVERIFY(strip.canApply());
        QTest::mouseClick(strip.part<QPushButton>("apply"), Qt::LeftButton);
        QVERIFY(until([&] {
            shop.agent->pump();
            return writing.shape(0)[str("style")].toString() == str("Book");
        }));
        QCOMPARE(writing.shape(0)[str("weight")].toInt(), 400);
        QCOMPARE(shop.messages, QStringList{});
    }

    void whatHasNoNumbers() {
        Workshop shop(2);
        const ShapeStrip strip{shop};
        shop.click({10, 20});
        shop.click({110, 20}, Qt::ShiftModifier);
        QVERIFY(shop.settles());
        action(shop.window, "Group")->trigger();
        QVERIFY(until([&] {
            shop.agent->pump();
            return shop.selected().size() == 1;
        }));
        QVERIFY(shop.settles());
        action(shop.window, "Change Shape")->trigger();
        QVERIFY(until([&] {
            shop.agent->pump();
            return strip.hint().contains(str("Ungroup"));
        }));
        QCOMPARE(strip.shows(), str("nothing"));
        QCOMPARE(QApplication::focusWidget(), &shop.canvas());
        // It goes on with whatever is selected next.
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.settles());
        shop.click({300, 300});
        shop.click({110, 20});
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        QTest::keyClick(&shop.canvas(), Qt::Key_F2);
        QCOMPARE(QApplication::focusWidget(), &strip.field("width"));
        action(shop.window, "Select")->trigger();
        QVERIFY(!strip.panel());
        QCOMPARE(shop.messages.size(), 1); // about the group
    }

    // The review of changing numbers.

    // The strip of a window with only this in it.
    static ShapePanel* stripFor(MainWindow& window) {
        action(window, "Select All")->trigger();
        action(window, "Change Shape")->trigger();
        ShapePanel* strip = nullptr;
        (void)until([&] {
            strip = nullptr;
            for (ShapePanel* one : window.findChildren<ShapePanel*>())
                if (!one->isHidden())
                    strip = one;
            if (!strip || strip->shape())
                return strip != nullptr;
            // Or the reason why there are none, and not what it says until it is known.
            const QString hint = strip->findChild<QLabel*>(str("hint"))->text();
            return !hint.contains(str("Click a shape")) && !hint.startsWith(str("Type other"));
        });
        return strip;
    }
    void makeFileOf(const char* name, doc::Live live, doc::Members unknown = {}) const {
        doc::Project project = hobel::test::emptyProject();
        const doc::Id id = hobel::test::nextId(project, doc::IdKind::Object);
        doc::Object object = *hobel::test::square(id, 10, 10, 30);
        auto& path = std::get<doc::Path>(object.content);
        path.live = std::move(live);
        path.unknownParams = std::move(unknown);
        project.sheets = {hobel::test::sheet(
            str("s1"), str("S"),
            {hobel::test::layer(str("l1"), str("L"),
                                {std::make_shared<const doc::Object>(std::move(object))})})};
        const io::HblEntries entries = io::hblEntries(project, {str("Newer"), str("9")});
        QVERIFY2(!entries.error, qPrintable(entries.error ? entries.error->message : QString()));
        QBuffer bytes;
        QVERIFY(bytes.open(QIODevice::WriteOnly));
        QVERIFY(!io::writeZip(bytes, entries.entries, io::hblLimits()));
        write(name, bytes.data());
    }

    // The strip says that any change gives the text the font chosen here, so choosing it is one.
    void onlyTheFontForAMissingOne() {
        doc::TextShape gone;
        gone.text = str("Hl");
        gone.family = str("No Such Font 525");
        gone.em = 20.0;
        makeFileOf("gone.hbl", gone);
        MainWindow window(hosts());
        window.show();
        window.openProject(file("gone.hbl"));
        QVERIFY(shows(window, 0));
        ShapePanel* strip = stripFor(window);
        QVERIFY(strip && strip->shape());
        QVERIFY(strip->findChild<QLabel*>(str("hint"))->text().contains(str("not installed")));
        auto* styles = strip->findChild<QComboBox*>(str("style"));
        auto* apply = strip->findChild<QPushButton*>(str("apply"));
        emit styles->activated(styles->currentIndex());
        QVERIFY(apply->isEnabled());
        // It is still chosen if the change is refused.
        strip->follow(*strip->call());
        QVERIFY(!apply->isEnabled());
        strip->takeBack();
        QVERIFY(apply->isEnabled());
        QTest::mouseClick(apply, Qt::LeftButton);
        QVERIFY(until([&] {
            return strip->shape() && strip->shape()->lettering()->family != u"No Such Font 525";
        }));
    }

    // The commands take a name in small letters too, and the text is drawn with that font.
    void fontNamedInSmallLetters() {
        Workshop shop(0);
        QVERIFY(doneAt(shop.agent->command("draw.text", obj({{"on", str("l1")},
                                                             {"text", str("Hl")},
                                                             {"family", str("dejavu serif")},
                                                             {"em", 50},
                                                             {"at", QJsonArray{200, 50}}}))) > 0);
        QVERIFY(hasObjects(shop, 1));
        const ShapeStrip strip{shop};
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Change Shape")->trigger();
        QVERIFY(strip.becomes("Text size 50 letter-spacing 0 line-spacing 120"));
        const QString hint = strip.hint();
        strip.enter("size", "40");
        QVERIFY(strip.becomes("Text size 40 letter-spacing 0 line-spacing 120"));
        QCOMPARE(Writing{shop}.shape(0)[str("family")].toString().toLower(), str("dejavu serif"));
        QVERIFY2(!hint.contains(str("not installed")), qPrintable(hint));
    }

    // The styles are listed in the order of the files on the disk, which differs between computers.
    void plainStyleFirst() {
        QSettings().remove(str("draw"));
        const QString family = str("DejaVu Sans");
        if (!QFontDatabase::styles(family).contains(str("Oblique")))
            QSKIP("needs a font with an oblique style");
        LetteringBox box(false);
        box.findChild<QFontComboBox*>()->setCurrentFont(QFont(family));
        QCOMPARE(box.lettering().family, family);
        QCOMPARE(box.lettering().style, str("Book"));

        // Written without the name of a style, it is drawn in the one that the system takes.
        for (const auto& [weight, isItalic, style] :
             {std::tuple(400, true, "Oblique"), std::tuple(400, false, "Book"),
              std::tuple(700, true, "Bold Oblique"), std::tuple(700, false, "Bold")}) {
            QVERIFY(box.show({str("H"), family, {}, weight, isItalic}));
            QCOMPARE(box.lettering().style, str(style));
        }
    }

    // The names in the list can be others than the one the system says for the same file, as with
    // "Regular" and "Condensed" in a family that is condensed as a whole.
    void plainStyleOfEveryFont() {
        QSettings().remove(str("draw"));
        LetteringBox box(false);
        auto* families = box.findChild<QFontComboBox*>();
        QStringList wrong;
        for (const QString& family : QFontDatabase::families()) {
            if (!QFontDatabase::isScalable(family))
                continue;
            const auto isPlain = [&](const QString& style) {
                return QFontDatabase::weight(family, style) == QFont::Normal &&
                       QFontDatabase::font(family, style, 10).style() == QFont::StyleNormal;
            };
            families->setCurrentFont(QFont(family));
            const Lettering now = box.lettering();
            const QStringList styles = QFontDatabase::styles(family);
            if (now.family == family && !isPlain(now.style) && std::ranges::any_of(styles, isPlain))
                wrong << str("%1: %2 of %3").arg(family, now.style, styles.join(str(", ")));
        }
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u'\n')));
    }

    // Also in a family without a normal weight, such as one that is light as a whole.
    void uprightStyleOfEveryFont() {
        QSettings().remove(str("draw"));
        LetteringBox box(false);
        auto* families = box.findChild<QFontComboBox*>();
        QStringList slanted;
        for (const QString& family : QFontDatabase::families()) {
            if (!QFontDatabase::isScalable(family))
                continue;
            const auto isUpright = [&](const QString& style) {
                return QFontDatabase::font(family, style, 10).style() == QFont::StyleNormal;
            };
            families->setCurrentFont(QFont(family));
            const Lettering now = box.lettering();
            const QStringList styles = QFontDatabase::styles(family);
            if (now.family == family && !isUpright(now.style) &&
                std::ranges::any_of(styles, isUpright))
                slanted << str("%1: %2 of %3").arg(family, now.style, styles.join(str(", ")));
        }
        QVERIFY2(slanted.isEmpty(), qPrintable(slanted.join(u'\n')));
    }

    // The list has names such as "Sans Serif" too, which only stand for a font.
    void installedAsTheCommandsSay() {
        QSettings().remove(str("draw"));
        LetteringBox box(false);
        const auto* families = box.findChild<QFontComboBox*>();
        int standingIn = 0;
        QStringList wrong;
        for (int i = 0; i < families->count(); ++i) {
            const QString family = families->itemText(i);
            doc::TextShape shape;
            shape.text = str("H");
            shape.family = family;
            shape.em = 10.0;
            const auto drawn = hobel::text::outlineOf(shape);
            // One without this weight or this letter is installed all the same.
            const bool isThere = drawn || drawn.error().code != u"font_not_found" ||
                                 drawn.error().argument != u"family";
            standingIn += isThere ? 0 : 1;
            const Lettering plain{shape.text, family, {}, 400, false};
            if (isThere ? !box.show(plain) && box.lettering().family != family : box.show(plain))
                wrong << family;
        }
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u'\n')));
        if (standingIn == 0)
            QSKIP("needs a name in the list that only stands for a font");
    }

    // One that was chosen last can have been taken away, or never have been a font.
    void remembersOnlyInstalledFonts() {
        const QString alias = str("Sans Serif");
        if (!QFontDatabase::families().contains(alias))
            QSKIP("needs a name in the list that only stands for a font");
        QSettings().setValue(str("draw/text-family"), alias);
        const LetteringBox box(false);
        const QString family = box.lettering().family;
        QSettings().remove(str("draw"));
        QVERIFY(family != alias);
        QVERIFY(!hobel::text::installedFont({family, {}}, 400, false).family.isEmpty());
    }

    // What the system knows of such a name depends on what was asked before: only the upright one
    // may be missing by then, and not the slanted one or one with the name of a style.
    void noStyleOfANameThatStandsForAFont() {
        QSettings().remove(str("draw"));
        LetteringBox box(false);
        const QString before = box.lettering().family;
        const QStringList families = QFontDatabase::families();
        int tried = 0;
        for (const char* name : {"Sans Serif", "Serif", "Monospace"}) {
            const QString alias = str(name);
            if (!families.contains(alias) || QFontInfo(QFont(alias)).family() == alias)
                continue;
            ++tried;
            for (const QString& style : QStringList{{}} + QFontDatabase::styles(alias))
                for (const bool isItalic : {false, true}) {
                    const bool hasFont = box.show({str("H"), alias, style, 400, isItalic});
                    QVERIFY2(!hasFont, qPrintable(alias + u' ' + style));
                    QCOMPARE(box.lettering().family, before);
                }
        }
        if (tried == 0)
            QSKIP("needs a name in the list that only stands for a font");
    }

    // A text in such a name, as another program can write it, is one whose font is missing.
    void textInANameThatStandsForAFont() {
        const QString alias = str("Sans Serif");
        if (!QFontDatabase::families().contains(alias))
            QSKIP("needs a name in the list that only stands for a font");
        QSettings().remove(str("draw"));
        doc::TextShape shape;
        shape.text = str("Hl");
        shape.family = alias;
        shape.em = 20.0;
        makeFileOf("alias.hbl", shape);
        MainWindow window(hosts());
        window.show();
        window.openProject(file("alias.hbl"));
        QVERIFY(shows(window, 0));
        ShapePanel* strip = stripFor(window);
        QVERIFY(strip && strip->shape());
        QVERIFY(strip->findChild<QLabel*>(str("hint"))->text().contains(str("not installed")));
        QVERIFY(!strip->call());
        auto* size = strip->findChild<QLineEdit*>(str("size"));
        size->selectAll();
        QTest::keyClicks(size, str("30"));
        QVERIFY(strip->call());
        const QString family = strip->call()->args[str("family")].toString();
        QVERIFY2(!family.isEmpty() && family != alias, qPrintable(family));
    }

    // The commands refuse such a font. What was chosen stays, as every other value does, so a
    // second try is not made with the font from before.
    void refusedFontStaysChosen() {
        const QString alias = str("Sans Serif");
        if (!QFontDatabase::families().contains(alias) || QFontInfo(QFont(alias)).family() == alias)
            QSKIP("needs a name in the list that only stands for a font");
        QSettings().remove(str("draw"));
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.write("Hl");
        writing.strip.type(str("x 100 y 50 size 50"));
        QVERIFY(writing.hasLetters());
        const QString family = writing.family();
        writing.strip.enter("y");
        QVERIFY(hasObjects(shop, 1));
        QVERIFY(shop.settles());

        const ShapeStrip strip{shop};
        QTest::keyClick(&shop.canvas(), Qt::Key_F2);
        QVERIFY(strip.becomes("Text size 50 letter-spacing 0 line-spacing 120"));
        auto& words = *strip.part<QPlainTextEdit>("text");
        auto& fonts = *strip.part<QFontComboBox>("family");
        const int row = fonts.findText(alias);
        fonts.setCurrentIndex(row);
        emit fonts.activated(row);
        const QString style = strip.part<QComboBox>("style")->currentText();
        words.selectAll();
        words.insertPlainText(str("Il"));
        for (int i = 1; i <= 2; ++i) {
            QVERIFY(strip.canApply());
            QTest::keyClick(&words, Qt::Key_Return, Qt::ControlModifier);
            QVERIFY(until([&] {
                shop.agent->pump();
                return shop.messages.size() == i;
            }));
            QVERIFY(shop.settles());
            QCOMPARE(words.toPlainText(), str("Il"));
            QCOMPARE(fonts.currentFont().family(), alias);
            QCOMPARE(strip.part<QComboBox>("style")->currentText(), style);
        }
        QCOMPARE(shop.messages[1], shop.messages[0]);
        const QJsonObject shape = writing.shape(0);
        QCOMPARE(shape[str("text")].toString(), str("Hl"));
        QCOMPARE(shape[str("family")].toString(), family);
    }

    // Whatever the text has and whatever was chosen, by a click or by typing its name, a refusal
    // leaves the same change to be tried again.
    void sameChangeAfterARefusal_data() {
        QTest::addColumn<QString>("has");
        QTest::addColumn<QString>("chosen");
        QTest::addColumn<bool>("isActivated");
        for (const char* has : {"DejaVu Serif", "No Such Font 525", "Sans Serif"})
            for (const char* chosen : {"Sans Serif", "Monospace", "DejaVu Sans"})
                for (const bool isActivated : {true, false})
                    QTest::addRow("%s, %s %s", has, isActivated ? "chosen" : "typed", chosen)
                        << str(has) << str(chosen) << isActivated;
    }
    void sameChangeAfterARefusal() {
        QFETCH(const QString, has);
        QFETCH(const QString, chosen);
        QFETCH(const bool, isActivated);
        const QStringList all = QFontDatabase::families();
        if (!all.contains(chosen) || (has != str("No Such Font 525") && !all.contains(has)))
            QSKIP("needs these fonts");
        QSettings().remove(str("draw"));
        QString why;
        const auto shape =
            ShapeNumbers::of(obj({{"id", str("v1")},
                                  {"kind", str("text")},
                                  {"shape", obj({{"text", str("Hl")},
                                                 {"family", has},
                                                 {"style", QString()},
                                                 {"weight", 400},
                                                 {"italic", false},
                                                 {"em", 20},
                                                 {"align", str("left")},
                                                 {"letter_spacing", 0},
                                                 {"line_spacing", 1.2},
                                                 {"x", 0},
                                                 {"y", 0},
                                                 {"matrix", QJsonArray{1, 0, 0, 1, 0, 0}}})}}),
                             why);
        for (const bool hasOther : {false, true})
            for (const char* style : {"", "Italic", "Oblique"}) {
                ShapePanel strip;
                strip.take(shape, {});
                QVERIFY(strip.shape());
                auto* fonts = strip.findChild<QFontComboBox*>();
                auto* styles = strip.findChild<QComboBox*>(str("style"));
                const int row = fonts->findText(chosen);
                fonts->setCurrentIndex(row);
                if (isActivated)
                    emit fonts->activated(row);
                if (const int slanted = styles->findText(str(style)); *style && slanted >= 0) {
                    styles->setCurrentIndex(slanted);
                    emit styles->activated(slanted);
                }
                if (hasOther) {
                    strip.findChild<QPlainTextEdit*>()->setPlainText(str("Il"));
                    auto* align = strip.findChild<QComboBox*>(str("align"));
                    align->setCurrentIndex(2);
                    emit align->activated(2);
                    auto* size = strip.findChild<QLineEdit*>(str("size"));
                    size->selectAll();
                    size->insert(str("30"));
                }
                const auto wanted = strip.call();
                QVERIFY(wanted);
                QCOMPARE(wanted->args[str("family")].toString(), chosen);
                for (int i = 0; i < 2; ++i) {
                    strip.follow(*wanted);
                    strip.takeBack();
                    QVERIFY(strip.call());
                    QCOMPARE(strip.call()->args, wanted->args);
                    // The same shape comes again with whatever else changes.
                    strip.take(shape, {});
                    QVERIFY(strip.call());
                    QCOMPARE(strip.call()->args, wanted->args);
                }
            }
    }

    // The numbers of a text as query.get says them.
    static std::optional<ShapeNumbers> textIn(const char* id, const QString& family,
                                              const QString& words = str("Hl")) {
        QString why;
        return ShapeNumbers::of(obj({{"id", str(id)},
                                     {"kind", str("text")},
                                     {"shape", obj({{"text", words},
                                                    {"family", family},
                                                    {"style", QString()},
                                                    {"weight", 400},
                                                    {"italic", false},
                                                    {"em", 20},
                                                    {"align", str("left")},
                                                    {"letter_spacing", 0},
                                                    {"line_spacing", 1.2},
                                                    {"x", 0},
                                                    {"y", 0},
                                                    {"matrix", QJsonArray{1, 0, 0, 1, 0, 0}}})}}),
                                why);
    }

    // A font that was refused is only for the text it was typed for, and only one that somebody
    // typed is kept for a second try.
    void typedFontIsOnlyForItsText() {
        const QString gone = str("No Such Font 525");
        const QString typed = str("DejaVu Serif");
        if (!QFontDatabase::families().contains(typed) ||
            !QFontDatabase::families().contains(str("DejaVu Sans")))
            QSKIP("needs these fonts");
        QSettings().setValue(str("draw/text-family"), str("DejaVu Sans"));
        const auto one = textIn("v1", gone);
        const auto other = textIn("v2", gone);
        ShapePanel strip;
        auto fonts = [&] { return strip.findChild<QFontComboBox*>(); };
        const auto type = [&] { fonts()->setCurrentIndex(fonts()->findText(typed)); };
        const auto typeSize = [&](const char* number) {
            auto* size = strip.findChild<QLineEdit*>(str("size"));
            size->selectAll();
            size->insert(str(number));
        };

        // Another text is selected after the refusal, and then the first one again, where it waits.
        strip.take(one, {});
        type();
        QVERIFY(strip.call());
        strip.follow(*strip.call());
        QVERIFY(!strip.call());
        strip.takeBack();
        QVERIFY(strip.call());
        strip.take(other, {});
        QVERIFY(!strip.call());
        strip.take(one, {});
        QVERIFY(strip.call());
        QCOMPARE(strip.call()->args[str("family")].toString(), typed);

        // Another text is selected, or none, before the refusal is known. Then the font waits for
        // the text it was typed for.
        for (const auto& next : {other, std::optional<ShapeNumbers>()}) {
            strip.take(other, {});
            strip.take(one, {});
            fonts()->setCurrentIndex(fonts()->findText(str("DejaVu Sans")));
            strip.take(other, {});
            strip.take(one, {});
            type();
            QVERIFY(strip.call());
            strip.follow(*strip.call());
            strip.take(next, {});
            strip.takeBack();
            QVERIFY(!strip.call());
            strip.take(one, {});
            QVERIFY(strip.call());
            QCOMPARE(strip.call()->args[str("family")].toString(), typed);
        }

        // Only a number was typed: nobody chose a font.
        QVERIFY(strip.leave(false).isEmpty());
        strip.take(other, {});
        strip.take(one, {});
        typeSize("30");
        QVERIFY(strip.call());
        strip.follow(*strip.call());
        strip.takeBack();
        QCOMPARE(strip.call()->args[str("em")].toDouble(), 30.0);
        typeSize("20");
        QVERIFY(!strip.call());

        // It was done.
        strip.take(other, {});
        fonts()->setCurrentIndex(fonts()->findText(str("DejaVu Sans")));
        strip.take(one, {});
        type();
        QVERIFY(strip.call());
        strip.follow(*strip.call());
        strip.take(textIn("v1", typed), {});
        QVERIFY(!strip.call());
        typeSize("30");
        QVERIFY(strip.call());
        QVERIFY(!strip.call()->args.contains(str("family")));
        QSettings().remove(str("draw"));
    }

    // The text was changed by somebody else between the refusal and the next try. That sends the
    // font that is in the box, and nothing else.
    void changedBetweenRefusalAndNextTry() {
        const QString typed = str("DejaVu Serif");
        if (!QFontDatabase::families().contains(typed) ||
            !QFontDatabase::families().contains(str("DejaVu Sans")))
            QSKIP("needs these fonts");
        QSettings().setValue(str("draw/text-family"), str("DejaVu Sans"));
        for (const char* family : {"No Such Font 525", "Another 526", "DejaVu Sans"}) {
            ShapePanel strip;
            strip.take(textIn("v1", str("No Such Font 525")), {});
            auto* fonts = strip.findChild<QFontComboBox*>();
            fonts->setCurrentIndex(fonts->findText(typed));
            strip.follow(*strip.call());
            strip.takeBack();
            strip.take(textIn("v1", str(family), str("Il")), {});
            QVERIFY(strip.call());
            QCOMPARE(fonts->currentFont().family(), typed);
            QCOMPARE(strip.call()->args[str("family")].toString(), typed);
            QVERIFY(!strip.call()->args.contains(str("text")));
            QVERIFY(!strip.call()->args.contains(str("em")));
        }
        QSettings().remove(str("draw"));
    }

    // For a text whose font is missing the box shows the font it began with, also after another one
    // was chosen for, or shown with, another text.
    void fontIsNotLeftOverFromAnotherText() {
        const QString first = str("DejaVu Sans");
        const QString typed = str("DejaVu Serif");
        if (!QFontDatabase::families().contains(typed) ||
            !QFontDatabase::families().contains(first))
            QSKIP("needs these fonts");
        QSettings().setValue(str("draw/text-family"), first);
        const auto one = textIn("v1", str("No Such Font 525"));
        const auto other = textIn("v2", str("No Such Font 525"));
        for (const bool isChosen : {true, false}) {
            ShapePanel strip;
            strip.take(isChosen ? one : textIn("v1", typed), {});
            auto* fonts = strip.findChild<QFontComboBox*>();
            if (isChosen)
                fonts->setCurrentIndex(fonts->findText(typed));
            QCOMPARE(fonts->currentFont().family(), typed);
            strip.take(other, {});
            QCOMPARE(fonts->currentFont().family(), first);
            QVERIFY(!strip.call());
            auto* size = strip.findChild<QLineEdit*>(str("size"));
            size->selectAll();
            size->insert(str("30"));
            QVERIFY(strip.call());
            QCOMPARE(strip.call()->args[str("family")].toString(), first);
        }
        QSettings().remove(str("draw"));
    }

    // Somebody else gives the text a font that is installed while the person is changing it.
    void missingFontReplacedMeanwhile() {
        const QString first = str("DejaVu Sans");
        const QString given = str("DejaVu Serif");
        const QString chosen = str("DejaVu Sans Mono");
        for (const QString& family : {first, given, chosen})
            if (!QFontDatabase::families().contains(family))
                QSKIP("needs these fonts");
        QSettings().setValue(str("draw/text-family"), first);
        const auto says = [](const ShapePanel& strip, const QString& words) {
            const auto labels = strip.findChildren<QLabel*>();
            return std::any_of(labels.begin(), labels.end(),
                               [&](const QLabel* label) { return label->text().contains(words); });
        };
        for (const bool isChosen : {true, false}) {
            ShapePanel strip;
            strip.take(textIn("v1", str("No Such Font 525")), {});
            QVERIFY(says(strip, str("is not installed here")));
            auto* fonts = strip.findChild<QFontComboBox*>();
            if (isChosen)
                fonts->setCurrentIndex(fonts->findText(chosen));
            else
                strip.findChild<QPlainTextEdit*>()->setPlainText(str("Other"));
            QVERIFY(strip.call());
            strip.take(textIn("v1", given), {});
            QVERIFY(!says(strip, str("is not installed here")));
            QVERIFY(strip.call());
            const QJsonObject args = strip.call()->args;
            // What the person chose is sent, and what nobody chose is not.
            QCOMPARE(fonts->currentFont().family(), isChosen ? chosen : given);
            QCOMPARE(args[str("family")].toString(), isChosen ? chosen : QString());
            QCOMPARE(args[str("text")].toString(), isChosen ? QString() : str("Other"));
        }
        QSettings().remove(str("draw"));
    }

    // A text, or one along a line, that differs in `parts` from "Hl" in a font that is missing.
    static std::optional<ShapeNumbers> textWith(const char* id, const QJsonObject& parts,
                                                bool isAlong = false) {
        QJsonObject shape = obj({{"text", str("Hl")},
                                 {"family", str("No Such Font 525")},
                                 {"style", QString()},
                                 {"weight", 400},
                                 {"italic", false},
                                 {"em", 20},
                                 {"align", str("left")},
                                 {"letter_spacing", 0},
                                 {"matrix", QJsonArray{1, 0, 0, 1, 0, 0}}});
        if (isAlong)
            for (const char* name : {"distance", "offset"})
                shape.insert(str(name), 0);
        else
            shape.insert(str("line_spacing"), 1.2);
        if (isAlong)
            shape.insert(str("side"), str("left"));
        for (auto each = parts.begin(); each != parts.end(); ++each)
            shape.insert(each.key(), each.value());
        QString why;
        return ShapeNumbers::of(obj({{"id", str(id)},
                                     {"kind", isAlong ? str("curvetext") : str("text")},
                                     {"shape", shape}}),
                                why);
    }

    // Whatever the text before had or was given is gone with the next one, in every field.
    void nothingIsLeftOverFromAnotherText_data() {
        QTest::addColumn<bool>("isAlong");
        QTest::addColumn<QString>("way");
        for (const bool isAlong : {false, true})
            for (const char* way : {"typed", "refused", "in between none", "on its way"})
                QTest::addRow("%s, %s", isAlong ? "along" : "text", way) << isAlong << str(way);
    }
    void nothingIsLeftOverFromAnotherText() {
        QFETCH(const bool, isAlong);
        QFETCH(const QString, way);
        const QString first = str("DejaVu Sans");
        const QString typed = str("DejaVu Serif");
        if (!QFontDatabase::families().contains(typed) ||
            !QFontDatabase::families().contains(first))
            QSKIP("needs these fonts");
        QSettings().setValue(str("draw/text-family"), first);
        for (const bool isInstalled : {false, true}) {
            const QJsonObject font{{str("family"), isInstalled ? typed : str("Other 1")}};
            ShapePanel strip;
            strip.take(textWith("v2", {}, isAlong), {});
            QVERIFY(strip.shape());
            const auto all = [&] {
                QStringList values{strip.findChild<QPlainTextEdit*>()->toPlainText(),
                                   strip.findChild<QFontComboBox*>()->currentFont().family()};
                for (const QComboBox* box : strip.findChildren<QComboBox*>())
                    values << box->currentText();
                for (const char* name : {"size", "letter-spacing"})
                    values << strip.findChild<QLineEdit*>(str(name))->text();
                return values;
            };
            const QStringList wanted = all();
            strip.take(textWith("v1", font, isAlong), {});
            strip.findChild<QPlainTextEdit*>()->setPlainText(str("Il"));
            for (QComboBox* box : strip.findChildren<QComboBox*>()) {
                box->setCurrentIndex(box->count() - 1);
                emit box->activated(box->currentIndex());
            }
            for (const char* name : {"size", "letter-spacing"}) {
                auto* line = strip.findChild<QLineEdit*>(str(name));
                line->selectAll();
                line->insert(str("7"));
            }
            const auto call = strip.call();
            QVERIFY(call);
            if (way != str("typed"))
                strip.follow(*call);
            if (way == str("refused"))
                strip.takeBack();
            if (way == str("in between none"))
                strip.take(std::nullopt, {});
            strip.take(textWith("v2", {}, isAlong), {});
            if (way == str("on its way"))
                strip.takeBack();
            QCOMPARE(all(), wanted);
            QVERIFY(!strip.call());
        }
        QSettings().remove(str("draw"));
    }

    // The font of the text comes and goes while only the words are being changed. They wait, also
    // for a second try, and the font is sent only while the one of the text is missing.
    void fontComesAndGoesWhileWordsWait() {
        const QString first = str("DejaVu Sans");
        const QString given = str("DejaVu Serif");
        if (!QFontDatabase::families().contains(given) ||
            !QFontDatabase::families().contains(first))
            QSKIP("needs these fonts");
        QSettings().setValue(str("draw/text-family"), first);
        const QJsonObject gives{{str("family"), given}, {str("weight"), 700}};
        for (const bool isAlong : {false, true}) {
            ShapePanel strip;
            strip.take(textWith("v1", {}, isAlong), {});
            QVERIFY(strip.shape());
            strip.findChild<QPlainTextEdit*>()->setPlainText(str("Il"));
            QCOMPARE(strip.call()->args[str("family")].toString(), first);
            strip.take(textWith("v1", gives, isAlong), {});
            const QJsonObject onlyWords{{str("text"), str("Il")}};
            QCOMPARE(strip.call()->args, onlyWords);
            QCOMPARE(strip.findChild<QComboBox*>(str("style"))->currentText(), str("Bold"));
            for (int i = 0; i < 2; ++i) {
                strip.follow(*strip.call());
                strip.takeBack();
                QCOMPARE(strip.call()->args, onlyWords);
                strip.take(textWith("v1", gives, isAlong), {});
                QCOMPARE(strip.call()->args, onlyWords);
            }
            // Words that are back as they were are no change.
            strip.findChild<QPlainTextEdit*>()->setPlainText(str("Hl"));
            QVERIFY(!strip.call());
        }
        QSettings().remove(str("draw"));
    }

    // The same in the window and with the host: the font that somebody else gave the text stays.
    void fontGivenMeanwhileStays() {
        const QString given = str("DejaVu Serif");
        if (!QFontDatabase::families().contains(given))
            QSKIP("needs this font");
        QSettings().setValue(str("draw/text-family"), str("DejaVu Sans"));
        doc::TextShape gone;
        gone.text = str("Hl");
        gone.family = str("No Such Font 525");
        gone.em = 20.0;
        makeFileOf("gone.hbl", gone);
        MainWindow window(hosts());
        window.show();
        window.openProject(file("gone.hbl"));
        QVERIFY(shows(window, 0));
        auto& client = const_cast<ProjectClient&>(window.project(0)->client());
        ShapePanel* strip = stripFor(window);
        QVERIFY(strip && strip->shape());
        const doc::Id id = strip->shape()->id();
        auto* words = strip->findChild<QPlainTextEdit*>();
        words->selectAll();
        QTest::keyClicks(words, str("Il"));
        QCOMPARE(run(client, "shape.text",
                     {{str("object"), id},
                      {str("family"), given},
                      {str("style"), str("Bold")},
                      {str("weight"), 700},
                      {str("italic"), false}}),
                 QString());
        QVERIFY(
            until([&] { return strip->shape() && strip->shape()->lettering()->family == given; }));
        QCOMPARE(words->toPlainText(), str("Il"));
        QVERIFY(!strip->findChild<QLabel*>(str("hint"))->text().contains(str("not installed")));
        QTest::keyClick(words, Qt::Key_Return, Qt::ControlModifier);
        const auto has = std::make_shared<QJsonObject>();
        QVERIFY(until([&] {
            client.command(str("query.get"), {{str("object"), id}},
                           [has](const ProjectClient::Outcome& outcome) {
                               if (const auto* reply = std::get_if<QJsonObject>(&outcome))
                                   *has = reply->value(str("value"))
                                              .toObject()[str("object")]
                                              .toObject()[str("shape")]
                                              .toObject();
                           });
            QTest::qWait(20);
            return (*has)[str("text")].toString() == str("Il");
        }));
        QCOMPARE((*has)[str("family")].toString(), given);
        QCOMPARE((*has)[str("weight")].toInt(), 700);
        QSettings().remove(str("draw"));
    }

    // Somebody else changes one part of a text while the person changes another one. That is
    // refused, and the next try must not write the old value of the first part.
    void secondTryLeavesTheRestAlone_data() {
        QTest::addColumn<QString>("mine");
        QTest::addColumn<QString>("part");
        QTest::addColumn<QString>("value");
        for (const char* mine : {"text", "size"})
            for (const auto& [part, value] :
                 {std::pair("text", "Ab"), std::pair("align", "right"),
                  std::pair("family", "DejaVu Serif"), std::pair("side", "right")})
                if (str(mine) != str(part))
                    QTest::addRow("%s, then %s", mine, part)
                        << str(mine) << str(part) << str(value);
        QTest::addRow("align, then text") << str("align") << str("text") << str("Ab");
    }
    void secondTryLeavesTheRestAlone() {
        QFETCH(const QString, mine);
        QFETCH(const QString, part);
        QFETCH(const QString, value);
        if (!QFontDatabase::families().contains(str("DejaVu Serif")) ||
            !QFontDatabase::families().contains(str("DejaVu Sans")))
            QSKIP("needs these fonts");
        const bool isAlong = part == str("side");
        const QJsonObject before{{str("family"), str("DejaVu Sans")}};
        QJsonObject after = before;
        after.insert(part, value);
        ShapePanel strip;
        strip.take(textWith("v1", before, isAlong), {});
        QVERIFY(strip.shape());
        if (mine == str("text")) {
            strip.findChild<QPlainTextEdit*>()->setPlainText(str("Il"));
        } else if (mine == str("align")) {
            auto* align = strip.findChild<QComboBox*>(str("align"));
            align->setCurrentIndex(1);
            emit align->activated(1);
        } else {
            auto* size = strip.findChild<QLineEdit*>(str("size"));
            size->selectAll();
            size->insert(str("30"));
        }
        strip.take(textWith("v1", after, isAlong), {});
        const auto call = strip.call();
        QVERIFY(call);
        QCOMPARE(call->args.size(), 1);
        strip.follow(*call);
        strip.takeBack();
        QVERIFY(strip.call());
        QCOMPARE(strip.call()->args, call->args);
    }

    // What waits stays, and the rest shows what the text has now.
    void boxFollowsWhileWordsWait() {
        if (!QFontDatabase::families().contains(str("DejaVu Serif")) ||
            !QFontDatabase::families().contains(str("DejaVu Sans")))
            QSKIP("needs these fonts");
        ShapePanel strip;
        strip.take(textWith("v1", {{str("family"), str("DejaVu Sans")}}, true), {});
        auto* words = strip.findChild<QPlainTextEdit*>();
        words->setPlainText(str("Il"));
        strip.take(textWith("v1",
                            {{str("family"), str("DejaVu Serif")},
                             {str("align"), str("right")},
                             {str("side"), str("right")}},
                            true),
                   {});
        QCOMPARE(words->toPlainText(), str("Il"));
        QCOMPARE(strip.findChild<QFontComboBox*>()->currentFont().family(), str("DejaVu Serif"));
        for (const char* name : {"align", "side"})
            QCOMPARE(strip.findChild<QComboBox*>(str(name))->currentData().toString(),
                     str("right"));
        QVERIFY(strip.call());
        QCOMPARE(strip.call()->args, (QJsonObject{{str("text"), str("Il")}}));
        // A choice made before still waits, and one made after it is seen against the new state.
        auto* align = strip.findChild<QComboBox*>(str("align"));
        align->setCurrentIndex(0);
        emit align->activated(0);
        QCOMPARE(strip.call()->args,
                 (QJsonObject{{str("text"), str("Il")}, {str("align"), str("left")}}));
    }

    // The font of the text goes missing while the words wait. Then the change needs another font,
    // and the strip says so.
    void fontGoesMissingWhileWordsWait() {
        if (!QFontDatabase::families().contains(str("DejaVu Sans")))
            QSKIP("needs this font");
        ShapePanel strip;
        strip.take(textWith("v1", {{str("family"), str("DejaVu Sans")}}), {});
        strip.findChild<QPlainTextEdit*>()->setPlainText(str("Il"));
        strip.take(textWith("v1", {}), {});
        QVERIFY(strip.call());
        QVERIFY(strip.call()->args.contains(str("family")));
        QVERIFY(strip.findChild<QLabel*>(str("hint"))->text().contains(str("not installed")));
    }

    // The same in the window: a font that the commands refuse, and then one that they take. The
    // words that somebody else wrote meanwhile stay.
    void wordsOfSomebodyElseStayAfterARefusal() {
        const QString alias = str("Sans Serif");
        const QString good = str("DejaVu Serif");
        const QStringList all = QFontDatabase::families();
        if (!all.contains(alias) || QFontInfo(QFont(alias)).family() == alias ||
            !all.contains(good) || !all.contains(str("DejaVu Sans")))
            QSKIP("needs these fonts and a name that only stands for one");
        doc::TextShape shape;
        shape.text = str("Hl");
        shape.family = str("DejaVu Sans");
        shape.em = 20.0;
        makeFileOf("words.hbl", shape);
        MainWindow window(hosts());
        window.show();
        window.openProject(file("words.hbl"));
        QVERIFY(shows(window, 0));
        QStringList messages;
        connect(window.project(0), &ProjectTab::said, &window,
                [&](const QString& message) { messages << message; });
        auto& client = const_cast<ProjectClient&>(window.project(0)->client());
        ShapePanel* strip = stripFor(window);
        QVERIFY(strip && strip->shape());
        auto* fonts = strip->findChild<QFontComboBox*>();
        auto* apply = strip->findChild<QPushButton*>(str("apply"));
        const auto choose = [&](const QString& family) {
            fonts->setCurrentIndex(fonts->findText(family));
            emit fonts->activated(fonts->currentIndex());
        };
        const auto has = [&](const char* text, const QString& family) {
            return until([&] {
                const auto& now = strip->shape();
                return now && now->lettering()->text == str(text) &&
                       now->lettering()->family == family;
            });
        };
        choose(alias);
        QCOMPARE(run(client, "shape.text",
                     {{str("object"), strip->shape()->id()}, {str("text"), str("Ab")}}),
                 QString());
        QVERIFY(has("Ab", str("DejaVu Sans")));
        QTest::mouseClick(apply, Qt::LeftButton);
        QVERIFY(until([&] { return messages.size() == 1; }));
        choose(good);
        QVERIFY(until([&] { return apply->isEnabled(); }));
        QVERIFY(until([&] {
            messages.clear();
            QTest::mouseClick(apply, Qt::LeftButton);
            QTest::qWait(200);
            return messages.isEmpty();
        }));
        QTest::qWait(500);
        QCOMPARE(strip->shape()->lettering()->family, good);
        QCOMPARE(strip->shape()->lettering()->text, str("Ab"));
    }

    // By chance: the person and somebody else change the parts of a text in any order, with
    // refusals in between. Only what the person changed is ever sent, and it stays until it is
    // taken; the rest shows what the text has.
    void partsOfATextInAnyOrder_data() {
        QTest::addColumn<bool>("isAlong");
        QTest::addColumn<bool>("isMissing");
        for (const bool isAlong : {false, true})
            for (const bool isMissing : {false, true})
                QTest::addRow("%s%s", isAlong ? "along" : "text",
                              isMissing ? ", missing fonts" : "")
                    << isAlong << isMissing;
    }
    void partsOfATextInAnyOrder() {
        QFETCH(const bool, isAlong);
        QFETCH(const bool, isMissing);
        const QStringList fonts{str("DejaVu Sans"), str("DejaVu Serif"), str("DejaVu Sans Mono")};
        for (const QString& each : fonts)
            if (!QFontDatabase::families().contains(each))
                QSKIP("needs these fonts");
        QSettings().setValue(str("draw/text-family"), fonts.front());
        QMap<QString, QStringList> values{
            {str("text"), {str("Hl"), str("Ab"), str("Il")}},
            {str("align"), {str("left"), str("center"), str("right")}},
            {str("family"), fonts}};
        if (isAlong)
            values.insert(str("side"), {str("left"), str("right")});
        const QStringList parts = values.keys();
        QStringList faults;
        for (quint32 seed = 1; seed <= 150 && faults.size() < 6; ++seed) {
            QRandomGenerator any(seed);
            const auto one = [&](const QStringList& of) { return of[any.bounded(of.size())]; };
            QJsonObject has{{str("text"), str("Hl")},
                            {str("align"), str("left")},
                            {str("family"), fonts.front()}};
            if (isAlong)
                has.insert(str("side"), str("left"));
            ShapePanel strip;
            strip.take(textWith("v1", has, isAlong), {});
            auto* words = strip.findChild<QPlainTextEdit*>();
            auto* family = strip.findChild<QFontComboBox*>();
            const auto in = [&](const QString& part) {
                if (part == str("text"))
                    return words->toPlainText();
                if (part == str("family"))
                    return family->currentFont().family();
                return strip.findChild<QComboBox*>(part)->currentData().toString();
            };
            QMap<QString, QString> mine;
            QMap<QString, QString> began;
            QStringList log;
            for (int step = 0; step < 14; ++step) {
                const QString part = one(parts);
                const int what = any.bounded(10);
                if (what < 4) {
                    const QString value = one(values[part]);
                    if (value == in(part))
                        continue;
                    if (!mine.contains(part))
                        began[part] = in(part);
                    if (value == began[part]) // see takenBackIsNoChangeAfterARefusal()
                        continue;
                    log << str("mine %1 %2").arg(part, value);
                    if (part == str("text")) {
                        words->setPlainText(value);
                    } else {
                        auto* box =
                            part == str("family") ? family : strip.findChild<QComboBox*>(part);
                        box->setCurrentIndex(part == str("family") ? box->findText(value)
                                                                   : box->findData(value));
                        emit box->activated(box->currentIndex());
                    }
                    mine[part] = value;
                    continue;
                }
                if (what < 8) {
                    const bool isGone = isMissing && part == str("family") && any.bounded(2);
                    const QString value = one(values[part]);
                    // Whether that is still a choice depends on what was missing before.
                    if (isMissing && part == str("family") && value == mine.value(part))
                        continue;
                    has[part] = isGone ? str("No Such Font 525") : value;
                    log << str("others %1 %2").arg(part, has[part].toString());
                    strip.take(textWith("v1", has, isAlong), {});
                } else {
                    const auto call = strip.call();
                    log << str("try ") +
                               QString::fromUtf8(QJsonDocument(call ? call->args : QJsonObject())
                                                     .toJson(QJsonDocument::Compact));
                    const bool isGone = !fonts.contains(has[str("family")].toString());
                    for (const QString& each : parts) {
                        const QString sent = call ? call->args[each].toString() : QString();
                        const bool isOurs =
                            mine.contains(each) && mine[each] != has[each].toString();
                        if (isOurs && sent != mine[each])
                            faults << str("%1: %2 not sent").arg(seed).arg(each) + log.join(u'|');
                        if (!mine.contains(each) && !sent.isEmpty() &&
                            !(isGone && each == str("family")))
                            faults << str("%1: %2 sent").arg(seed).arg(each) + log.join(u'|');
                    }
                    if (!call)
                        continue;
                    strip.follow(*call);
                    if (what == 8) {
                        strip.takeBack();
                        // What somebody else has brought about too is no change any more.
                        for (const QString& each : parts) {
                            if (mine.value(each) == has[each].toString())
                                mine.remove(each);
                            began[each] = has[each].toString();
                        }
                    } else {
                        for (const QString& each : parts)
                            if (call->args.contains(each))
                                has[each] = call->args[each];
                        mine.clear();
                    }
                    strip.take(textWith("v1", has, isAlong), {});
                }
                for (const QString& each : parts) {
                    const QString wanted = mine.value(each, has[each].toString());
                    if (in(each) != wanted &&
                        (mine.contains(each) || each != str("family") || fonts.contains(wanted)))
                        faults
                            << str("%1: %2 shows %3 not %4").arg(seed).arg(each, in(each), wanted) +
                                   log.join(u'|');
                }
                if (!faults.isEmpty() && faults.back().startsWith(QString::number(seed) + u':'))
                    break;
            }
        }
        QSettings().remove(str("draw"));
        for (const QString& each : faults)
            qInfo().noquote() << each;
        QVERIFY(faults.isEmpty());
    }

    // With the host: words that wait while the change of somebody else is undone and done again.
    void wordsWaitThroughUndoAndRedo() {
        for (const char* family : {"DejaVu Serif", "No Such Font 525"}) {
            doc::TextShape shape;
            shape.text = str("Hl");
            shape.family = str(family);
            shape.em = 20.0;
            const char* name = *family == 'D' ? "words.hbl" : "gone.hbl";
            makeFileOf(name, shape);
            MainWindow window(hosts());
            window.show();
            window.openProject(file(name));
            QVERIFY(shows(window, 0));
            QStringList messages;
            connect(window.project(0), &ProjectTab::said, &window,
                    [&](const QString& message) { messages << message; });
            auto& client = const_cast<ProjectClient&>(window.project(0)->client());
            ShapePanel* strip = stripFor(window);
            QVERIFY(strip && strip->shape());
            const doc::Id id = strip->shape()->id();
            auto* words = strip->findChild<QPlainTextEdit*>();
            auto* align = strip->findChild<QComboBox*>(str("align"));
            words->selectAll();
            QTest::keyClicks(words, str("Il"));
            const auto now = [&](const char* which, doc::TextAlign to) {
                return until([&] {
                    return strip->shape() && strip->shape()->lettering()->family == str(which) &&
                           strip->shape()->lettering()->align == to;
                });
            };
            using doc::TextAlign;
            const TextAlign first = strip->shape()->lettering()->align;
            QCOMPARE(run(client, "shape.text",
                         {{str("object"), id},
                          {str("family"), str("DejaVu Sans Mono")},
                          {str("style"), str("Book")},
                          {str("weight"), 400},
                          {str("italic"), false},
                          {str("align"), str("right")}}),
                     QString());
            QVERIFY(now("DejaVu Sans Mono", TextAlign::Right));
            QCOMPARE(align->currentData().toString(), str("right"));
            QCOMPARE(strip->call()->args, (QJsonObject{{str("text"), str("Il")}}));
            QCOMPARE(run(client, "project.undo"), QString());
            QVERIFY(now(family, first));
            QCOMPARE(align->currentData().toString(), doc::alignName(first));
            QCOMPARE(strip->call()->args.contains(str("family")),
                     str(family) != str("DejaVu Serif"));
            QCOMPARE(run(client, "project.redo"), QString());
            QVERIFY(now("DejaVu Sans Mono", TextAlign::Right));
            QCOMPARE(words->toPlainText(), str("Il"));
            QCOMPARE(strip->call()->args, (QJsonObject{{str("text"), str("Il")}}));
            QTest::keyClick(words, Qt::Key_Return, Qt::ControlModifier);
            QVERIFY(until([&] { return client.view()->revision == 4; }) || !messages.isEmpty());
            QTest::qWait(300);
            QCOMPARE(messages, QStringList());
            QVERIFY(now("DejaVu Sans Mono", TextAlign::Right));
            QCOMPARE(strip->shape()->lettering()->text, str("Il"));
            QVERIFY(!strip->call());
        }
    }

    // Another program changes the text, and the change of the person is sent before the window
    // knows of it. In the end the text has both.
    void changesThatCrossEachOther() {
        for (const bool isAlong : {false, true})
            for (const bool isTwice : {false, true}) {
                Workshop shop(1);
                QJsonObject args{{str("on"), str("l1")},
                                 {str("text"), str("Hl")},
                                 {str("family"), str("DejaVu Sans")},
                                 {str("style"), str("Book")},
                                 {str("weight"), 400},
                                 {str("italic"), false},
                                 {str("em"), 20}};
                if (isAlong) {
                    args[str("along")] = str("v1");
                } else {
                    args[str("at")] = QJsonArray{200, 200};
                }
                QVERIFY(shop.isDoneUnseen(isAlong ? "draw.curvetext" : "draw.text", args));
                QVERIFY(shop.settles());
                const doc::Id id = str("v2");
                QCOMPARE(run(shop.project(), "selection.set", {{str("ids"), QJsonArray{id}}}),
                         QString());
                action(shop.window, "Change Shape")->trigger();
                auto* strip = shop.window.project(0)->findChild<ShapePanel*>();
                QVERIFY(until([&] {
                    shop.agent->pump();
                    return strip->shape().has_value();
                }));
                auto* words = strip->findChild<QPlainTextEdit*>();
                auto* align = strip->findChild<QComboBox*>(str("align"));
                words->selectAll();
                QTest::keyClicks(words, str("Il"));
                align->setCurrentIndex(2);
                emit align->activated(2);
                const char* kind = isAlong ? "shape.curvetext" : "shape.text";
                QJsonObject theirs{
                    {str("object"), id},         {str("family"), str("DejaVu Serif")},
                    {str("style"), str("Bold")}, {str("weight"), 700},
                    {str("italic"), false},      {str("em"), 30}};
                if (isTwice) {
                    QVERIFY(shop.isDoneUnseen(kind, theirs));
                    theirs[str("em")] = 40;
                }
                QVERIFY(shop.isDoneUnseen(kind, theirs));
                int tries = 0;
                for (; tries < 4 && strip->call(); ++tries) {
                    QTest::keyClick(words, Qt::Key_Return, Qt::ControlModifier);
                    QVERIFY(shop.settles());
                    QTest::qWait(300);
                    shop.agent->pump();
                }
                const auto& now = *strip->shape()->lettering();
                QCOMPARE(now.text, str("Il"));
                QCOMPARE(now.align, doc::TextAlign::Right);
                QCOMPARE(now.family, str("DejaVu Serif"));
                QCOMPARE(now.weight, 700);
                QCOMPARE(strip->findChild<QLineEdit*>(str("size"))->text(),
                         str(isTwice ? "40" : "30"));
            }
    }

    // The person takes their change back, and somebody else has changed the same part meanwhile.
    void takenBackIsNoChangeAfterARefusal_data() {
        QTest::addColumn<QString>("part");
        QTest::addColumn<bool>("isSeenAgain");
        for (const char* part : {"text", "align", "family"})
            for (const bool isSeenAgain : {false, true})
                QTest::addRow("%s%s", part, isSeenAgain ? ", seen again" : "")
                    << str(part) << isSeenAgain;
    }
    void takenBackIsNoChangeAfterARefusal() {
        QFETCH(const QString, part);
        QFETCH(const bool, isSeenAgain);
        const QMap<QString, QStringList> values{
            {str("text"), {str("Hl"), str("Hlx"), str("Ab")}},
            {str("align"), {str("left"), str("right"), str("center")}},
            {str("family"), {str("DejaVu Sans"), str("DejaVu Serif"), str("DejaVu Sans Mono")}}};
        QJsonObject has{{str("family"), str("DejaVu Sans")}};
        ShapePanel strip;
        strip.take(textWith("v1", has, true), {});
        auto* side = strip.findChild<QComboBox*>(str("side"));
        const auto put = [&](const QString& value) {
            if (part == str("text"))
                return strip.findChild<QPlainTextEdit*>()->setPlainText(value);
            auto* box = strip.findChild<QComboBox*>(part);
            box->setCurrentIndex(part == str("family") ? box->findText(value)
                                                       : box->findData(value));
            emit box->activated(box->currentIndex());
        };
        side->setCurrentIndex(1);
        emit side->activated(1);
        put(values[part][1]);
        has[part] = values[part][2];
        strip.take(textWith("v1", has, true), {});
        put(values[part][0]);
        if (isSeenAgain) {
            has[str("em")] = 30;
            strip.take(textWith("v1", has, true), {});
        }
        const auto call = strip.call();
        QVERIFY(call);
        QCOMPARE(call->args, (QJsonObject{{str("side"), str("right")}}));
        strip.follow(*call);
        strip.takeBack();
        strip.take(textWith("v1", has, true), {});
        QVERIFY(strip.call());
        QCOMPARE(strip.call()->args, call->args);
    }

    // What was typed while a change was on its way, when that is refused.
    void typedWhileAChangeIsOnItsWay() {
        ShapePanel strip;
        strip.take(textWith("v1", {{str("family"), str("DejaVu Sans")}}), {});
        auto* words = strip.findChild<QPlainTextEdit*>();
        words->setPlainText(str("Il"));
        strip.follow(*strip.call());
        words->setPlainText(str("Il and more"));
        strip.takeBack();
        QCOMPARE(words->toPlainText(), str("Il and more"));
        QCOMPARE(strip.call()->args, (QJsonObject{{str("text"), str("Il and more")}}));
    }

    // Another shape is selected meanwhile, and somebody changes the first one.
    void waitsForItsShape() {
        ShapePanel strip;
        const QSignalSpy putOff(&strip, &ShapePanel::putOff);
        QJsonObject has{{str("family"), str("DejaVu Sans")}};
        strip.take(textWith("v1", has), {});
        auto* words = strip.findChild<QPlainTextEdit*>();
        auto* size = strip.findChild<QLineEdit*>(str("size"));
        auto* align = strip.findChild<QComboBox*>(str("align"));
        words->setPlainText(str("Il"));
        size->selectAll();
        size->insert(str("70"));
        strip.take(textWith("v2", has), {});
        QCOMPARE(putOff.size(), 1);
        QCOMPARE(words->toPlainText(), str("Hl"));
        QCOMPARE(size->text(), str("20"));
        QVERIFY(!strip.isTextChanged());
        QCOMPARE(strip.waitingWords(), QStringList{str("Il")});
        // Nothing was done to this one.
        strip.take(std::nullopt, {});
        QCOMPARE(putOff.size(), 1);
        has[str("align")] = str("center");
        has[str("text")] = str("Ab");
        strip.take(textWith("v1", has), {});
        QCOMPARE(words->toPlainText(), str("Il"));
        QCOMPARE(size->text(), str("70"));
        QCOMPARE(align->currentData().toString(), str("center"));
        QCOMPARE(strip.waitingWords(), QStringList{str("Il")});
        QCOMPARE(strip.waiting().parts(), QJsonArray{});
        // It is applied, so nothing waits any more.
        strip.follow(*strip.call());
        strip.take(textWith("v2", has), {});
        QCOMPARE(putOff.size(), 1);
        QCOMPARE(strip.waitingWords(), QStringList{});
    }

    // Each part on its own: what was touched since is newer than what was sent, the rest is not.
    void eachPartTypedSince() {
        ShapePanel strip;
        strip.take(textWith("v1", {{str("family"), str("DejaVu Sans")}}), {});
        auto* words = strip.findChild<QPlainTextEdit*>();
        auto* size = strip.findChild<QLineEdit*>(str("size"));
        auto* align = strip.findChild<QComboBox*>(str("align"));
        const auto type = [](QLineEdit* line, const char* number) {
            line->selectAll();
            line->insert(str(number));
        };
        words->setPlainText(str("Il"));
        type(size, "70");
        strip.follow(*strip.call());
        align->setCurrentIndex(align->findData(str("right")));
        emit align->activated(align->currentIndex());
        type(size, "8,");
        size->setCursorPosition(1);
        strip.takeBack();
        QCOMPARE(words->toPlainText(), str("Il"));
        QCOMPARE(align->currentData().toString(), str("right"));
        QCOMPARE(size->text(), str("8,"));
        QCOMPARE(size->cursorPosition(), 1);

        // Nothing since, and then back to what it was at first.
        type(size, "70");
        strip.follow(*strip.call());
        strip.takeBack();
        QCOMPARE(size->text(), str("70"));
        QCOMPARE(words->toPlainText(), str("Il"));
        QCOMPARE(align->currentData().toString(), str("right"));
        strip.follow(*strip.call());
        words->setPlainText(str("Hl"));
        words->moveCursor(QTextCursor::Start);
        strip.takeBack();
        QCOMPARE(words->toPlainText(), str("Hl"));
        QCOMPARE(words->textCursor().position(), 0);
        QVERIFY(!strip.call()->args.contains(str("text")));
    }

    // With the host, and a size that it refuses. The person has taken back what they did to the
    // words or the font, so those of the other program stay, and only the alignment is theirs.
    void takenBackInTheWindow_data() {
        QTest::addColumn<bool>("isFont");
        QTest::newRow("words") << false;
        QTest::newRow("font") << true;
    }
    void takenBackInTheWindow() {
        QFETCH(const bool, isFont);
        Workshop shop(0);
        ShapePanel* strip = nullptr;
        beginWithAText(shop, strip);
        QVERIFY(strip && strip->shape());
        auto* words = strip->findChild<QPlainTextEdit*>();
        auto* fonts = strip->findChild<QFontComboBox*>();
        const auto choose = [&](const QString& family) {
            fonts->setCurrentIndex(fonts->findText(family));
            emit fonts->activated(fonts->currentIndex());
        };
        auto* align = strip->findChild<QComboBox*>(str("align"));
        align->setCurrentIndex(align->findData(str("right")));
        emit align->activated(align->currentIndex());
        words->moveCursor(QTextCursor::End);
        if (isFont)
            choose(str("DejaVu Serif"));
        else
            QTest::keyClicks(words, str("x"));
        QVERIFY(strip->call());
        QVERIFY(shop.isDoneUnseen("shape.text", {{str("object"), str("v1")},
                                                 {str("text"), str("Ab")},
                                                 {str("family"), str("DejaVu Sans Mono")}}));
        QVERIFY(shop.settles());
        QVERIFY(until([&] { return strip->shape()->lettering()->text == str("Ab"); }));
        if (isFont)
            choose(str("DejaVu Sans"));
        else
            QTest::keyClick(words, Qt::Key_Backspace);
        QVERIFY(strip->call());
        QCOMPARE(strip->call()->args, (QJsonObject{{str("align"), str("right")}}));
        for (const char* size : {"2000000000", "40"}) {
            auto* line = strip->findChild<QLineEdit*>(str("size"));
            line->selectAll();
            QTest::keyClicks(line, str(size));
            QTest::keyClick(line, Qt::Key_Return);
            QVERIFY(shop.settles());
            QTest::qWait(300);
        }
        QCOMPARE(shop.messages.size(), 1);
        QCOMPARE(strip->findChild<QLineEdit*>(str("size"))->text(), str("40"));
        QCOMPARE(strip->shape()->lettering()->align, doc::TextAlign::Right);
        QCOMPARE(strip->shape()->lettering()->text, str("Ab"));
        QCOMPARE(strip->shape()->lettering()->family, str("DejaVu Sans Mono"));
    }

    // The same size, and the person goes on writing before the answer is there.
    void wordsWrittenBeforeARefusal() {
        Workshop shop(0);
        ShapePanel* strip = nullptr;
        beginWithAText(shop, strip);
        QVERIFY(strip && strip->shape());
        auto* words = strip->findChild<QPlainTextEdit*>();
        auto* line = strip->findChild<QLineEdit*>(str("size"));
        line->selectAll();
        QTest::keyClicks(line, str("2000000000"));
        QTest::keyClick(line, Qt::Key_Return);
        words->moveCursor(QTextCursor::End);
        QTest::keyClicks(words, str(" and more"));
        QCOMPARE(words->toPlainText(), str("Hl and more"));
        QVERIFY(until([&] { return shop.messages.size() == 1; }));
        QVERIFY(shop.settles());
        QCOMPARE(words->toPlainText(), str("Hl and more"));
    }
    static void beginWithAText(Workshop& shop, ShapePanel*& strip) {
        QVERIFY(shop.isDoneUnseen("draw.text", {{str("on"), str("l1")},
                                                {str("text"), str("Hl")},
                                                {str("family"), str("DejaVu Sans")},
                                                {str("em"), 20},
                                                {str("at"), QJsonArray{200, 200}}}));
        QVERIFY(shop.settles());
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Change Shape")->trigger();
        strip = shop.window.project(0)->findChild<ShapePanel*>();
        QVERIFY(until([&] {
            shop.agent->pump();
            return strip->shape().has_value();
        }));
    }

    // Words that nobody has applied, and then the text is no longer selected or the strip is left.
    // Kept, or at least named in a message.
    void wordsAreNotLostWithTheSelection_data() {
        QTest::addColumn<QString>("way");
        QTest::newRow("another program") << str("other");
        QTest::newRow("Escape") << str("escape");
        QTest::newRow("a click beside it") << str("click");
    }
    void wordsAreNotLostWithTheSelection() {
        QFETCH(const QString, way);
        Workshop shop(0);
        ShapePanel* strip = nullptr;
        beginWithAText(shop, strip);
        QVERIFY(strip && strip->shape());
        auto* words = strip->findChild<QPlainTextEdit*>();
        words->selectAll();
        QTest::keyClicks(words, str("Long words"));
        QCOMPARE(words->toPlainText(), str("Long words"));
        if (way == str("other"))
            shop.agent->command("selection.set", {{str("ids"), QJsonArray{}}});
        else if (way == str("escape"))
            QTest::keyClick(words, Qt::Key_Escape);
        else
            shop.click({500, 20});
        QTest::qWait(500);
        shop.agent->pump();
        action(shop.window, "Select All")->trigger();
        if (way == str("escape"))
            action(shop.window, "Change Shape")->trigger();
        QTest::qWait(500);
        strip = shop.window.project(0)->findChild<ShapePanel*>();
        QVERIFY(strip && strip->shape());
        QVERIFY(!shop.messages.isEmpty() ||
                strip->findChild<QPlainTextEdit*>()->toPlainText() == str("Long words"));
    }

    // Three texts, and what was typed about each waits until it is selected again, whatever others
    // do to it meanwhile. A refusal may come while another one is selected.
    void eachTextKeepsWhatIsTyped() {
        const QStringList fonts{str("DejaVu Sans"), str("DejaVu Serif"), str("DejaVu Sans Mono")};
        for (const QString& each : fonts)
            if (!QFontDatabase::families().contains(each))
                QSKIP("needs these fonts");
        const QMap<QString, QStringList> values{
            {str("text"), {str("Hl"), str("Ab"), str("Il")}},
            {str("align"), {str("left"), str("center"), str("right")}},
            {str("family"), fonts},
            {str("em"), {str("20"), str("30"), str("40")}}};
        const QStringList parts = values.keys();
        QStringList faults;
        for (quint32 seed = 1; seed <= 200 && faults.size() < 4; ++seed) {
            QRandomGenerator any(seed);
            const auto one = [&](const QStringList& of) { return of[any.bounded(of.size())]; };
            QMap<int, QMap<QString, QString>> has, mine;
            for (int which = 0; which < 3; ++which)
                for (const QString& part : parts)
                    has[which][part] = values[part].front();
            const auto shape = [&](int which) {
                QJsonObject all;
                for (const QString& part : parts)
                    all[part] = part == str("em") ? QJsonValue(has[which][part].toDouble())
                                                  : QJsonValue(has[which][part]);
                return textWith(qPrintable(str("v%1").arg(which)), all);
            };
            ShapePanel strip;
            int at = 0;
            strip.take(shape(at), {});
            auto* words = strip.findChild<QPlainTextEdit*>();
            auto* family = strip.findChild<QFontComboBox*>();
            auto* align = strip.findChild<QComboBox*>(str("align"));
            auto* size = strip.findChild<QLineEdit*>(str("size"));
            const auto in = [&](const QString& part) {
                return part == str("text")     ? words->toPlainText()
                       : part == str("family") ? family->currentFont().family()
                       : part == str("em")     ? size->text()
                                               : align->currentData().toString();
            };
            QStringList log;
            for (int step = 0; step < 25; ++step) {
                const QString part = one(parts);
                const int what = any.bounded(10);
                if (what < 4 && at >= 0) {
                    const QString value = one(values[part]);
                    if (value == in(part) || value == has[at][part])
                        continue;
                    log << str("mine %1 %2").arg(part, value);
                    if (part == str("text")) {
                        words->setPlainText(value);
                    } else if (part == str("em")) {
                        size->selectAll();
                        size->insert(value);
                    } else {
                        auto* box = part == str("family") ? family : align;
                        box->setCurrentIndex(part == str("family") ? box->findText(value)
                                                                   : box->findData(value));
                        emit box->activated(box->currentIndex());
                    }
                    mine[at][part] = value;
                } else if (what < 6) {
                    // Not to what the person has, or to what they began with: another test.
                    const int which = any.bounded(3);
                    const QString value = one(values[part]);
                    if (mine[which].contains(part))
                        continue;
                    has[which][part] = value;
                    log << str("others v%1 %2 %3").arg(which).arg(part, value);
                    if (which == at)
                        strip.take(shape(at), {});
                } else if (what < 9) {
                    at = any.bounded(4) - 1;
                    log << str("at %1").arg(at);
                    strip.take(at < 0 ? std::nullopt : shape(at), {});
                } else if (at >= 0) {
                    const auto call = strip.call();
                    if (call.has_value() == mine[at].isEmpty())
                        faults << str("%1: call ").arg(seed) + log.join(u'|');
                    if (!call)
                        continue;
                    strip.follow(*call);
                    if (any.bounded(2)) {
                        log << str("refused");
                        strip.takeBack();
                    } else {
                        log << str("done");
                        for (const QString& each : parts)
                            has[at][each] = mine[at].value(each, has[at][each]);
                        mine[at].clear();
                    }
                    strip.take(shape(at), {});
                }
                if (at < 0)
                    continue;
                for (const QString& each : parts)
                    if (in(each) != mine[at].value(each, has[at][each]))
                        faults
                            << str("%1: v%2 %3 shows %4 ").arg(seed).arg(at).arg(each, in(each)) +
                                   log.join(u'|');
                qsizetype waiting = 0;
                for (const auto& each : std::as_const(mine))
                    waiting += each.contains(str("text"));
                if (strip.waitingWords().size() != waiting)
                    faults << str("%1: words ").arg(seed) + log.join(u'|');
                if (faults.size() > 3)
                    break;
            }
        }
        for (const QString& each : std::as_const(faults))
            qInfo().noquote() << each;
        QVERIFY(faults.isEmpty());
    }

    // The number of a rectangle and the words of a text wait, and nobody has chosen to lose either.
    void numbersBesideWaitingWords_data() {
        QTest::addColumn<QString>("way");
        for (const char* way : {"Escape", "another tool", "the host is killed"})
            QTest::newRow(way) << str(way);
    }
    void numbersBesideWaitingWords() {
        QFETCH(const QString, way);
        Workshop shop(1);
        const ShapeStrip strip{shop};
        waitWithNumberAndWords(shop, strip);
        QVERIFY(strip.panel() && strip.panel()->isTextChanged());
        QVERIFY(strip.panel()->waiting().isAnyButWords());
        shop.messages.clear();
        if (way == str("the host is killed"))
            QVERIFY(killHost(shop.window.project(0)));
        else if (way == str("Escape"))
            QTest::keyClick(strip.panel()->findChild<QPlainTextEdit*>(), Qt::Key_Escape);
        else
            action(shop.window, "Rectangle")->trigger();
        QTest::qWait(200);
        const QString all = shop.messages.join(u' ');
        QVERIFY2(all.contains(way == str("the host is killed") ? str("missing")
                                                               : str("not applied yet")),
                 qPrintable(all));
        if (way == str("the host is killed"))
            return;
        // Nothing was left out. It is there again, as the message says.
        QVERIFY(all.contains(str("kept for the text tool")));
        action(shop.window, "Change Shape")->trigger();
        shop.agent->command("selection.set", obj({{"ids", QJsonArray{str("v1")}}}));
        QVERIFY(strip.becomes("Rectangle width 7 height 30 radius 0"));
    }
    static void waitWithNumberAndWords(Workshop& shop, const ShapeStrip& strip) {
        QVERIFY(shop.isDoneUnseen("draw.text", {{str("on"), str("l1")},
                                                {str("text"), str("Hl")},
                                                {str("family"), str("DejaVu Sans")},
                                                {str("em"), 20},
                                                {str("at"), QJsonArray{200, 200}}}));
        QVERIFY(shop.settles());
        action(shop.window, "Change Shape")->trigger();
        shop.click({10, 20});
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        strip.type("width", "7");
        shop.agent->command("selection.set", obj({{"ids", QJsonArray{str("v2")}}}));
        QVERIFY(until([&] {
            shop.agent->pump();
            return strip.panel()->shape() && strip.panel()->shape()->id() == str("v2");
        }));
        auto* words = strip.panel()->findChild<QPlainTextEdit*>();
        words->selectAll();
        QTest::keyClicks(words, str("Long words"));
    }

    // The message has said that it is there again when the shape is selected.
    void numbersOfAnotherShapeAfterTheStrip_data() {
        QTest::addColumn<bool>("isTool");
        QTest::newRow("Escape") << false;
        QTest::newRow("another tool and back") << true;
    }
    void numbersOfAnotherShapeAfterTheStrip() {
        QFETCH(const bool, isTool);
        Workshop shop(2);
        const ShapeStrip strip{shop};
        action(shop.window, "Change Shape")->trigger();
        shop.click({10, 20});
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        strip.type("width", "7");
        shop.click({110, 20});
        QVERIFY(until([&] { return strip.panel()->shape()->id() == str("v2"); }));
        QVERIFY(shop.messages.join(u' ').contains(str("there again")));
        if (isTool)
            action(shop.window, "Rectangle")->trigger();
        else
            QTest::keyClick(&strip.field("width"), Qt::Key_Escape);
        action(shop.window, "Change Shape")->trigger();
        QVERIFY(until([&] { return strip.panel() != nullptr; }));
        shop.agent->command("selection.set", obj({{"ids", QJsonArray{str("v1")}}}));
        QVERIFY(until([&] {
            shop.agent->pump();
            return strip.panel()->shape() && strip.panel()->shape()->id() == str("v1");
        }));
        QCOMPARE(strip.shows(), str("Rectangle width 7 height 30 radius 0"));
    }

    // Another tool is no word about the number in the strip. Escape is one.
    void numberOfTheShownShapeAfterTheStrip_data() {
        QTest::addColumn<bool>("isTool");
        QTest::newRow("Escape") << false;
        QTest::newRow("another tool") << true;
    }
    void numberOfTheShownShapeAfterTheStrip() {
        QFETCH(const bool, isTool);
        Workshop shop(1);
        const ShapeStrip strip{shop};
        action(shop.window, "Change Shape")->trigger();
        shop.click({10, 20});
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        strip.type("width", "7");
        if (isTool)
            action(shop.window, "Rectangle")->trigger();
        else
            QTest::keyClick(&strip.field("width"), Qt::Key_Escape);
        QCOMPARE(shop.messages.join(u' ').contains(str("there again")), isTool);
        action(shop.window, "Change Shape")->trigger();
        shop.agent->command("selection.set", obj({{"ids", QJsonArray{str("v1")}}}));
        QVERIFY(strip.becomes(isTool ? "Rectangle width 7 height 30 radius 0"
                                     : "Rectangle width 50 height 30 radius 0"));
    }

    // The strip is closed before the answer comes.
    void refusedAfterTheStripWasLeft() {
        Workshop shop(1);
        const ShapeStrip strip{shop};
        action(shop.window, "Change Shape")->trigger();
        shop.click({10, 20});
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        strip.enter("width", "2000000000");
        QTest::keyClick(&strip.field("width"), Qt::Key_Escape);
        QVERIFY(until([&] {
            shop.agent->pump();
            return shop.messages.size() == 1;
        }));
        QVERIFY(shop.messages.front().contains(str("there again")));
        action(shop.window, "Change Shape")->trigger();
        shop.agent->command("selection.set", obj({{"ids", QJsonArray{str("v1")}}}));
        QVERIFY(strip.becomes("Rectangle width 2000000000 height 30 radius 0"));
    }

    // The number waits without the strip, and something is being drawn as well. The question is
    // about both.
    void closesWithANumberAndADrawing() {
        Workshop shop(1);
        const ShapeStrip strip{shop};
        action(shop.window, "Change Shape")->trigger();
        shop.click({10, 20});
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        strip.type("width", "7");
        action(shop.window, "Line")->trigger();
        shop.click({100, 100});
        shop.click({150, 100}); // a first point alone is not asked about
        QVERIFY(
            shop.isDoneUnseen("project.save-as", obj({{"path", m_dir->filePath(str("d.hbl"))}})));
        QVERIFY(shop.settles());
        shop.agent.reset();
        action(shop.window, "Close Project")->trigger();
        QVERIFY(until([&] { return question(shop.window) != nullptr; }));
        const QString asked = question(shop.window)->text();
        QVERIFY2(asked.contains(str("typed about a shape")), qPrintable(asked));
        QVERIFY2(asked.contains(str("drawing")), qPrintable(asked));
    }

    // It is still there, in a group, and an Undo or Ungroup brings it back to the picture.
    void closesWithANumberInAGroup() {
        Workshop shop(2);
        const ShapeStrip strip{shop};
        action(shop.window, "Change Shape")->trigger();
        shop.click({10, 20});
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        strip.type("width", "7");
        action(shop.window, "Select All")->trigger();
        QVERIFY(until([&] { return strip.shows() == str("nothing"); }));
        action(shop.window, "Group")->trigger();
        QVERIFY(until([&] { return objectsIn(shop.project()) == 1; }));
        QVERIFY(shop.settles());
        QVERIFY(
            shop.isDoneUnseen("project.save-as", obj({{"path", m_dir->filePath(str("g.hbl"))}})));
        QVERIFY(shop.settles());
        shop.agent.reset();
        action(shop.window, "Close Project")->trigger();
        QVERIFY(until([&] { return !shop.window.project(0) || question(shop.window); }));
        QVERIFY(shop.window.project(0));
        QVERIFY(question(shop.window)->text().contains(str("typed about a shape")));
    }

    // Typed over with the number that it had: nothing waits, and nobody is told or asked.
    void theSameNumberDoesNotWait() {
        ShapePanel strip;
        const QSignalSpy putOff(&strip, &ShapePanel::putOff);
        const QJsonObject has{{str("family"), str("DejaVu Sans")}};
        strip.take(textWith("v1", has), {});
        auto* size = strip.findChild<QLineEdit*>(str("size"));
        size->selectAll();
        size->insert(str("7"));
        size->selectAll();
        size->insert(str("20"));
        QVERIFY(!strip.call());
        strip.take(textWith("v2", has), {});
        QCOMPARE(putOff.size(), 0);
        QVERIFY(strip.waiting().isEmpty());
    }

    // A circle that somebody stretches is an ellipse, which has other fields. Undo brings both
    // back.
    void numberOfAStretchedCircle() {
        Workshop shop(0);
        const ShapeStrip strip{shop};
        const QJsonObject circle{
            {str("on"), str("l1")}, {str("centre"), QJsonArray{100, 100}}, {str("radius"), 20}};
        QVERIFY(shop.isDoneUnseen("draw.circle", circle));
        QVERIFY(shop.settles());
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Change Shape")->trigger();
        QVERIFY(strip.becomes("Circle diameter 40"));
        strip.type("diameter", "7");
        QVERIFY(shop.isDoneUnseen("transform.scale", obj({{"objects", "v1"}, {"x", 2}, {"y", 1}})));
        QVERIFY(strip.becomes("Ellipse width 80 height 40"));
        QVERIFY(shop.messages.join(u' ').contains(str("another kind of shape")));
        // What is typed about the ellipse does not take its place.
        strip.type("width", "9");
        QVERIFY(shop.isDoneUnseen("project.undo", {}));
        QVERIFY(strip.becomes("Circle diameter 7"));
        QVERIFY(strip.canApply());
    }

    // The refusal comes when another shape is selected already.
    void refusedWhileAnotherIsSelected() {
        Workshop shop(2);
        const ShapeStrip strip{shop};
        action(shop.window, "Change Shape")->trigger();
        shop.click({10, 20});
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        strip.enter("width", "2000000000");
        shop.click({110, 20});
        QVERIFY(until([&] {
            shop.agent->pump();
            return shop.messages.size() == 1;
        }));
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        shop.click({10, 20});
        QVERIFY(until([&] { return strip.panel()->shape()->id() == str("v1"); }));
        QVERIFY(shop.settles());
        QCOMPARE(strip.shows(), str("Rectangle width 2000000000 height 30 radius 0"));
    }

    // The newer words are in the strip, so the older ones are not kept a second time.
    void newerWordsAreKeptOnce() {
        Workshop shop(0);
        ShapePanel* strip = nullptr;
        beginWithAText(shop, strip);
        QVERIFY(strip && strip->shape());
        auto* words = strip->findChild<QPlainTextEdit*>();
        auto* line = strip->findChild<QLineEdit*>(str("size"));
        words->selectAll();
        QTest::keyClicks(words, str("Il"));
        line->selectAll();
        QTest::keyClicks(line, str("2000000000"));
        QTest::keyClick(line, Qt::Key_Return);
        words->moveCursor(QTextCursor::End);
        QTest::keyClicks(words, str(" and more"));
        QVERIFY(until([&] { return shop.messages.size() == 1; }));
        QVERIFY(shop.settles());
        QCOMPARE(words->toPlainText(), str("Il and more"));
        QVERIFY2(!shop.messages.front().contains(str("kept for the text tool")),
                 qPrintable(shop.messages.front()));
    }

    // Deleted by somebody else and brought back by Undo, or grouped and taken apart again.
    void waitsForAShapeThatWasGone_data() {
        QTest::addColumn<bool>("isGroup");
        QTest::newRow("deleted") << false;
        QTest::newRow("grouped") << true;
    }
    void waitsForAShapeThatWasGone() {
        QFETCH(const bool, isGroup);
        Workshop shop(2);
        const ShapeStrip strip{shop};
        action(shop.window, "Change Shape")->trigger();
        shop.click({10, 20});
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        strip.type("width", "7");
        const std::size_t before = objectsIn(shop.project());
        if (isGroup)
            QVERIFY(shop.isDoneUnseen("arrange.group", obj({{"objects", "v1 v2"}})));
        else
            QVERIFY(shop.isDoneUnseen("arrange.delete", obj({{"objects", "v1"}})));
        QVERIFY(strip.becomes("nothing"));
        QVERIFY(shop.isDoneUnseen("project.undo", {}));
        QVERIFY(until([&] {
            shop.agent->pump();
            return objectsIn(shop.project()) == before;
        }));
        QVERIFY(shop.settles());
        shop.agent->command("selection.set", obj({{"ids", QJsonArray{str("v1")}}}));
        QVERIFY(strip.becomes("Rectangle width 7 height 30 radius 0"));
    }

    // Both are there again with the text tool, one after the other.
    void waitingWordsAfterTheHostIsGone() {
        Workshop shop(0);
        const ShapeStrip strip{shop};
        for (int i = 0; i < 2; ++i)
            QVERIFY(shop.isDoneUnseen("draw.text", {{str("on"), str("l1")},
                                                    {str("text"), str("Hl")},
                                                    {str("family"), str("DejaVu Sans")},
                                                    {str("em"), 20},
                                                    {str("at"), QJsonArray{200, 100 + 100 * i}}}));
        QVERIFY(shop.settles());
        action(shop.window, "Change Shape")->trigger();
        for (const char* id : {"v1", "v2"}) {
            shop.agent->command("selection.set", obj({{"ids", QJsonArray{str(id)}}}));
            QVERIFY(until([&] {
                shop.agent->pump();
                return strip.panel()->shape() && strip.panel()->shape()->id() == str(id);
            }));
            auto* words = strip.panel()->findChild<QPlainTextEdit*>();
            words->selectAll();
            QTest::keyClicks(words, str("Words of ") + str(id));
        }
        ProjectTab* tab = shop.window.project(0);
        QVERIFY(killHost(tab));
        QVERIFY(press(tab, "Reopen"));
        QVERIFY(shows(shop.window, 0));
        action(shop.window, "Text")->trigger();
        auto* box = tab->findChild<LetteringBox*>();
        QVERIFY(box);
        auto* words = box->findChild<QPlainTextEdit*>();
        QCOMPARE(words->toPlainText(), str("Words of v2"));
        shop.click({300, 300});
        QVERIFY(until([&] { return words->toPlainText() == str("Words of v1"); }));
    }

    // By the keyboard and the button in the window, which leaves the keyboard in the box.
    void typedFontTriedAgainInTheWindow() {
        const QString alias = str("Sans Serif");
        if (!QFontDatabase::families().contains(alias) || QFontInfo(QFont(alias)).family() == alias)
            QSKIP("needs a name in the list that only stands for a font");
        QSettings().remove(str("draw"));
        doc::TextShape gone;
        gone.text = str("Hl");
        gone.family = str("No Such Font 525");
        gone.em = 20.0;
        makeFileOf("gone.hbl", gone);
        MainWindow window(hosts());
        window.resize(1200, 800);
        window.show();
        window.openProject(file("gone.hbl"));
        QVERIFY(shows(window, 0));
        QStringList messages;
        connect(window.project(0), &ProjectTab::said, &window,
                [&](const QString& message) { messages << message; });
        auto& client = const_cast<ProjectClient&>(window.project(0)->client());
        ShapePanel* strip = stripFor(window);
        QVERIFY(strip && strip->shape());
        auto* fonts = strip->findChild<QFontComboBox*>();
        auto* apply = strip->findChild<QPushButton*>(str("apply"));
        fonts->lineEdit()->setFocus();
        fonts->lineEdit()->selectAll();
        QTest::keyClicks(fonts->lineEdit(), alias);
        QCOMPARE(fonts->currentFont().family(), alias);
        const doc::Id id = strip->shape()->id();
        const auto pressAndBeRefused = [&](int n) {
            QTest::mouseClick(apply, Qt::LeftButton);
            return until([&] { return messages.size() == n; });
        };
        QVERIFY(apply->isEnabled());
        QVERIFY(pressAndBeRefused(1));
        QVERIFY(until([&] { return apply->isEnabled(); }));
        QCOMPARE(fonts->currentFont().family(), alias);
        // Moved meanwhile.
        const std::int64_t before = client.view()->revision;
        QCOMPARE(
            run(client, "transform.move", {{str("objects"), id}, {str("by"), QJsonArray{5, 0}}}),
            QString());
        QVERIFY(until([&] { return client.view()->revision > before; }));
        // The button works again once the numbers of the moved text are known.
        QVERIFY(until([&] {
            messages.clear();
            QTest::mouseClick(apply, Qt::LeftButton);
            (void)until([&] { return !messages.isEmpty(); });
            return !messages.value(0).contains(str("still being worked out"));
        }));
        QVERIFY(until([&] { return apply->isEnabled(); }));
        QCOMPARE(strip->shape()->lettering()->family, str("No Such Font 525"));
    }

    // Whatever the commands draw is shown as installed.
    void obliqueStyleOfEveryFont() {
        QSettings().remove(str("draw"));
        LetteringBox box(false);
        int tried = 0;
        QStringList lost;
        for (const QString& family : QFontDatabase::families()) {
            if (!QFontDatabase::isScalable(family))
                continue;
            for (const QString& style : QFontDatabase::styles(family)) {
                if (QFontDatabase::font(family, style, 10).style() != QFont::StyleOblique)
                    continue;
                doc::TextShape shape;
                shape.text = str("H");
                shape.family = family;
                shape.weight = std::clamp(QFontDatabase::weight(family, style), 1, 1000);
                shape.italic = true;
                shape.em = 10.0;
                if (!hobel::text::outlineOf(shape))
                    continue;
                ++tried;
                if (!box.show({shape.text, family, {}, shape.weight, true}))
                    lost << str("%1 %2").arg(family).arg(shape.weight);
            }
        }
        if (tried == 0)
            QSKIP("needs a font with an oblique style");
        QVERIFY2(lost.isEmpty(), qPrintable(lost.join(u'\n')));
    }

    void halfACharacter_data() {
        QTest::addColumn<QString>("words");
        QTest::addColumn<bool>("isWhole");
        const QChar high(0xd835), low(0xdd38);
        QTest::newRow("first half") << str("a") + high + str("b") << false;
        QTest::newRow("second half") << str("a") + low + str("b") << false;
        QTest::newRow("at the end") << str("ab") + high << false;
        QTest::newRow("wrong order") << str("a") + low + high << false;
        QTest::newRow("whole") << str("a") + high + low << true;
    }
    // Refused before the click, also along a line.
    void halfACharacter() {
        QFETCH(const QString, words);
        QFETCH(const bool, isWhole);
        QSettings().remove(str("draw"));
        const QString family = str("DejaVu Sans");
        if (!QFontDatabase::families().contains(family))
            QSKIP("needs a font with many scripts");
        Workshop shop(0);
        QCOMPARE(run(shop.project(), "draw.arc",
                     {{str("on"), layerIds(shop)[0]},
                      {str("centre"), QJsonArray{300, 100}},
                      {str("radius"), 200},
                      {str("start"), 0},
                      {str("sweep"), 180}}),
                 QString());
        QVERIFY(hasObjects(shop, 1) && shop.settles());
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        for (const int place : {0, 1}) {
            writing.choose("place", place);
            writing.box<QFontComboBox>("family").setCurrentFont(QFont(family));
            writing.text().setPlainText(words);
            shop.go({300, 300});
            if (isWhole) {
                QVERIFY2(writing.hasLetters(), qPrintable(writing.strip.hint()));
                continue;
            }
            QVERIFY(until([&] { return !shop.canvas().drawing()->why().isEmpty(); }));
            QVERIFY2(shop.canvas().drawing()->why().contains(str("half a character")),
                     qPrintable(shop.canvas().drawing()->why()));
            QVERIFY(!shop.canvas().drawing()->letters());
        }
    }

    // Several makers can have a family of one name. A text that leaves the maker out has a font
    // if the commands find one, whichever of them has its weight.
    void fontWithoutItsMaker() {
        LetteringBox box(false);
        int tried = 0;
        QStringList lost;
        for (const QString& family : QFontDatabase::families()) {
            const qsizetype maker = family.endsWith(u']') ? family.lastIndexOf(str(" [")) : -1;
            if (maker < 1 || !QFontDatabase::isScalable(family))
                continue;
            for (const QString& style : QFontDatabase::styles(family)) {
                doc::TextShape shape;
                shape.text = str("H");
                shape.family = family.first(maker);
                shape.weight = std::clamp(QFontDatabase::weight(family, style), 1, 1000);
                shape.italic = QFontDatabase::italic(family, style);
                shape.em = 10.0;
                if (!hobel::text::outlineOf(shape))
                    continue;
                ++tried;
                if (!box.show({shape.text, shape.family, {}, shape.weight, shape.italic}))
                    lost << str("%1 %2 %3")
                                .arg(shape.family)
                                .arg(shape.weight)
                                .arg(shape.italic ? str("italic") : str("upright"));
            }
        }
        if (tried == 0)
            QSKIP("No family of several makers is installed here.");
        lost.removeDuplicates();
        QVERIFY2(lost.isEmpty(), qPrintable(lost.join(str(", "))));
    }

    // Chosen in place of a missing one, it lasts until it is applied or another text is shown.
    void howLongAChosenFontLasts() {
        const auto numbers = [](const char* id, double em) {
            QString why;
            return ShapeNumbers::of(
                obj({{"id", str(id)},
                     {"kind", str("text")},
                     {"shape", obj({{"text", str("Hl")},
                                    {"family", str("No Such Font 525")},
                                    {"style", QString()},
                                    {"weight", 400},
                                    {"italic", false},
                                    {"em", em},
                                    {"align", str("left")},
                                    {"letter_spacing", 0},
                                    {"line_spacing", 1.2},
                                    {"x", 0},
                                    {"y", 0},
                                    {"matrix", QJsonArray{1, 0, 0, 1, 0, 0}}})}}),
                why);
        };
        ShapePanel strip;
        strip.take(numbers("v1", 20), {});
        QVERIFY(strip.shape());
        auto* styles = strip.findChild<QComboBox*>(str("style"));
        QVERIFY(styles);
        QVERIFY(!strip.call());
        emit styles->activated(styles->currentIndex());
        QVERIFY(strip.call());
        // Another program changes the same text.
        strip.take(numbers("v1", 30), {});
        QVERIFY(strip.call());
        QCOMPARE(strip.call()->args.size(), 4);
        // Refused twice.
        for (int i = 0; i < 2; ++i) {
            strip.follow(*strip.call());
            QVERIFY(!strip.call());
            strip.takeBack();
            QVERIFY(strip.call());
        }
        // Another text whose font is missing, and the first one again.
        strip.take(numbers("v2", 20), {});
        QVERIFY(!strip.call());
        strip.take(numbers("v1", 30), {});
        QVERIFY(strip.call());
        // Nothing selected in between.
        emit styles->activated(styles->currentIndex());
        strip.take(std::nullopt, str("None"));
        QVERIFY(!strip.call());
        strip.take(numbers("v1", 30), {});
        QVERIFY(strip.call());
        // Applied, and an Undo brings the missing font back.
        emit styles->activated(styles->currentIndex());
        const auto done = strip.call();
        QVERIFY(done);
        strip.follow(*done);
        strip.take(strip.shape()->after(*done), {});
        QVERIFY(!strip.call());
        strip.takeBack();
        QVERIFY(!strip.call());
        strip.take(numbers("v1", 30), {});
        QVERIFY(!strip.call());
        QVERIFY(strip.findChild<QLabel*>(str("hint"))->text().contains(str("not installed")));
    }

    // No change of these is possible, so the strip says so before a person types one.
    void shapesOfANewerVersion_data() {
        QTest::addColumn<int>("kind");
        QTest::newRow("kind") << 0;
        QTest::newRow("member") << 1;
        QTest::newRow("value") << 2;
    }
    void shapesOfANewerVersion() {
        QFETCH(int, kind);
        if (kind == 0) {
            makeFileOf("newer.hbl", doc::UnknownShape{str("gear"), {}, false});
        } else if (kind == 1) {
            makeFileOf("newer.hbl", doc::RectangleShape{10, 10, 30, 30, 0},
                       {{str("bulge"), QByteArray("1")}});
        } else {
            const auto member = [](const char* name, const char* json) {
                return doc::Member{str(name), QByteArray(json)};
            };
            makeFileOf(
                "newer.hbl",
                doc::UnknownShape{str("text"),
                                  {member("text", "\"Hl\""), member("family", "\"DejaVu Sans\""),
                                   member("style", "\"\""), member("weight", "400"),
                                   member("italic", "false"), member("em", "20"),
                                   member("align", "\"justify\""), member("letter_spacing", "0"),
                                   member("line_spacing", "1.2"), member("x", "10"),
                                   member("y", "10"), member("matrix", "[1,0,0,1,0,0]")},
                                  true});
        }
        MainWindow window(hosts());
        window.show();
        window.openProject(file("newer.hbl"));
        QVERIFY(shows(window, 0));
        ShapePanel* strip = stripFor(window);
        QVERIFY(strip);
        const QString hint = strip->findChild<QLabel*>(str("hint"))->text();
        QVERIFY2(!strip->shape(), qPrintable(hint));
        QVERIFY2(hint.contains(str("newer version")), qPrintable(hint));
    }

    // F2 in the lists is for their names, as their menus say.
    void renamesInTheListsWithF2() {
        Workshop shop(1);
        const Lists lists{shop};
        const ShapeStrip strip{shop};
        for (const char* which : {"layers", "sheets"}) {
            lists.choose(which, 0);
            lists.list(which).setFocus();
            QTest::keyClick(&lists.list(which), Qt::Key_F2);
            QVERIFY2(!strip.panel(), which);
            auto* name = lists.list(which).findChild<QLineEdit*>();
            QVERIFY2(name, which);
            // Again while it is typed.
            QTest::keyClick(name, Qt::Key_F2);
            QVERIFY2(!strip.panel(), which);
            QVERIFY2(lists.list(which).findChild<QLineEdit*>(), which);
            lists.type(which, "Other");
        }
    }

    void returnTwiceIsOneChange() {
        Workshop shop(1);
        const ShapeStrip strip{shop};
        shop.click({10, 20});
        action(shop.window, "Change Shape")->trigger();
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        const auto before = shop.project().view()->revision;
        strip.enter("width", "80");
        QTest::keyClick(&strip.field("width"), Qt::Key_Return);
        QTest::keyClick(&strip.field("width"), Qt::Key_Return);
        QVERIFY(strip.brings("10.00,10.00 90.00,40.00"));
        QCOMPARE(shop.project().view()->revision, before + 1);
        // Two different ones, the second before the answer to the first.
        strip.enter("width", "70");
        strip.enter("height", "20");
        QVERIFY(until([&] {
            shop.agent->pump();
            strip.enter("height", "20");
            return frameOf(shop, 0) == str("10.00,10.00 80.00,30.00");
        }));
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, before + 3);
    }

    // Another program was faster, and the window has not read of it yet.
    void numbersOfAShapeThatIsGone() {
        Workshop shop(2);
        const ShapeStrip strip{shop};
        shop.click({10, 20});
        action(shop.window, "Change Shape")->trigger();
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        QVERIFY(shop.isDoneUnseen("arrange.delete", obj({{"objects", str("v1")}})));
        strip.enter("width", "80");
        QVERIFY(strip.becomes("nothing"));
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
        QCOMPARE(shop.messages.size(), 1);
        // Nothing of it lands in the next one.
        shop.click({110, 20});
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        QVERIFY(!strip.canApply());

        QVERIFY(shop.isDoneUnseen("shape.rectangle", obj({{"object", str("v2")}, {"width", 60}})));
        strip.enter("width", "80");
        QVERIFY(shop.settles());
        QVERIFY(strip.becomes("Rectangle width 80 height 30 radius 0"));
        QCOMPARE(frameOf(shop, 0), strip.canApply() ? str("110.00,10.00 170.00,40.00")
                                                    : str("110.00,10.00 190.00,40.00"));
    }

    void lockedWhileTyping() {
        Workshop shop(1);
        const ShapeStrip strip{shop};
        shop.click({10, 20});
        action(shop.window, "Change Shape")->trigger();
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        strip.type("width", "80");
        QVERIFY(shop.isDoneUnseen("layer.lock", obj({{"id", str("l1")}, {"locked", true}})));
        QTest::keyClick(&strip.field("width"), Qt::Key_Return);
        QVERIFY(until([&] {
            shop.agent->pump();
            return !shop.messages.isEmpty();
        }));
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 60.00,40.00"));
    }

    // The change belongs to the shape that it was typed for.
    void anotherShapeRightAfterReturn() {
        Workshop shop(2);
        const ShapeStrip strip{shop};
        shop.click({10, 20});
        action(shop.window, "Change Shape")->trigger();
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        strip.enter("width", "80");
        shop.click({110, 20});
        QVERIFY(until([&] {
            shop.agent->pump();
            return strip.panel()->shape() && strip.panel()->shape()->id() == str("v2");
        }));
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        QVERIFY(strip.brings("10.00,10.00 90.00,40.00"));
        QCOMPARE(frameOf(shop, 1), str("110.00,10.00 160.00,40.00"));
        // A refused one does not write into the other shape either.
        shop.click({10, 20});
        QVERIFY(strip.becomes("Rectangle width 80 height 30 radius 0"));
        strip.enter("width", "2000000000");
        shop.click({110, 20});
        QVERIFY(until([&] {
            shop.agent->pump();
            return shop.messages.size() == 1;
        }));
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        QCOMPARE(strip.panel()->shape()->id(), str("v2"));
        QVERIFY(!strip.canApply());
    }

    // The review of the text tool.

    // Only spaces for a moment, as when all is replaced: the letters come back with the text.
    void lettersComeBackAfterSpaces() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.write("H");
        QVERIFY(writing.hasLetters());
        writing.text().selectAll();
        writing.write(" ");
        QVERIFY(!shop.canvas().drawing()->letters());
        QTest::keyClick(&writing.text(), Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(shop.canvas().drawing()->lettering().text, str("H"));
        QVERIFY(QTest::qWaitFor([&] { return shop.canvas().drawing()->letters().has_value(); }));
    }

    // Many people click first and write then. A letter is no key of the window there either.
    void clickBeforeWriting() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        shop.click({300, 200});
        QTest::keyClick(QApplication::focusWidget(), Qt::Key_N);
        QVERIFY(shop.canvas().drawing());
        QCOMPARE(writing.text().toPlainText(), str("n"));
    }

    // Clicked before the letters were there, and the font turned out to lack one. What the boxes
    // say is what the next click draws, also if they were changed in between.
    void refusedTextAndItsBoxes() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        const QString lacking(QChar(0xE123));
        writing.text().setPlainText(lacking);
        shop.click({300, 200});
        QCOMPARE(writing.text().toPlainText(), QString());
        writing.choose("align", 2);
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QVERIFY(shop.messages[0].contains(str("has no")));
        QCOMPARE(writing.text().toPlainText(), lacking);
        QCOMPARE(objectsIn(shop.project()), std::size_t(0));
        QCOMPARE(doc::alignName(shop.canvas().drawing()->lettering().align),
                 writing.box<QComboBox>("align").currentData().toString());
    }

    // What the host makes is the preview, for all that a font can do to a line.
    void allSortsOfText_data() {
        QTest::addColumn<QString>("words");
        QTest::newRow("outside the BMP") << QStringLiteral("a\U0001d538b");
        QTest::newRow("combining marks") << QStringLiteral("e\u0301a\u0328\u0304s\u030c");
        QTest::newRow("Lithuanian") << QStringLiteral("\u0104\u017euol\u0173 \u0118\u0116");
        QTest::newRow("Hebrew") << QStringLiteral("\u05e9\u05dc\u05d5\u05dd 12 ab");
        QTest::newRow("Arabic") << QStringLiteral("\u0633\u0644\u0627\u0645\nab");
        QTest::newRow("no break") << QStringLiteral("1\u00a0000 \u202f5");
        QTest::newRow("empty lines") << QStringLiteral("\n\nA\n\n B \n");
    }
    void allSortsOfText() {
        QFETCH(const QString, words);
        QSettings().remove(str("draw"));
        const QString family = str("DejaVu Sans");
        if (!QFontDatabase::families().contains(family))
            QSKIP("needs a font with many scripts");
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.box<QFontComboBox>("family").setCurrentFont(QFont(family));
        writing.text().insertPlainText(words);
        QCOMPARE(shop.canvas().drawing()->lettering().text, words);
        writing.strip.type(str("size 12.5 letter-spacing 7.5"));
        writing.choose("align", 2);
        QVERIFY2(writing.hasLetters(), qPrintable(writing.strip.hint()));
        shop.go({300, 200});
        const auto shown = *shop.canvas().drawing()->letters();
        shop.click({300, 200});
        QVERIFY(hasObjects(shop, 1));
        QCOMPARE(writing.shape(0)[str("text")].toString(), words);
        QCOMPARE(writing.shape(0)[str("em")].toDouble(), 12.5);
        QCOMPARE(writing.shape(0)[str("letter_spacing")].toDouble(), 0.075);
        const auto& made = contoursOf(shop, 0);
        QCOMPARE(made.size(), shown.letters->contours.size());
#ifdef Q_OS_WIN
        // Qt's own reader puts a mark at the wrong height where the font gives its place by a point
        // of the outline, as here for the macron. The host, which uses the system, does not.
        if (QTest::currentDataTag() == QByteArrayView("combining marks"))
            QEXPECT_FAIL("", "Qt's own reader of fonts sets this macron too low", Abort);
#endif
        for (std::size_t i = 0; i < made.size(); ++i) {
            const geom::Bounds one = made[i].bounds();
            const geom::Bounds other = shown.letters->contours[i].bounds();
            const double off = std::max(geom::distance(one.min, other.min + shown.at),
                                        geom::distance(one.max, other.max + shown.at));
            if (!(off < std::max(1e-6, kBetweenEngines)))
                QVERIFY2(false, qPrintable(str("contour %1: %2 mm").arg(i).arg(off)));
        }
        QCOMPARE(shop.messages, QStringList{});
    }

    void writesAlongALine_data() {
        QTest::addColumn<QString>("command");
        QTest::addColumn<QJsonObject>("args");
        QTest::addColumn<geom::Vec2>("on");
        QTest::newRow("an arc") << str("draw.arc")
                                << QJsonObject{{str("centre"), QJsonArray{300, 100}},
                                               {str("radius"), 200},
                                               {str("start"), 0},
                                               {str("sweep"), 180}}
                                << geom::Vec2{300, 300};
        QTest::newRow("a closed outline") << str("draw.rectangle")
                                          << QJsonObject{{str("corner"), QJsonArray{100, 100}},
                                                         {str("size"), QJsonArray{300, 200}}}
                                          << geom::Vec2{250, 300};
        QTest::newRow("a curve")
            << str("draw.curve")
            << QJsonObject{{str("points"), QJsonArray{QJsonArray{50, 100}, QJsonArray{200, 250},
                                                      QJsonArray{350, 150}, QJsonArray{550, 250}}}}
            << geom::Vec2{281.25, 193.75};
    }
    // What was seen is what the project has, and its numbers can be changed afterwards.
    void writesAlongALine() {
        QFETCH(QString, command);
        QFETCH(QJsonObject, args);
        QFETCH(geom::Vec2, on);
        QSettings().remove(str("draw"));
        Workshop shop(0);
        args.insert(str("on"), layerIds(shop)[0]);
        QCOMPARE(run(shop.project(), qPrintable(command), args), QString());
        QVERIFY(hasObjects(shop, 1) && shop.settles());
        QAction* tool = action(shop.window, "Text");
        tool->trigger();
        const Writing writing{shop};
        writing.write("Hobel");
        writing.strip.type(str("size 20"));
        writing.choose("place", 1);
        // The words and what was chosen went with it, and it is still the same button.
        QCOMPARE(writing.text().toPlainText(), str("Hobel"));
        QCOMPARE(writing.strip.number("size").text(), str("20"));
        QVERIFY(tool->isChecked());
        shop.go(on);
        QVERIFY2(writing.hasLetters(), qPrintable(writing.strip.hint()));
        writing.strip.type(str("distance 3 offset 12.5 letter-spacing 5"));
        writing.choose("side", 1);
        QVERIFY2(writing.hasLetters(), qPrintable(writing.strip.hint()));
        const auto shown = *shop.canvas().drawing()->letters();
        const auto isAsShown = [&](std::size_t object) {
            const auto& made = contoursOf(shop, object);
            if (made.size() != shown.letters->contours.size())
                return false;
            for (std::size_t i = 0; i < made.size(); ++i) {
                const geom::Bounds one = made[i].bounds();
                const geom::Bounds other = shown.letters->contours[i].bounds();
                if (geom::distance(one.min, other.min) > 1e-6 ||
                    geom::distance(one.max, other.max) > 1e-6)
                    return false;
            }
            return true;
        };
        shop.click(on);
        QVERIFY(hasObjects(shop, 2));
        QCOMPARE(shop.messages, QStringList{});
        QVERIFY(isAsShown(1));
        QJsonObject shape = writing.shape(1);
        QCOMPARE(shape[str("text")].toString(), str("Hobel"));
        QCOMPARE(shape[str("em")].toDouble(), 20.0);
        QCOMPARE(shape[str("distance")].toDouble(), 3.0);
        QCOMPARE(shape[str("offset")].toDouble(), 12.5);
        QCOMPARE(shape[str("side")].toString(), str("right"));
        QVERIFY(writing.text().toPlainText().isEmpty());

        QVERIFY(shop.settles());
        const ShapeStrip strip{shop};
        QTest::keyClick(&shop.canvas(), Qt::Key_F2);
        QVERIFY(strip.becomes("Text Along a Line size 20 letter-spacing 5 distance 3 offset 12.5"));
        auto& side = *strip.part<QComboBox>("side");
        QCOMPARE(side.currentIndex(), 1);
        side.setCurrentIndex(0);
        emit side.activated(0);
        strip.type("distance", "-4");
        strip.type("offset", "7");
        QVERIFY(strip.canApply());
        strip.part<QPushButton>("apply")->click();
        QVERIFY(strip.becomes("Text Along a Line size 20 letter-spacing 5 distance -4 offset 7"));
        QVERIFY(shop.settles());
        shape = writing.shape(1);
        QCOMPARE(shape[str("distance")].toDouble(), -4.0);
        QCOMPARE(shape[str("offset")].toDouble(), 7.0);
        QCOMPARE(shape[str("side")].toString(), str("left"));
        QVERIFY(!isAsShown(1));
        QCOMPARE(shop.messages, QStringList{});
    }

    // A text that is too long is said before the click, and one on a locked layer can be used.
    void whereATextCanGo() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        const QString first = layerIds(shop)[0];
        QCOMPARE(
            run(shop.project(), "draw.line",
                obj({{"on", first}, {"from", QJsonArray{100, 100}}, {"to", QJsonArray{200, 100}}})),
            QString());
        QCOMPARE(run(shop.project(), "layer.add", obj({{"sheet", "s1"}, {"name", "Two"}})),
                 QString());
        shop.agent->pump();
        QVERIFY(until([&] { return layerIds(shop).size() == 2; }));
        QCOMPARE(run(shop.project(), "layer.set-active", obj({{"id", layerIds(shop)[1]}})),
                 QString());
        QCOMPARE(run(shop.project(), "layer.lock", obj({{"id", first}})), QString());
        QVERIFY(hasObjects(shop, 1) && shop.settles());
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.choose("place", 1);
        writing.write("Hobel");
        writing.strip.type(str("size 100"));
        shop.go({150, 100});
        QVERIFY(until([&] { return !shop.canvas().drawing()->lettersWanted(); }));
        QVERIFY(!shop.canvas().drawing()->letters());
        QVERIFY(!shop.canvas().drawing()->why().isEmpty());
        QCOMPARE(writing.strip.hint(), shop.canvas().drawing()->why());
        shop.click({150, 100});
        QCOMPARE(writing.text().toPlainText(), str("Hobel"));
        // The mouse is still there. Return in the number draws it.
        writing.strip.type(str("size 10"));
        QVERIFY2(writing.hasLetters(), qPrintable(writing.strip.hint()));
        writing.strip.enter("size");
        QVERIFY(hasObjects(shop, 2));
        QCOMPARE(shop.messages, QStringList{});
        // Back to a point, and the button of the tool changes nothing.
        writing.write("Next");
        action(shop.window, "Text")->trigger();
        QVERIFY(shop.canvas().drawing()->tool().shape == DrawTool::Shape::CurveText);
        writing.choose("place", 0);
        QVERIFY(shop.canvas().drawing()->tool().shape == DrawTool::Shape::Text);
        QCOMPARE(writing.text().toPlainText(), str("Next"));
        action(shop.window, "Select")->trigger();
        QVERIFY(!shop.canvas().drawing());
    }

    // ---- Texts along a line, by the reviewer of M5-26

    // Nothing if they are the same, with `other` read from its segment `start` on.
    static QString unlike(const std::vector<geom::Segment>& one,
                          const std::vector<geom::Segment>& other, std::size_t start) {
        for (std::size_t k = 0; k < one.size(); ++k)
            for (const double t : {0.0, 0.3, 0.7, 1.0})
                if (const double off = geom::distance(one[k].pointAt(t),
                                                      other[(start + k) % other.size()].pointAt(t));
                    !(off < std::max(1e-9, kBetweenEngines)))
                    return str("segment %1: %2 mm").arg(k).arg(off);
        return {};
    }
    // Every point of every segment, and not only the frames.
    static QString differenceOf(const std::vector<geom::Contour>& made,
                                const std::vector<geom::Contour>& shown) {
        if (made.size() != shown.size())
            return str("%1 contours for %2").arg(made.size()).arg(shown.size());
        for (std::size_t i = 0; i < made.size(); ++i) {
            const auto& one = made[i].segments();
            const auto& other = shown[i].segments();
            if (one.size() != other.size())
                return str("contour %1: %2 segments for %3")
                    .arg(i)
                    .arg(one.size())
                    .arg(other.size());
            // Where a closed one begins is chosen among points that letters of another engine have
            // elsewhere by a hair.
            const std::size_t starts = kBetweenEngines > 0.0 && shown[i].closed() ? one.size() : 1;
            QString off;
            for (std::size_t start = 0; start < starts; ++start) {
                off = unlike(one, other, start);
                if (off.isEmpty())
                    break;
            }
            if (!off.isEmpty())
                return str("contour %1, %2").arg(i).arg(off);
        }
        return {};
    }
    static QJsonArray pointsOf(std::initializer_list<geom::Vec2> points) {
        QJsonArray all;
        for (const geom::Vec2 point : points)
            all << QJsonArray{point.x, point.y};
        return all;
    }

    void alongEverySortOfLine_data() {
        QTest::addColumn<QString>("command");
        QTest::addColumn<QJsonObject>("args");
        QTest::addColumn<QString>("then"); // done to it before
        QTest::addColumn<QJsonObject>("how");
        QTest::addColumn<geom::Vec2>("on");
        const QJsonObject all = obj({{"objects", "v1"}});
        const auto with = [&](const char* key, const QJsonValue& value) {
            QJsonObject more = all;
            more.insert(str(key), value);
            return more;
        };
        const QJsonObject ring = obj({{"centre", QJsonArray{300, 200}}, {"radius", 100}});
        QTest::newRow("a circle") << str("draw.circle") << ring << QString() << QJsonObject{}
                                  << geom::Vec2{400, 200};
        QTest::newRow("a mirrored circle")
            << str("draw.circle") << ring << str("transform.mirror") << all << geom::Vec2{400, 200};
        QTest::newRow("a turned circle") << str("draw.circle") << ring << str("transform.rotate")
                                         << with("angle", 33) << geom::Vec2{400, 200};
        QTest::newRow("more than half a circle")
            << str("draw.arc")
            << obj({{"centre", QJsonArray{300, 200}},
                    {"radius", 100},
                    {"start", 10},
                    {"sweep", -300}})
            << QString() << QJsonObject{} << geom::Vec2{200, 200};
        const QJsonObject plate =
            obj({{"corner", QJsonArray{100, 100}}, {"size", QJsonArray{300, 200}}, {"radius", 30}});
        QTest::newRow("round corners")
            << str("draw.rectangle") << plate << QString() << QJsonObject{} << geom::Vec2{250, 300};
        QTest::newRow("round corners, mirrored")
            << str("draw.rectangle") << plate << str("transform.mirror") << with("angle", 0)
            << geom::Vec2{250, 300};
        QTest::newRow("an ellipse")
            << str("draw.ellipse")
            << obj({{"centre", QJsonArray{300, 200}}, {"radii", QJsonArray{200, 90}}}) << QString()
            << QJsonObject{} << geom::Vec2{300, 290};
        QTest::newRow("a zigzag")
            << str("draw.polyline")
            << obj({{"points", pointsOf({{50, 100}, {200, 250}, {350, 100}, {500, 250}})}})
            << QString() << QJsonObject{} << geom::Vec2{125, 175};
        QTest::newRow("a curve with a point drawn together")
            << str("draw.curve")
            << obj({{"points", pointsOf({{50, 200}, {50, 200}, {500, 200}, {500, 200}})}})
            << QString() << QJsonObject{} << geom::Vec2{275, 200};
    }
    void alongEverySortOfLine() {
        QFETCH(const QString, command);
        QFETCH(QJsonObject, args);
        QFETCH(const QString, then);
        QFETCH(const QJsonObject, how);
        QFETCH(const geom::Vec2, on);
        QSettings().remove(str("draw"));
        Workshop shop(0);
        args.insert(str("on"), layerIds(shop)[0]);
        QCOMPARE(run(shop.project(), qPrintable(command), args), QString());
        if (!then.isEmpty())
            QCOMPARE(run(shop.project(), qPrintable(then), how), QString());
        QVERIFY(hasObjects(shop, 1) && shop.settles());
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.choose("place", 1);
        if (QFontDatabase::families().contains(str("DejaVu Sans")))
            writing.box<QFontComboBox>("family").setCurrentFont(QFont(str("DejaVu Sans")));
        std::size_t objects = 1;
        const auto places = {str("distance 0 offset 0"), str("distance -7.5 offset 31.25"),
                             str("distance 40.125 offset -1.7")};
        for (int side = 0; side < 2; ++side)
            for (int align = 0; align < 3; ++align)
                for (const QString& place : places) {
                    writing.text().setPlainText(QStringLiteral("\u0104\u017euol\u0173 fi"));
                    writing.choose("side", side);
                    writing.choose("align", align);
                    writing.strip.type(str("size 12.5 letter-spacing 7.5 ") + place);
                    shop.go(on);
                    QVERIFY(until([&] { return !shop.canvas().drawing()->lettersWanted(); }));
                    const QString why = shop.canvas().drawing()->why();
                    const auto letters = shop.canvas().drawing()->letters();
                    const QString name =
                        str("side %1, align %2, %3: %4").arg(side).arg(align).arg(place, why);
                    QVERIFY2(letters.has_value() == why.isEmpty(), qPrintable(name));
                    if (!letters) { // it reaches over an end
                        QVERIFY2(why.contains(str("beyond an end")), qPrintable(name));
                        shop.click(on);
                        QVERIFY(!writing.text().toPlainText().isEmpty());
                        continue;
                    }
                    const auto shown = *letters;
                    shop.click(on);
                    QVERIFY(hasObjects(shop, ++objects));
                    const QString off =
                        differenceOf(contoursOf(shop, objects - 1), shown.letters->contours);
                    QVERIFY2(off.isEmpty(), qPrintable(name + off));
                    action(shop.window, "Undo")->trigger();
                    QVERIFY(hasObjects(shop, --objects));
                }
        QCOMPARE(shop.messages, QStringList{});
    }

    // The third contour of a text, on which another one goes.
    void alongOneOfSeveralContours() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.write("lHl");
        writing.strip.type(str("x 50 y 50 size 300"));
        QVERIFY(writing.hasLetters());
        writing.strip.enter("y");
        QVERIFY(hasObjects(shop, 1) && shop.settles());
        const auto& contours = contoursOf(shop, 0);
        QVERIFY(contours.size() >= 3);
        writing.choose("place", 1);
        for (std::size_t i = 0; i < 3; ++i) {
            writing.write("ab");
            writing.strip.type(str("size 5"));
            const geom::Vec2 on = contours[i].segments().front().pointAt(0.5);
            shop.go(on);
            QVERIFY2(writing.hasLetters(), qPrintable(writing.strip.hint()));
            QCOMPARE(shop.canvas().drawing()->line()->contour, i);
            const auto shown = *shop.canvas().drawing()->letters();
            shop.click(on);
            QVERIFY(hasObjects(shop, 2));
            QCOMPARE(differenceOf(contoursOf(shop, 1), shown.letters->contours), QString());
            action(shop.window, "Undo")->trigger();
            QVERIFY(hasObjects(shop, 1));
        }
        QCOMPARE(shop.messages, QStringList{});
    }

    // The line goes while the click is on its way.
    void theLineIsGoneMeanwhile() {
        QSettings().remove(str("draw"));
        Workshop shop(2);
        QVERIFY(shop.settles());
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.choose("place", 1);
        writing.write("ab");
        writing.strip.type(str("size 5 distance 1"));
        shop.go({30, 10});
        QVERIFY(writing.hasLetters());
        QVERIFY(shop.isDoneUnseen("arrange.delete", obj({{"objects", "v1"}})));
        shop.click({30, 10});
        QVERIFY(until([&] {
            shop.agent->pump();
            return !shop.messages.isEmpty();
        }));
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{str("There is no object v1. Nothing was drawn.")});
        QCOMPARE(writing.text().toPlainText(), str("ab"));
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
        QVERIFY(!shop.canvas().drawing()->line());
        QVERIFY(!shop.canvas().drawing()->letters());
        QCOMPARE(writing.strip.number("distance").text(), str("1"));
        QVERIFY(!writing.strip.button("finish").isEnabled());
        // Undo brings it back, and the mouse finds it.
        shop.messages.clear();
        QCOMPARE(run(shop.project(), "project.undo", {}), QString());
        QVERIFY(hasObjects(shop, 2));
        shop.go({31, 10});
        QVERIFY(writing.hasLetters());
        // Moved unseen: the text goes along it where it is now, as the command says.
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", "v1"}, {"by", QJsonArray{0, 100}}})));
        shop.click({30, 10});
        QVERIFY(hasObjects(shop, 3));
        QVERIFY(shop.settles());
        QVERIFY(contoursOf(shop, 2)[0].bounds().min.y > 100);
        QCOMPARE(shop.messages, QStringList{});
    }

    void clicksBeforeTheLetters() {
        QSettings().remove(str("draw"));
        Workshop shop(2);
        QVERIFY(shop.settles());
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.choose("place", 1);
        writing.strip.type(str("size 5"));
        for (int i = 0; i < 6; ++i) {
            writing.text().setPlainText(str("n%1").arg(i));
            shop.click({i % 2 ? 130.0 : 30.0, 10});
            shop.click({i % 2 ? 130.0 : 30.0, 10}); // twice, by habit
        }
        QVERIFY(hasObjects(shop, 8));
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(8));
        for (std::size_t i = 0; i < 6; ++i) {
            QCOMPARE(writing.shape(2 + i)[str("text")].toString(), str("n%1").arg(i));
            QCOMPARE(contoursOf(shop, 2 + i)[0].bounds().min.x > 100, i % 2 == 1);
        }
        // Too long, and nobody knows yet: the host refuses, and the words are there again.
        writing.strip.type(str("size 500"));
        writing.write("long");
        shop.click({30, 10});
        QVERIFY(until([&] {
            shop.agent->pump();
            return writing.text().toPlainText() == str("long");
        }));
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY2(shop.messages[0].contains(str("mm long and the line only")),
                 qPrintable(shop.messages[0]));
        QCOMPARE(objectsIn(shop.project()), std::size_t(8));
    }

    void changesATextAlongALine() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        line(shop, {50, 100}, {150, 100});
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.choose("place", 1);
        writing.write("Hl");
        writing.strip.type(str("size 20 distance 1.25"));
        shop.go({100, 100});
        QVERIFY(writing.hasLetters());
        shop.click({100, 100});
        QVERIFY(hasObjects(shop, 2) && shop.settles());
        const ShapeStrip strip{shop};
        QTest::keyClick(&shop.canvas(), Qt::Key_F2);
        QVERIFY(strip.becomes("Text Along a Line size 20 letter-spacing 0 distance 1.25 offset 0"));
        const auto apply = [&] { strip.part<QPushButton>("apply")->click(); };
        // The strip shows what was typed at once. The next change waits until the window has read
        // the numbers of the text again.
        const auto change = [&](const char* name, const char* number) {
            const std::int64_t before = shop.project().view()->revision;
            strip.type(name, number);
            apply();
            return until([&] {
                       shop.agent->pump();
                       return shop.project().view()->revision > before;
                   }) &&
                   shop.settles();
        };
        // Each number alone, and the others stay as they are.
        const auto same = [&](const char* name, double value) {
            const double has = writing.shape(1)[str(name)].toDouble();
            if (std::abs(has - value) > 1e-9)
                qWarning() << name << has << value;
            return std::abs(has - value) <= 1e-9;
        };
        QVERIFY(change("size", "30"));
        QVERIFY(strip.becomes("Text Along a Line size 30 letter-spacing 0 distance 1.25 offset 0"));
        QVERIFY(same("em", 30) && same("distance", 1.25) && same("offset", 0));
        QVERIFY(change("letter-spacing", "12.5"));
        QVERIFY(
            strip.becomes("Text Along a Line size 30 letter-spacing 12.5 distance 1.25 offset 0"));
        QVERIFY(same("letter_spacing", 0.125));
        // Too far, it stays, and the number waits.
        strip.type("offset", "90");
        apply();
        QVERIFY(until([&] {
            shop.agent->pump();
            return !shop.messages.isEmpty();
        }));
        QVERIFY(shop.settles());
        QVERIFY2(shop.messages[0].contains(str("beyond an end of the line")),
                 qPrintable(shop.messages[0]));
        QVERIFY(
            strip.becomes("Text Along a Line size 30 letter-spacing 12.5 distance 1.25 offset 90"));
        QVERIFY(same("offset", 0));
        shop.messages.clear();
        QVERIFY(change("offset", "3.5"));
        QVERIFY(strip.becomes(
            "Text Along a Line size 30 letter-spacing 12.5 distance 1.25 offset 3.5"));
        QVERIFY(same("offset", 3.5) && same("distance", 1.25));
        // Return in the words is one line too many.
        auto& words = *strip.part<QPlainTextEdit>("text");
        words.setFocus();
        QTest::keyClick(&words, Qt::Key_Return);
        QVERIFY(!strip.canApply());
        words.setPlainText(str("Hl"));
        // The line itself may go or move, the text has a copy.
        QCOMPARE(run(shop.project(), "arrange.delete", obj({{"objects", "v1"}})), QString());
        QVERIFY(hasObjects(shop, 1) && shop.settles());
        const auto at = contoursOf(shop, 0)[0].bounds();
        QVERIFY(change("distance", "2.25"));
        QVERIFY(strip.becomes(
            "Text Along a Line size 30 letter-spacing 12.5 distance 2.25 offset 3.5"));
        QVERIFY(std::abs(contoursOf(shop, 0)[0].bounds().min.y - at.min.y - 1) < 1e-6);
        // Mirrored and turned.
        QCOMPARE(run(shop.project(), "transform.mirror", obj({{"objects", "v2"}})), QString());
        QCOMPARE(run(shop.project(), "transform.rotate", obj({{"objects", "v2"}, {"angle", 40}})),
                 QString());
        QCOMPARE(run(shop.project(), "transform.scale", obj({{"objects", "v2"}, {"x", 2}})),
                 QString());
        QVERIFY(
            strip.becomes("Text Along a Line size 60 letter-spacing 12.5 distance 4.5 offset 7"));
        QVERIFY(change("distance", "-3"));
        QVERIFY(
            strip.becomes("Text Along a Line size 60 letter-spacing 12.5 distance -3 offset 7"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // What a group holds has no place of its own in the view. The host refuses to write along it.
    void alongALineInAGroup() {
        QSettings().remove(str("draw"));
        Workshop shop(2);
        QCOMPARE(run(shop.project(), "arrange.group", obj({{"objects", "v1 v2"}})), QString());
        QVERIFY(hasObjects(shop, 1) && shop.settles());
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.choose("place", 1);
        writing.write("ab");
        writing.strip.type(str("size 5"));
        shop.go({30, 10});
        shop.click({30, 10});
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
        QCOMPARE(writing.text().toPlainText(), str("ab"));
        const QString said = shop.messages.join(u' ') + writing.strip.hint();
        QVERIFY2(said.contains(str("Ungroup")), qPrintable(said));
    }

    // The hint says so before anybody clicks, and no letters promise anything else.
    void saysThatALineIsInAGroup() {
        QSettings().remove(str("draw"));
        Workshop shop(3);
        QCOMPARE(run(shop.project(), "arrange.group", obj({{"objects", "v1 v2"}})), QString());
        QVERIFY(hasObjects(shop, 2) && shop.settles());
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        const auto says = [&](bool isGrouped) {
            return until([&] {
                shop.agent->pump();
                return writing.strip.hint().contains(str("in a group")) == isGrouped &&
                       shop.canvas().drawing()->letters().has_value() == !isGrouped;
            });
        };
        for (int i = 0; i < 2; ++i) { // the second time with a tool that knows nothing yet
            writing.choose("place", 1);
            writing.text().setPlainText(str("ab"));
            writing.strip.type(str("size 5"));
            shop.go({30, 10});
            QVERIFY(says(true));
            shop.go({230, 10});
            QVERIFY(says(false));
            shop.go({130, 10}); // the same group
            QVERIFY(says(true));
            shop.click({130, 10});
            QCOMPARE(writing.text().toPlainText(), str("ab"));
            QCOMPARE(shop.messages, QStringList{});
            writing.choose("place", 0);
        }
        // Someone groups the line that is chosen, and lets it go again.
        writing.choose("place", 1);
        shop.go({230, 10});
        QVERIFY(says(false));
        const doc::Id group = shop.project().view()->sheets[0].layers[0].drawables[0]->id;
        QVERIFY(shop.isDoneUnseen("arrange.group", obj({{"objects", group + str(" v3")}})));
        QVERIFY(hasObjects(shop, 1));
        shop.go({230, 11});
        QVERIFY(says(true));
        const doc::Id both = shop.project().view()->sheets[0].layers[0].drawables[0]->id;
        QVERIFY(shop.isDoneUnseen("arrange.ungroup", obj({{"objects", both}})));
        QVERIFY(hasObjects(shop, 2));
        shop.go({230, 10});
        QVERIFY(says(false));
        shop.click({230, 10});
        QVERIFY(hasObjects(shop, 3));
        QCOMPARE(shop.messages, QStringList{});
    }

    // With the names on the strip, and with numbers as the system writes them.
    void saysHowMuchTooLong() {
        QSettings().remove(str("draw"));
        Workshop shop(1);
        line(shop, {0, 100}, {10.5, 100});
        QVERIFY(hasObjects(shop, 2) && shop.settles());
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.choose("place", 1);
        writing.write("HHHH");
        writing.strip.type(str("size 20"));
        shop.go({5, 100});
        const auto known = [&] {
            return until([&] { return !shop.canvas().drawing()->lettersWanted(); });
        };
        QVERIFY(known());
        const auto isPlain = [](const QString& said) {
            for (const char* name : {" em ", "letter_spacing", "offset", "align.", "curve"})
                if (said.contains(str(name)))
                    return false;
            return true;
        };
        const QString wide = writing.strip.hint();
        QVERIFY2(wide.contains(str("the line only %1 mm").arg(numberText(10.5))), qPrintable(wide));
        QVERIFY2(isPlain(wide), qPrintable(wide));
        writing.strip.type(str("size 2 offset 200.5"));
        QVERIFY(known());
        const QString beyond = writing.strip.hint();
        QVERIFY2(beyond.contains(str("beyond an end of the line")), qPrintable(beyond));
        QVERIFY2(beyond.contains(QLocale().decimalPoint()), qPrintable(beyond));
        QVERIFY2(isPlain(beyond), qPrintable(beyond));
    }

    // The way to place it is changed while the host still thinks about the last text.
    void anotherPlaceBeforeTheRefusal() {
        QSettings().remove(str("draw"));
        Workshop shop(1);
        QVERIFY(shop.settles());
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.choose("place", 1);
        writing.write("ab");
        writing.strip.type(str("size 5"));
        shop.go({30, 10});
        QVERIFY(writing.hasLetters());
        QVERIFY(shop.isDoneUnseen("arrange.delete", obj({{"objects", "v1"}})));
        shop.click({30, 10});
        writing.choose("place", 0);
        QVERIFY(until([&] {
            shop.agent->pump();
            return !shop.messages.isEmpty();
        }));
        QCOMPARE(writing.text().toPlainText(), str("ab"));
    }

    // They wait for the next time that there is a text tool, and do not replace newer ones.
    void anotherToolBeforeTheRefusal() {
        for (const bool isNewer : {false, true}) {
            QSettings().remove(str("draw"));
            Workshop shop(1);
            QVERIFY(shop.settles());
            action(shop.window, "Text")->trigger();
            const Writing writing{shop};
            writing.choose("place", 1);
            writing.write("ab");
            writing.strip.type(str("size 5"));
            shop.go({30, 10});
            QVERIFY(writing.hasLetters());
            QVERIFY(shop.isDoneUnseen("arrange.delete", obj({{"objects", "v1"}})));
            shop.click({30, 10});
            if (isNewer)
                writing.write("cd");
            action(shop.window, "Line")->trigger();
            QVERIFY(until([&] {
                shop.agent->pump();
                return !shop.messages.isEmpty();
            }));
            action(shop.window, "Text")->trigger();
            QCOMPARE(writing.text().toPlainText(), str(isNewer ? "cd" : "ab"));
        }
    }

    // The refusal arrives while another sheet is shown.
    void anotherSheetBeforeTheRefusal() {
        QSettings().remove(str("draw"));
        Workshop shop(1);
        QCOMPARE(run(shop.project(), "sheet.add", obj({{"name", "Other"}})), QString());
        QVERIFY(until([&] { return shop.project().view()->sheets.size() == 2; }));
        QVERIFY(shop.settles());
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.choose("place", 1);
        writing.write("ab");
        writing.strip.type(str("size 5"));
        shop.go({30, 10});
        QVERIFY(writing.hasLetters());
        QVERIFY(shop.isDoneUnseen("arrange.delete", obj({{"objects", "v1"}})));
        shop.click({30, 10});
        Lists{shop}.choose("sheets", 1);
        QVERIFY(until([&] { return shop.canvas().sheet() != str("s1"); }));
        QVERIFY(until([&] {
            shop.agent->pump();
            return !shop.messages.isEmpty();
        }));
        QCOMPARE(writing.text().toPlainText(), str("ab"));
        QVERIFY(!shop.canvas().drawing()->line());
    }

    // The host takes its time to say what is a group. Then the mouse is over another line, or
    // there is another tool, or another host.
    void lateAboutAGroup() {
        QSettings().remove(str("draw"));
        Workshop shop(3);
        QCOMPARE(run(shop.project(), "arrange.group", obj({{"objects", "v1 v2"}})), QString());
        QVERIFY(hasObjects(shop, 2) && shop.settles());
        const Process host(pidOf(shop.project().path()));
        const Writing writing{shop};
        const auto says = [&](bool isGrouped) {
            return until([&] {
                shop.agent->pump();
                return writing.strip.hint().contains(str("in a group")) == isGrouped &&
                       shop.canvas().drawing()->letters().has_value() == !isGrouped;
            });
        };
        const auto begin = [&] {
            action(shop.window, "Text")->trigger();
            writing.choose("place", 1);
            writing.text().setPlainText(str("ab"));
            writing.strip.type(str("size 5"));
        };
        begin();
        QVERIFY(host.hold());
        shop.go({30, 10});
        shop.go({230, 10});
        QVERIFY(says(false));
        shop.go({130, 10});
        QVERIFY(host.goOn());
        QVERIFY(says(true));
        shop.go({230, 10});
        QVERIFY(says(false));
        // The other way round: first the free line.
        QVERIFY(shop.settles());
        shop.go({300, 200});
        QVERIFY(host.hold());
        shop.go({230, 10});
        shop.go({30, 10});
        QVERIFY(host.goOn());
        QVERIFY(says(true));

        shop.go({230, 10});
        QVERIFY(says(false) && shop.settles());
        QVERIFY(host.hold());
        shop.go({30, 10});
        action(shop.window, "Line")->trigger();
        QVERIFY(host.goOn());
        QVERIFY(shop.settles());
        QVERIFY(!shop.canvas().drawing()->line());
        begin();
        shop.go({30, 11});
        QVERIFY(says(true));

        shop.go({230, 10});
        QVERIFY(says(false) && shop.settles());
        QVERIFY(host.hold());
        shop.go({30, 10});
        shop.agent.reset();
        QVERIFY(killHost(shop.window.project(0)));
        QVERIFY(press(shop.window.project(0), "Reopen"));
        QVERIFY(shows(shop.window, 0));
        begin();
        shop.go({30, 11});
        QVERIFY(until([&] { return writing.strip.hint().contains(str("in a group")); }));
        QVERIFY(!shop.canvas().drawing()->letters());
    }

    void switchesThePlaceOfWords() {
        QSettings().remove(str("draw"));
        Workshop shop(1);
        QVERIFY(shop.settles());
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.text().setPlainText(str("one\ntwo"));
        writing.strip.type(str("size 6"));
        writing.choose("place", 1);
        QCOMPARE(writing.text().toPlainText(), str("one\ntwo"));
        shop.go({30, 10});
        QVERIFY(!shop.canvas().drawing()->letters());
        QVERIFY(writing.strip.hint().contains(str("line break")));
        shop.click({30, 10});
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
        QCOMPARE(writing.text().toPlainText(), str("one\ntwo"));
        writing.text().setPlainText(str("one"));
        QVERIFY(writing.hasLetters());
        for (int i = 0; i < 7; ++i) {
            writing.choose("place", i % 2);
            QCOMPARE(writing.text().toPlainText(), str("one"));
            QCOMPARE(writing.strip.number("size").text(), str("6"));
            QVERIFY(!shop.canvas().drawing()->line());
        }
        QVERIFY(writing.hasLetters());
        writing.choose("place", 1);
        shop.go({31, 10});
        QVERIFY(writing.hasLetters());
        // The host dies with a line chosen and words begun. They are kept, and can be placed once
        // the project is back.
        QVERIFY(killHost(shop.window.project(0)));
        QVERIFY(shop.canvas().drawing());
        shop.go({40, 10});
        shop.click({40, 10});
        QVERIFY(shop.canvas().drawing());
        QCOMPARE(writing.text().toPlainText(), str("one"));
    }

    // Two outlines in one place: the free one before the locked one, and never what is hidden.
    void linesOnOtherLayers() {
        QSettings().remove(str("draw"));
        Workshop shop(1);
        const QString below = layerIds(shop)[0];
        QCOMPARE(run(shop.project(), "layer.add", obj({{"sheet", "s1"}, {"name", "Over"}})),
                 QString());
        QVERIFY(until([&] {
            shop.agent->pump();
            return layerIds(shop).size() == 2;
        }));
        const QString over = layerIds(shop)[1];
        QCOMPARE(
            run(shop.project(), "draw.rectangle",
                obj({{"on", over}, {"corner", QJsonArray{10, 10}}, {"size", QJsonArray{50, 90}}})),
            QString());
        QVERIFY(shop.settles());
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.choose("place", 1);
        writing.write("ab");
        const auto line = [&] {
            shop.go({30, 11});
            shop.go({30, 10});
            const auto& found = shop.canvas().drawing()->line();
            return found ? QString(found->drawable->id) : str("none");
        };
        const auto set = [&](const char* what, const QString& layer, const char* how, bool is) {
            return run(shop.project(), what, {{str("id"), layer}, {str(how), is}}).isEmpty() &&
                   shop.settles();
        };
        QCOMPARE(line(), str("v2"));
        QVERIFY(set("layer.lock", over, "locked", true));
        QCOMPARE(line(), str("v1"));
        QVERIFY(set("layer.lock", below, "locked", true));
        QCOMPARE(line(), str("v2"));
        QVERIFY(set("layer.show", over, "visible", false));
        QCOMPARE(line(), str("v1"));
        QVERIFY(set("layer.show", below, "visible", false));
        QCOMPARE(line(), str("none"));
        QVERIFY(!shop.canvas().drawing()->letters());
    }

    void pastedText() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        const auto paste = [&](const QString& words) {
            QApplication::clipboard()->setText(words);
            writing.text().selectAll();
            writing.text().paste();
            return shop.canvas().drawing()->lettering().text;
        };
        QCOMPARE(paste(str("A\r\nB\rC\nD")), str("A\nB\nC\nD"));
        QCOMPARE(paste(QStringLiteral("A\u2028B\u2029C")), str("A\nB\nC"));
        QVERIFY(writing.hasLetters());
        // Refused before a click, and with a reason.
        for (const QString& bad :
             {str("A\tB"), str("A\x01") + u'B', QString(QChar(0xD835)) + u'A'}) {
            QVERIFY(!paste(bad).isEmpty());
            QVERIFY(until([&] { return !shop.canvas().drawing()->why().isEmpty(); }));
            QVERIFY(!writing.strip.button("finish").isEnabled());
        }
        // Clicked at once, the host says so, and the text is there again.
        const QString bad = paste(str("A\tC"));
        shop.click({300, 200});
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QCOMPARE(writing.text().toPlainText(), bad);
        QCOMPARE(objectsIn(shop.project()), std::size_t(0));
    }

    // The list has names that only stand for a font. Why such a one is refused is said with the
    // name of the font it stands for.
    void fontsThatStandForAnother() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.write("H");
        QVERIFY(writing.hasLetters());
        auto& fonts = writing.box<QFontComboBox>("family");
        for (const char* name : {"Sans Serif", "Serif", "Monospace"}) {
            const int row = fonts.findText(str(name));
            const QString real = QFontInfo(QFont(str(name))).family();
            if (row < 0 || real == str(name))
                continue;
            fonts.setCurrentIndex(row);
            QVERIFY(until([&] { return !shop.canvas().drawing()->why().isEmpty(); }));
            QVERIFY2(writing.strip.hint().contains(real), qPrintable(writing.strip.hint()));
            return;
        }
        QSKIP("no such name here");
    }

    // Fonts whose family names a width or a weight as well, as "DejaVu Sans Condensed" does. What
    // the boxes offer can be drawn.
    void fontsNamedAfterTheirStyle() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.write(" .");
        auto& fonts = writing.box<QFontComboBox>("family");
        int tried = 0;
        for (const char* name : {"DejaVu Sans Condensed", "DejaVu Serif Condensed",
                                 "Noto Sans Light", "Noto Sans Medium", "Noto Serif Condensed"}) {
            const int row = fonts.findText(str(name));
            if (row < 0)
                continue;
            ++tried;
            fonts.setCurrentIndex(row);
            QVERIFY(until([&] { return !shop.canvas().drawing()->lettersWanted(); }));
            QVERIFY2(shop.canvas().drawing()->why().isEmpty(),
                     qPrintable(writing.strip.hint() + str(" Offered: ") +
                                writing.box<QComboBox>("style").currentText()));
        }
        if (tried == 0)
            QSKIP("no such font here");
    }

    // The name of a font can be typed.
    void fontsByTheirTypedName() {
        QSettings().remove(str("draw"));
        const QStringList all = QFontDatabase::families();
        if (!all.contains(str("DejaVu Sans")) || !all.contains(str("DejaVu Serif")))
            QSKIP("needs these two fonts");
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.write("H");
        auto& fonts = writing.box<QFontComboBox>("family");
        auto& styles = writing.box<QComboBox>("style");
        fonts.setCurrentFont(QFont(str("DejaVu Sans")));
        writing.choose("style", styles.findText(str("Bold")));
        fonts.lineEdit()->setFocus();
        fonts.lineEdit()->selectAll();
        QTest::keyClicks(fonts.lineEdit(), str("DejaVu Serif"));
        QTest::keyClick(fonts.lineEdit(), Qt::Key_Tab);
        const Lettering& now = shop.canvas().drawing()->lettering();
        QCOMPARE(now.family, str("DejaVu Serif"));
        QCOMPARE(now.style, styles.currentText());
        // Not lost to another font on the way there.
        QCOMPARE(now.style, str("Bold"));
        QVERIFY(writing.hasLetters());
        // No font: nothing is drawn with it, and it is said.
        fonts.lineEdit()->selectAll();
        QTest::keyClicks(fonts.lineEdit(), str("Qqq"));
        QTest::keyClick(fonts.lineEdit(), Qt::Key_Tab);
        QVERIFY(until([&] { return !shop.canvas().drawing()->lettersWanted(); }));
        QVERIFY(shop.canvas().drawing()->lettering().family == fonts.currentText());
    }

    void lockedLayerKeepsTheText() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.write("H");
        QVERIFY(writing.hasLetters());
        QCOMPARE(run(shop.project(), "layer.lock", obj({{"id", layerIds(shop)[0]}})), QString());
        QVERIFY(until([&] { return writing.strip.hint().contains(str("locked")); }));
        shop.click({300, 200});
        QCOMPARE(writing.text().toPlainText(), str("H"));
        QCOMPARE(
            run(shop.project(), "layer.lock", obj({{"id", layerIds(shop)[0]}, {"locked", false}})),
            QString());
        QVERIFY(until([&] { return !writing.strip.hint().contains(str("locked")); }));
        QVERIFY(shop.canvas().drawing()->letters());
        shop.click({300, 200});
        QVERIFY(hasObjects(shop, 1));
    }

    // The window, the tab and the tool may go while letters are being made.
    void leavesWhileLettersAreMade() {
        QSettings().remove(str("draw"));
        for (int way = 0; way < 4; ++way) {
            auto shop = std::make_unique<Workshop>(0);
            action(shop->window, "Text")->trigger();
            const Writing writing{*shop};
            for (int i = 0; i < 5; ++i)
                writing.text().setPlainText(str("Ab c").repeated(100 + i));
            QTest::qWait(5 * way);
            if (way == 1) {
                action(shop->window, "Select")->trigger();
                action(shop->window, "Text")->trigger();
                QVERIFY(writing.hasLetters());
                QCOMPARE(shop->canvas().drawing()->letters()->letters->of.text,
                         str("Ab c").repeated(104));
            } else if (way == 2) {
                QVERIFY(killHost(shop->window.project(0)));
            } else if (way == 3) {
                action(shop->window, "Select")->trigger();
            }
            shop.reset();
        }
    }

    // A second look at the text tool, after its repairs.

    // Typing one more number while a text is on its way must not cost the text if it is refused.
    void refusedTextAndTypedSize() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        const QString lacking = str("Long words ") + QChar(0xE123);
        writing.text().setPlainText(lacking);
        shop.click({300, 200});
        QCOMPARE(writing.text().toPlainText(), QString());
        writing.strip.type(str("size 80"));
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QVERIFY(shop.messages[0].contains(str("has no")));
        QCOMPARE(writing.text().toPlainText(), lacking);
        QCOMPARE(shop.canvas().drawing()->lettering().text, lacking);
        QCOMPARE(writing.strip.number("size").text(), str("80"));
        QCOMPARE(shop.canvas().drawing()->numbers()[2], 80.0);
        // A space is no new text.
        shop.click({300, 200});
        QCOMPARE(writing.text().toPlainText(), QString());
        QTest::keyClicks(&writing.text(), str(" "));
        QVERIFY(until([&] { return shop.messages.size() == 2; }));
        QCOMPARE(writing.text().toPlainText(), lacking);
        QCOMPARE(shop.canvas().drawing()->numbers()[2], 80.0);
        // But a letter is.
        shop.click({300, 200});
        QTest::keyClicks(&writing.text(), str("A"));
        QVERIFY(until([&] { return shop.messages.size() == 3; }));
        QCOMPARE(writing.text().toPlainText(), str("A"));
    }

    // The words of each refused text can be had back, also if newer ones were there first.
    void refusedTextsBehindANewerOne() {
        const QString first = str("One ") + QChar(0xE123);
        const QString second = str("Two ") + QChar(0xE123);
        for (const bool isLeft : {false, true}) {
            QSettings().remove(str("draw"));
            Workshop shop(0);
            action(shop.window, "Text")->trigger();
            const Writing writing{shop};
            const auto words = [&] { return writing.text().toPlainText(); };
            const auto refuse = [&](const QString& what) {
                // The text comes last, or the preview knows it before the host does.
                writing.text().setPlainText(what);
                shop.click({300, 200});
                writing.text().setPlainText(str("H"));
            };
            const auto place = [&](const char* what) {
                writing.text().setPlainText(str(what));
                QVERIFY(writing.hasLetters());
                shop.click({100, 100});
            };
            const auto leave = [&] {
                action(shop.window, "Line")->trigger();
                action(shop.window, "Text")->trigger();
            };
            refuse(first);
            refuse(second);
            QVERIFY(until([&] { return shop.messages.size() == 2; }));
            for (const QString& message : shop.messages) {
                QVERIFY2(message.contains(str("has no")), qPrintable(message));
                QVERIFY2(message.contains(str("is kept")), qPrintable(message));
            }
            QCOMPARE(words(), str("H"));
            if (isLeft) {
                leave();
                QCOMPARE(words(), str("H"));
            }
            // Room is made by placing the newer one, and in the order they were written.
            place("H");
            if (isLeft)
                action(shop.window, "Line")->trigger();
            QVERIFY(until([&] { return objectsIn(shop.project()) == 1; }) && shop.settles());
            if (isLeft)
                action(shop.window, "Text")->trigger();
            QCOMPARE(words(), first);
            QCOMPARE(shop.canvas().drawing()->lettering().text, first);
            QVERIFY(shop.messages.last().contains(str("refused before")));
            // Emptying the box throws away this one, and not the other.
            writing.text().clear();
            QVERIFY(shop.settles());
            QCOMPARE(words(), QString());
            if (isLeft) {
                leave();
            } else {
                shop.agent.reset();
                action(shop.window, "Close Project")->trigger();
                QVERIFY(until([&] { return question(shop.window) != nullptr; }));
                const QString asked = question(shop.window)->text();
                QVERIFY2(asked.startsWith(str("A text in")), qPrintable(asked));
                QVERIFY(press(question(shop.window), "Cancel"));
                QVERIFY(until([&] { return !words().isEmpty(); }));
            }
            QCOMPARE(words(), second);
            writing.text().clear();
            leave();
            QCOMPARE(words(), QString());
            QCOMPARE(objectsIn(shop.project()), std::size_t(1));
        }
    }

    // The first digit of 150 puts all lines on top of each other, which takes long.
    void slowLettersHoldUpNothing() {
        QSettings().remove(str("draw"));
        for (const bool isClosed : {false, true}) {
            auto shop = std::make_unique<Workshop>(0);
            action(shop->window, "Text")->trigger();
            const Writing writing{*shop};
            // How long such letters take on this computer, and beside whatever else it does now.
            QElapsedTimer timer;
            timer.start();
            // With the sanitizers fewer take as long.
            const int lines = hobel::test::kIsSanitized ? 20 : 80;
            writing.text().setPlainText(
                (str("Hamburgefonstiv ").repeated(4) + u'\n').repeated(lines));
            QVERIFY(writing.hasLetters());
            const qint64 usual = timer.elapsed();
            writing.strip.type(str("line-spacing 1"));
            QTest::qWait(700);
            QVERIFY(shop->canvas().drawing()->lettersWanted());
            timer.start();
            if (isClosed) {
                shop.reset();
            } else {
                QTest::keyClicks(&writing.strip.number("line-spacing"), str("50"));
                QVERIFY(writing.hasLetters());
                QCOMPARE(shop->canvas().drawing()->letters()->letters->of.lineSpacing, 1.5);
            }
            const qint64 now = timer.elapsed();
            qInfo("%s after %lld ms, usually %lld", isClosed ? "closed" : "wanted letters",
                  static_cast<long long>(now), static_cast<long long>(usual));
            // Closing makes no letters. The slow ones take about six times as long as these, so
            // that to wait for them is over either limit.
            QVERIFY(now < 1000 + (isClosed ? 1 : 3) * usual);
        }
    }

    void lettersOfTheSameTextAgain() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        for (std::size_t i = 1; i <= 3; ++i) {
            writing.write("H");
            QVERIFY(writing.hasLetters());
            shop.click({100.0 * double(i), 200});
            QVERIFY(until([&] { return objectsIn(shop.project()) == i; }));
        }
        // Empty lines and spaces of other kinds show nothing either.
        writing.write("H");
        QVERIFY(writing.hasLetters());
        for (const QString& nothing : {str("\n\n"), QString(QChar(0x00A0)), QString()}) {
            writing.text().selectAll();
            writing.text().insertPlainText(nothing);
            QVERIFY(!shop.canvas().drawing()->letters());
            writing.text().selectAll();
            writing.text().insertPlainText(str("H"));
            QVERIFY(writing.hasLetters());
        }
    }

    // Digits begin a number over the picture, but not after a click that had nothing to draw.
    void clickBeforeWritingDigits() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        for (const char* words : {"25", "x-y"}) {
            shop.click({300, 200});
            QTest::keyClicks(QApplication::focusWidget(), str(words));
            QCOMPARE(writing.text().toPlainText(), str(words));
            QCOMPARE(writing.strip.number("size").text(), str("50"));
            writing.text().clear();
        }
        QCOMPARE(objectsIn(shop.project()), std::size_t(0));
    }

    void refusedLettersSayWhatToDo() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        writing.text().setPlainText(str("A\tB"));
        QVERIFY(until([&] { return writing.strip.hint().contains(str("use spaces for a tab")); }));
        writing.text().setPlainText(QString(QChar(0xE123)));
        QVERIFY(until([&] { return writing.strip.hint().contains(str("Choose a font")); }));
    }

    // What is in the project afterwards is what was seen, and it goes through the third corner.
    void arcsAreKeptAsShown() {
        Workshop shop(2);
        QVERIFY(shop.settles());
        action(shop.window, "Arc")->trigger();
        shop.click({60, 40});
        shop.click({110, 40});
        shop.go({110, 10});
        const auto shown = shop.canvas().drawing()->outline();
        QVERIFY(shown);
        shop.click({110, 10});
        QVERIFY(hasObjects(shop, 3));
        const geom::Contour kept = contoursOf(shop, 2)[0];
        QCOMPARE(kept.segments().size(), shown->segments().size());
        for (std::size_t i = 0; i < kept.segments().size(); ++i) {
            QVERIFY(kept.segments()[i].start() == shown->segments()[i].start());
            QVERIFY(kept.segments()[i].end() == shown->segments()[i].end());
            // As far from the middle as the ends are.
            QVERIFY(std::abs(geom::distance(kept.segments()[i].end(), {85, 25}) -
                             geom::distance({110, 10}, {85, 25})) < geom::tol::kSamePoint);
        }
        QVERIFY(geom::distance(kept.start(), {60, 40}) < geom::tol::kSamePoint);
        QVERIFY(geom::distance(kept.end(), {110, 40}) < geom::tol::kSamePoint);
        QCOMPARE(frameOf(shop, 2), str("55.85,-4.15 114.15,40.00"));
    }

    // Left in the middle, nothing of an arc is left for the next one.
    void arcsAreLeftInTheMiddle() {
        Workshop shop(2);
        QVERIFY(shop.settles());
        const auto before = shop.project().view()->revision;
        action(shop.window, "Arc")->trigger();
        const Strip strip{shop};
        shop.click({60, 40});
        shop.click({110, 40});
        shop.go({85, 60});
        QVERIFY(shop.canvas().drawing()->call());
        action(shop.window, "Circle")->trigger();
        QVERIFY(!shop.canvas().drawing()->isBegun());
        action(shop.window, "Arc")->trigger();
        QVERIFY(!shop.canvas().drawing()->isBegun());
        QVERIFY(!strip.button("finish").isEnabled());

        // Escape gives up the arc and then the tool, Backspace one place after the other.
        shop.click({60, 40});
        shop.click({110, 40});
        shop.key(Qt::Key_Backspace);
        QVERIFY(shop.canvas().drawing()->isBegun());
        shop.key(Qt::Key_Backspace);
        QVERIFY(!shop.canvas().drawing()->isBegun());
        shop.click({60, 40});
        shop.click({110, 40});
        strip.type(str("radius 40.5"));
        QVERIFY(strip.button("finish").isEnabled());
        QTest::keyClick(&strip.number("radius"), Qt::Key_Escape);
        QVERIFY(shop.canvas().drawing() && !shop.canvas().drawing()->isBegun());
        QVERIFY(!shop.canvas().drawing()->isAnyTyped());
        shop.key(Qt::Key_Escape);
        QVERIFY(!shop.canvas().drawing());
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, before);
    }

    // The hand slips by a few pixels while it clicks the end. That is no bend yet.
    void arcsWaitForTheBend() {
        Workshop shop(2);
        QVERIFY(shop.settles());
        action(shop.window, "Arc")->trigger();
        shop.click({60, 40});
        // Twice on the same place says nothing more.
        shop.click({60, 40});
        QTest::mouseDClick(&shop.canvas(), Qt::LeftButton, {}, shop.at({60, 40}));
        QVERIFY(shop.canvas().drawing()->isBegun());
        shop.go({300, 200});
        const QPoint end = shop.at({300, 200});
        const QPoint slipped = end + QPoint(3, 4);
        QTest::mousePress(&shop.canvas(), Qt::LeftButton, {}, end);
        QTest::mouseMove(&shop.canvas(), slipped);
        QTest::mouseRelease(&shop.canvas(), Qt::LeftButton, {}, slipped);
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(2));
        QVERIFY(shop.canvas().drawing()->isBegun());
    }

    // Pulled from the end in one go, the arc follows the mouse until it is clicked.
    void arcsAreClickedAfterAPull() {
        Workshop shop(2);
        QVERIFY(shop.settles());
        action(shop.window, "Arc")->trigger();
        shop.click({60, 40});
        shop.press({110, 40});
        shop.go({100, 55});
        shop.go({85, 65});
        shop.release({85, 65});
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(2));
        QVERIFY(shop.canvas().drawing()->isEndSet());
        shop.go({85, 50});
        shop.click({85, 50});
        QVERIFY(hasObjects(shop, 3));
        // Nothing is left of it that the next click would go on with.
        QVERIFY(!shop.canvas().drawing()->isBegun());
        shop.press({300, 200});
        shop.go({350, 200});
        shop.release({350, 200});
        QVERIFY(shop.canvas().drawing()->isEndSet());
        shop.click({325, 225});
        QVERIFY(hasObjects(shop, 4));
    }

    // Neither one by the mouse nor one by numbers is lost, and one number makes the next.
    void refusedArcsAreKept() {
        Workshop shop(2);
        action(shop.window, "Arc")->trigger();
        const Strip strip{shop};
        QVERIFY(shop.settles());
        QVERIFY(shop.isDoneUnseen("layer.lock", obj({{"id", "l1"}})));
        shop.click({60, 40});
        shop.click({110, 40});
        shop.click({85, 65});
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QVERIFY(shop.canvas().drawing()->isEndSet());
        QVERIFY(doneAt(shop.agent->command("layer.lock", obj({{"id", "l1"}, {"locked", false}}))) >
                0);
        QVERIFY(shop.settles());
        QVERIFY(until([&] { return strip.button("finish").isEnabled(); }));
        shop.key(Qt::Key_Return);
        QVERIFY(hasObjects(shop, 3));
        const QString frame = frameOf(shop, 2);

        shop.messages.clear();
        strip.type(str("x 3000000000 end-x 3000000050"));
        strip.enter("end-x");
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QVERIFY(shop.canvas().drawing()->isTyped(0));
        strip.type(str("x 60 end-x 110"));
        strip.enter("end-x");
        QVERIFY(hasObjects(shop, 4));
        QCOMPARE(frameOf(shop, 3), frame);
    }

    void takesBackBeforeItUndoes() {
        Workshop shop(2);
        action(shop.window, "Line")->trigger();
        for (const geom::Vec2 at : {geom::Vec2{60, 40}, {110, 40}, {110, 10}})
            shop.click(at);
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_Return);
        QVERIFY(hasObjects(shop, 3));
        QCOMPARE(frameOf(shop, 2), str("60.00,40.00 110.00,40.00"));
        // Now it is what was drawn.
        action(shop.window, "Undo")->trigger();
        QVERIFY(hasObjects(shop, 2));
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{});
    }

    void drawsFastAndSelectsTheLast() {
        Workshop shop(2);
        shop.click({10, 20});
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        QVERIFY(shop.settles());
        action(shop.window, "Rectangle")->trigger();
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        // Nothing is read from the host in between.
        for (const double x : {200.0, 300.0, 400.0}) {
            shop.press({x, 200});
            shop.go({x + 30, 230});
            shop.release({x + 30, 230});
        }
        QCOMPARE(objectsIn(shop.project()), std::size_t(2));
        QVERIFY(hasObjects(shop, 5));
        QVERIFY(shop.settles());
        const auto& all = shop.project().view()->sheets[0].layers[0].drawables;
        QVERIFY(isSelected(shop, {all[4]->id}));
        QVERIFY(placeOf(shop.project().view(), all[4]->id.toLatin1())->x > 350);
        QVERIFY(shop.settles());
        QCOMPARE(shop.selected(), QStringList{all[4]->id});
        QCOMPARE(shop.known(), QStringList{all[4]->id});
    }

    void drawsOnTheActiveLayer() {
        Workshop shop(0);
        QCOMPARE(run(shop.project(), "layer.add", obj({{"sheet", "s1"}, {"name", "Upper"}})),
                 QString());
        QVERIFY(until([&] { return shop.project().view()->sheets[0].layers.size() == 2; }));
        const doc::Id upper = layerIds(shop)[1];
        const doc::Id lower = layerIds(shop)[0];
        const auto isActive = [&](const doc::Id& id) {
            return run(shop.project(), "layer.set-active", obj({{"id", id}})).isEmpty() &&
                   until([&] { return shop.project().view()->sheets[0].activeLayer == id; });
        };
        const auto inUpper = [&] {
            return shop.project().view()->sheets[0].layers[1].drawables.size();
        };
        QVERIFY(isActive(upper));
        action(shop.window, "Circle")->trigger();
        const Strip strip{shop};
        const QString usual = strip.hint();
        strip.type(str("x 100 y 100 diameter 40"));
        strip.enter("x");
        QVERIFY(hasObjects(shop, 1));
        QCOMPARE(inUpper(), std::size_t(1));

        // Locked, or hidden: it says so before anybody tries, and again when they do.
        struct Way {
            const char* command;
            const char* argument;
            bool value;
            QString says;
        };
        for (const Way& way :
             {Way{"layer.lock", "locked", true,
                  str("The layer Upper is locked. Unlock it or choose another one.")},
              Way{"layer.show", "visible", false,
                  str("The layer Upper is hidden. Show it or choose another one.")}}) {
            shop.messages.clear();
            const auto set = [&](bool value) {
                return run(shop.project(), way.command,
                           obj({{"id", upper}, {way.argument, value}}));
            };
            QCOMPARE(set(way.value), QString());
            QVERIFY(until([&] { return strip.hint() == way.says; }));
            strip.type(str("x 150"));
            QVERIFY(!strip.button("finish").isEnabled());
            strip.enter("x");
            QCOMPARE(shop.messages, QStringList{way.says});
            shop.key(Qt::Key_Escape); // what was typed
            shop.press({200, 200});
            shop.go({230, 230});
            shop.release({230, 230});
            QVERIFY(shop.messages.size() >= 2);
            QCOMPARE(shop.messages.back(), way.says);
            QVERIFY(shop.settles());
            QCOMPARE(objectsIn(shop.project()), std::size_t(1));
            // Another layer will do.
            QVERIFY(isActive(lower));
            QVERIFY(until([&] { return strip.hint() == usual; }));
            QVERIFY(isActive(upper));
            QVERIFY(until([&] { return strip.hint() == way.says; }));
            QCOMPARE(set(!way.value), QString());
            QVERIFY(until([&] { return strip.hint() == usual; }));
        }
        strip.type(str("x 150"));
        strip.enter("x");
        QVERIFY(hasObjects(shop, 2));
        QCOMPARE(inUpper(), std::size_t(2));
    }

    // The window does not know yet that the layer is locked, or gone.
    void drawingIsRefused() {
        Workshop shop(1);
        action(shop.window, "Rectangle")->trigger();
        QVERIFY(shop.settles());
        QVERIFY(shop.isDoneUnseen("layer.lock", obj({{"id", "l1"}})));
        shop.press({200, 200});
        shop.go({230, 230});
        shop.release({230, 230});
        QCOMPARE(shop.messages, QStringList{});
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QVERIFY2(shop.messages[0].endsWith(str(" Nothing was drawn.")),
                 qPrintable(shop.messages[0]));
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
        // It can be drawn once it is unlocked, and there is no trace of the refused one.
        QVERIFY(doneAt(shop.agent->command("layer.lock", obj({{"id", "l1"}, {"locked", false}}))) >
                0);
        QVERIFY(shop.settles());
        shop.press({300, 200});
        shop.go({330, 230});
        shop.release({330, 230});
        QVERIFY(hasObjects(shop, 2));
    }

    void leavesTheTools() {
        MainWindow window(hosts());
        window.show();
        QVERIFY(!action(window, "Rectangle")->isEnabled());
        QVERIFY(!action(window, "Select")->isEnabled());

        Workshop shop(1);
        const Strip strip{shop};
        QVERIFY(action(shop.window, "Select")->isChecked());
        QVERIFY(!strip.panel());
        action(shop.window, "Rectangle")->trigger();
        QVERIFY(!action(shop.window, "Select")->isChecked());
        // Escape first gives up what is typed, wherever the keyboard is, and then the tool.
        strip.type(str("width 33"));
        QTest::keyClick(&strip.number("width"), Qt::Key_Escape);
        QVERIFY(strip.panel());
        QVERIFY(shop.canvas().hasFocus());
        shop.press({200, 200});
        shop.go({230, 230});
        shop.key(Qt::Key_Escape);
        QVERIFY(strip.panel());
        shop.release({230, 230});
        shop.key(Qt::Key_Escape);
        QVERIFY(!strip.panel());
        QVERIFY(action(shop.window, "Select")->isChecked());
        QVERIFY(!shop.canvas().drawing());
        // One tool for the other, the button on the strip, and Select.
        action(shop.window, "Star")->trigger();
        action(shop.window, "Circle")->trigger();
        QVERIFY(&strip.number("diameter"));
        QVERIFY(until([&] { return shop.window.findChildren<DrawPanel*>().size() == 1; }));
        QVERIFY(press(strip.panel(), "Close"));
        QVERIFY(!strip.panel() && !shop.canvas().drawing());
        action(shop.window, "Circle")->trigger();
        action(shop.window, "Select")->trigger();
        QVERIFY(!strip.panel() && !shop.canvas().drawing());
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));

        // There is room for one strip that asks for numbers.
        action(shop.window, "Select All")->trigger();
        const Below panel{shop};
        action(shop.window, "Join > By Coincident Nodes...")->trigger();
        QVERIFY(panel.path());
        action(shop.window, "Circle")->trigger();
        QVERIFY(!panel.path() && strip.panel());
        action(shop.window, "Join > By Coincident Nodes...")->trigger();
        QVERIFY(panel.path() && !strip.panel());
        QVERIFY(action(shop.window, "Select")->isChecked());

        // And it goes with the project.
        action(shop.window, "Line")->trigger();
        shop.click({200, 200});
        QVERIFY(killHost(shop.window.project(0)));
        QVERIFY(!strip.panel() && !shop.canvas().drawing());
        QVERIFY(!action(shop.window, "Line")->isEnabled());
        QVERIFY(action(shop.window, "Select")->isChecked());
    }

    void typesWhileDragging() {
        Workshop shop(0);
        shop.canvas().setSnapping(false);
        action(shop.window, "Rectangle")->trigger();
        const Strip strip{shop};
        shop.click({200, 200});
        shop.go({250, 250});
        shop.key(Qt::Key_6);
        QVERIFY(strip.number("width").hasFocus());
        QTest::keyClicks(&strip.number("width"), typed("0.5"));
        QCOMPARE(strip.number("width").text(), typed("60.5"));
        // The mouse goes on, and changes the height only.
        const QString height = strip.number("height").text();
        shop.go({250, 300});
        QCOMPARE(strip.number("width").text(), typed("60.5"));
        QVERIFY(strip.number("height").text() != height);
        strip.type(str("height 20"));
        strip.enter("height");
        QVERIFY(hasObjects(shop, 1));
        const geom::Bounds all = contoursOf(shop, 0)[0].bounds();
        QVERIFY(std::abs(all.max.x - all.min.x - 60.5) < 1e-9);
        QVERIFY(std::abs(all.max.y - all.min.y - 20.0) < 1e-9);

        // What it needs is said while it is typed.
        strip.type(str("radius 11"));
        QCOMPARE(strip.hint(), str("The corner radius can be at most half of the shorter side."));
        QVERIFY(!strip.button("finish").isEnabled());
        strip.type(str("radius -"));
        QVERIFY(strip.hint().startsWith(str("Corner radius:")));
        strip.type(str("radius 10"));
        QVERIFY(strip.button("finish").isEnabled());

        // The size is there again the next time, the place and the corners are not.
        strip.enter("radius");
        QVERIFY(hasObjects(shop, 2));
        action(shop.window, "Select")->trigger();
        action(shop.window, "Rectangle")->trigger();
        QCOMPARE(strip.number("width").text(), typed("60.5"));
        QCOMPARE(strip.number("height").text(), str("20"));
        QCOMPARE(strip.number("radius").text(), str("0"));
        QCOMPARE(strip.number("x").text(), str("0"));
    }

    void drawStripsFitSmallScreens() {
        std::vector<const DrawTool*> all{&textTool(true)};
        for (const DrawTool& tool : drawTools())
            all.push_back(&tool);
        for (const DrawTool* tool : all) {
            const DrawPanel panel(*tool);
            const int width = panel.minimumSizeHint().width();
            QVERIFY2(width > 0 && width <= 1000,
                     qPrintable(str("%1: %2").arg(QLatin1String(tool->title)).arg(width)));
        }
    }

    // ---- Drawing, from the review of M5-03

    // How much of the picture has the colour of what is being drawn, or is selected.
    static int marked(Workshop& shop) {
        const QImage image = shop.canvas().grab().toImage();
        int n = 0;
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x) {
                const QColor c = image.pixelColor(x, y);
                n += c.blue() > 200 && c.red() < 120;
            }
        return n;
    }

    // The host stops with a shape on its way to it, and nobody will ever answer for that.
    void leavesNoTraceAfterACrash() {
        Workshop shop(0);
        QVERIFY(shop.settles());
        QCOMPARE(marked(shop), 0);
        action(shop.window, "Rectangle")->trigger();
        const Process host(pidOf(shop.project().path()));
        QVERIFY(host.hold());
        shop.press({200, 200});
        shop.go({250, 250});
        shop.release({250, 250});
        QVERIFY(marked(shop) > 0);
        ProjectTab* tab = shop.window.project(0);
        QVERIFY(killHost(tab));
        QVERIFY(press(tab, "Reopen"));
        QVERIFY(shows(shop.window, 0));
        QVERIFY(until([&] { return shop.canvas().isSharp(); }));
        QCOMPARE(objectsIn(tab->client()), std::size_t(0));
        QCOMPARE(marked(shop), 0);
    }

    // Unlocked again, the same numbers are as good as before.
    void drawsTheSameNumbersOnceItCan() {
        Workshop shop(1);
        action(shop.window, "Circle")->trigger();
        const Strip strip{shop};
        strip.type(str("x 200 y 100 diameter 40"));
        QVERIFY(shop.settles());
        QVERIFY(shop.isDoneUnseen("layer.lock", obj({{"id", "l1"}})));
        strip.enter("diameter");
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QVERIFY(doneAt(shop.agent->command("layer.lock", obj({{"id", "l1"}, {"locked", false}}))) >
                0);
        QVERIFY(shop.settles());
        QVERIFY(strip.button("finish").isEnabled());
        strip.enter("diameter");
        QVERIFY(hasObjects(shop, 2));
    }

    // A number that is shown already is typed as well as any other.
    void typesWhatIsShown() {
        Workshop shop(0);
        shop.canvas().setSnapping(false);
        action(shop.window, "Circle")->trigger();
        const Strip strip{shop};
        strip.type(str("x 200 y 100 diameter 5"));
        strip.enter("diameter");
        QVERIFY(hasObjects(shop, 1));
        QCOMPARE(strip.number("diameter").text(), str("5"));
        shop.key(Qt::Key_5);
        QVERIFY(strip.number("diameter").hasFocus());
        QVERIFY(shop.canvas().drawing()->isTyped(2));
        shop.click({300, 200});
        QVERIFY(hasObjects(shop, 2));
        const geom::Bounds all = contoursOf(shop, 1)[0].bounds();
        QVERIFY(std::abs(all.max.x - all.min.x - 5.0) < 1e-6);
    }

    // And in the field, in place of the number that stands there.
    void typesTheSameInAField() {
        Workshop shop(0);
        action(shop.window, "Circle")->trigger();
        const Strip strip{shop};
        strip.type(str("x 200 y 100 diameter 5"));
        strip.enter("diameter");
        QVERIFY(hasObjects(shop, 1));
        QVERIFY(!strip.button("finish").isEnabled()); // the same once more has to be meant
        strip.type(str("diameter 5"));
        QVERIFY(strip.button("finish").isEnabled());
        strip.enter("diameter");
        QVERIFY(hasObjects(shop, 2));
    }

    // The same with a hand that is not quite still between the digits.
    void typesOnWhileTheMouseMoves() {
        Workshop shop(0);
        shop.canvas().setSnapping(false);
        action(shop.window, "Rectangle")->trigger();
        const Strip strip{shop};
        // A pixel is a mm.
        shop.canvas().zoomBy(1.0 / shop.canvas().camera().scale());
        const QPoint from = shop.at({200, 200});
        QTest::mouseClick(&shop.canvas(), Qt::LeftButton, {}, from);
        QTest::mouseMove(&shop.canvas(), from + QPoint(5, 30));
        const QString shown = strip.number("width").text();
        QCOMPARE(shown, str("5"));
        QTest::keyClicks(&shop.canvas(), shown);
        QTest::mouseMove(&shop.canvas(), from + QPoint(6, 30));
        QTest::keyClicks(QApplication::focusWidget(), str("0"));
        QCOMPARE(strip.number("width").text(), shown + u'0');
    }

    // The buttons of the strip leave the keyboard where it is of use.
    void buttonsKeepTheKeyboard_data() {
        QTest::addColumn<QString>("button");
        QTest::newRow("draw") << str("finish");
        QTest::newRow("point") << str("point");
    }
    void buttonsKeepTheKeyboard() {
        QFETCH(QString, button);
        Workshop shop(0);
        const bool isPoint = button == u"point";
        action(shop.window, isPoint ? "Line" : "Circle")->trigger();
        const Strip strip{shop};
        strip.type(isPoint ? str("x 100 y 100") : str("x 200 y 100 diameter 40"));
        QPushButton& pressed = strip.button(button.toLatin1());
        QWidget* before = QApplication::focusWidget();
        QVERIFY(before);
        QTest::mouseClick(&pressed, Qt::LeftButton);
        QVERIFY(!pressed.isEnabled());
        QCOMPARE(QApplication::focusWidget(), before); // a click leaves it there
        QTest::keyClick(QApplication::focusWidget(), Qt::Key_Space);
        QVERIFY(strip.panel()); // as it is on Close otherwise

        // Pressed with the keyboard, it goes on to the next number.
        strip.type(isPoint ? str("x 150 y 100") : str("x 250 y 100 diameter 40"));
        pressed.setFocus(Qt::TabFocusReason);
        QVERIFY(pressed.hasFocus());
        QTest::keyClick(&pressed, Qt::Key_Space);
        QVERIFY(!pressed.isEnabled());
        QVERIFY(strip.number("x").hasFocus());
        QVERIFY(strip.number("x").hasSelectedText());
    }

    // Right after a shape was made by numbers, Ctrl+Z is about the shape.
    void undoesWhatWasTyped() {
        Workshop shop(0);
        action(shop.window, "Circle")->trigger();
        const Strip strip{shop};
        strip.type(str("x 200 y 100 diameter 40"));
        strip.enter("diameter");
        QVERIFY(hasObjects(shop, 1));
        QVERIFY(shop.settles());
        QTest::keyClick(QApplication::focusWidget(), Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(hasObjects(shop, 0));
        // While something is typed it is about that.
        strip.type(str("diameter 60"));
        QTest::keyClick(QApplication::focusWidget(), Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(strip.number("diameter").text() != str("60"));
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(0));
    }

    // While a line is drawn, Delete and the arrows are not about the object made before it.
    void keysLeaveTheLastOneAlone_data() {
        QTest::addColumn<Qt::Key>("key");
        QTest::newRow("arrow") << Qt::Key_Right;
        QTest::newRow("delete") << Qt::Key_Delete;
    }
    void keysLeaveTheLastOneAlone() {
        QFETCH(Qt::Key, key);
        Workshop shop(0);
        shop.canvas().setSnapping(false);
        action(shop.window, "Line")->trigger();
        shop.click({100, 100});
        shop.click({200, 100});
        shop.key(Qt::Key_Return);
        QVERIFY(hasObjects(shop, 1));
        QVERIFY(isSelected(shop, {shop.project().view()->sheets[0].layers[0].drawables[0]->id}));
        const QString frame = frameOf(shop, 0);
        shop.click({100, 200});
        shop.click({200, 200});
        shop.key(key);
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
        QCOMPARE(frameOf(shop, 0), frame);
        QVERIFY(shop.canvas().drawing()->isBegun());
        // Neither from the menu, until it is done.
        QVERIFY(!action(shop.window, "Delete")->isEnabled());
        shop.key(Qt::Key_Escape);
        QVERIFY(action(shop.window, "Delete")->isEnabled());
        shop.key(key);
        QVERIFY(until([&] { return objectsIn(shop.project()) == 0 || frameOf(shop, 0) != frame; }));
    }

    // A line that the project refuses is still there to be put right.
    void refusedLineIsKept() {
        Workshop shop(1);
        action(shop.window, "Line")->trigger();
        QVERIFY(shop.settles());
        for (const geom::Vec2 at : {geom::Vec2{200, 200}, {250, 200}, {250, 250}})
            shop.click(at);
        QVERIFY(shop.isDoneUnseen("layer.lock", obj({{"id", "l1"}})));
        shop.key(Qt::Key_Return);
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QVERIFY(shop.canvas().drawing()->isBegun());
    }

    // What the window shows is gone in the middle of a line, and then the line is, too.
    void sheetGoesWhileItDraws() {
        Workshop shop(1);
        QCOMPARE(run(shop.project(), "sheet.add", obj({{"name", "Other"}})), QString());
        QVERIFY(until([&] { return shop.project().view()->sheets.size() == 2; }));
        const doc::Id shown = shop.canvas().sheet();
        action(shop.window, "Line")->trigger();
        const Strip strip{shop};
        shop.click({200, 200});
        shop.click({250, 200});
        QVERIFY(!action(shop.window, "Delete")->isEnabled());
        QVERIFY(doneAt(shop.agent->command("sheet.remove", obj({{"id", shown}}))) > 0);
        QVERIFY(until([&] { return shop.canvas().sheet() != shown; }));
        QVERIFY(strip.panel() && !shop.canvas().drawing()->isBegun());
        QVERIFY(action(shop.window, "Delete")->isEnabled());
        shop.click({200, 200});
        shop.click({250, 200});
        shop.key(Qt::Key_Return);
        QVERIFY(hasObjects(shop, 1));
        QCOMPARE(shop.messages, QStringList{});
    }

    // Nobody answers for what is drawn while the project is about to close.
    void drawsOnAfterACancelledClose() {
        Workshop shop(1);
        QVERIFY(shop.settles());
        action(shop.window, "Line")->trigger();
        shop.click({200, 200}); // a first point alone is not asked about
        const Process host(pidOf(shop.project().path()));
        QVERIFY(host.hold());
        shop.window.project(0)->close();
        // After the host was asked.
        shop.click({250, 200});
        QTest::qWait(50);
        shop.go({250, 250});
        QVERIFY(shop.canvas().drawing()->isBegun());
        QVERIFY(host.goOn());
        QMessageBox* box = question(shop.window);
        QVERIFY(box && box->text().startsWith(str("What you are drawing")));
        QVERIFY(press(box, "Cancel"));
        QVERIFY(until([&] { return shop.window.project(0)->isReady(); }));
        QVERIFY(shop.canvas().drawing()->isBegun());
        shop.go({250, 240});
        shop.key(Qt::Key_Return);
        QVERIFY(hasObjects(shop, 2));
        QVERIFY(until([&] { return shop.canvas().isSharp(); }));
    }

    // A line that is finished while the project is about to close waits for the answer, and is made
    // when the project stays.
    void drawnWhileItCloses() {
        Workshop shop(1);
        QVERIFY(shop.settles());
        action(shop.window, "Line")->trigger();
        const Process host(pidOf(shop.project().path()));
        QVERIFY(host.hold());
        shop.window.project(0)->close();
        QTest::qWait(50);
        shop.click({200, 200});
        shop.click({250, 200});
        shop.key(Qt::Key_Return);
        QVERIFY(!shop.canvas().drawing()->isBegun());
        QVERIFY(host.goOn());
        QMessageBox* box = question(shop.window);
        QVERIFY(box);
        QVERIFY(press(box, "Cancel"));
        QVERIFY(until([&] { return shop.window.project(0)->isReady(); }));
        QVERIFY(hasObjects(shop, 2));
        QCOMPARE(shop.messages, QStringList{});
    }

    // A number that was typed and refused is still the one that is made.
    void refusedNumbersAreKept() {
        Workshop shop(1);
        action(shop.window, "Circle")->trigger();
        const Strip strip{shop};
        strip.type(str("x 200 y 100"));
        strip.type(str("diameter 40"));
        strip.enter("diameter");
        QVERIFY(hasObjects(shop, 2));
        strip.type(str("x 3000000000"));
        strip.enter("x");
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        // As the window reads it. A locale may write an exponent in another way.
        QCOMPARE(shell::readNumber(strip.number("x").text()), std::optional(3e9));
        QVERIFY(shop.canvas().drawing()->isTyped(0));
        strip.type(str("x 300"));
        strip.enter("x");
        QVERIFY(hasObjects(shop, 3));
        QCOMPARE(frameOf(shop, 2), str("280.00,80.00 320.00,120.00"));
    }

    // From a field as well as from the picture.
    void redoesFromAField() {
        Workshop shop(0);
        action(shop.window, "Circle")->trigger();
        const Strip strip{shop};
        strip.type(str("x 200 y 100 diameter 40"));
        strip.enter("diameter");
        QVERIFY(hasObjects(shop, 1));
        QVERIFY(shop.settles());
        const auto send = [&](QKeySequence::StandardKey which) {
            QVERIFY(strip.number("diameter").hasFocus());
            QTest::keySequence(&strip.number("diameter"), QKeySequence(which));
        };
        send(QKeySequence::Undo);
        QVERIFY(hasObjects(shop, 0));
        QVERIFY(shop.settles());
        send(QKeySequence::Redo);
        QVERIFY(hasObjects(shop, 1));
        QCOMPARE(shop.messages, QStringList{});
    }

    // Undo right after a digit typed over the picture is about the digit.
    void undoesADigitOverThePicture_data() {
        QTest::addColumn<bool>("isBegun");
        QTest::newRow("of a shape") << true;
        QTest::newRow("before a shape") << false;
    }
    void undoesADigitOverThePicture() {
        QFETCH(bool, isBegun);
        Workshop shop(1);
        shop.canvas().setSnapping(false);
        action(shop.window, "Rectangle")->trigger();
        const Strip strip{shop};
        shop.canvas().setFocus();
        if (isBegun)
            shop.click({200, 200});
        shop.go({240, 230});
        shop.go({250, 240});
        QTest::keyClicks(&shop.canvas(), str("7"));
        QCOMPARE(strip.number("width").text(), str("7"));
        QTest::keyClick(QApplication::focusWidget(), Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(shop.settles());
        QCOMPARE(shop.canvas().drawing()->isBegun(), isBegun);
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
        // The digit is what went.
        QVERIFY(strip.number("width").text() != str("7"));
        QVERIFY(shop.canvas().drawing()->numbers()[2] != 7.0);
    }

    // With several digits, too, and over a number that was typed before.
    void undoesAllDigitsOverThePicture() {
        Workshop shop(1);
        shop.canvas().setSnapping(false);
        action(shop.window, "Rectangle")->trigger();
        const Strip strip{shop};
        shop.click({200, 200});
        shop.go({240, 230});
        shop.go({250, 240});
        const double width = shop.canvas().drawing()->numbers()[2];
        QVERIFY(width > 0.0);
        const auto undo = [&] {
            QTest::keyClick(QApplication::focusWidget(), Qt::Key_Z, Qt::ControlModifier);
        };
        QTest::keyClicks(&shop.canvas(), str("7"));
        QTest::keyClicks(QApplication::focusWidget(), str("5"));
        QCOMPARE(shop.canvas().drawing()->numbers()[2], 75.0);
        for (int i = 0; i < 2 && strip.number("width").isUndoAvailable(); ++i)
            undo();
        QCOMPARE(shop.canvas().drawing()->numbers()[2], width);
        QVERIFY(shop.canvas().drawing()->isBegun());
        // The mouse has it again.
        shop.go({280, 240});
        QVERIFY(std::abs(shop.canvas().drawing()->numbers()[2] - width - 30.0) < 2.0);
        shop.go({250, 240});

        strip.type(str("width 60"));
        shop.canvas().setFocus();
        QTest::keyClicks(&shop.canvas(), str("8"));
        QCOMPARE(shop.canvas().drawing()->numbers()[2], 8.0);
        undo();
        QCOMPARE(shop.canvas().drawing()->numbers()[2], 60.0);
        QVERIFY(shop.canvas().drawing()->isBegun());
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
    }

    // ---- Scissors

    // The strip of the scissors, while they are in the hand.
    static QWidget* cutStrip(Workshop& shop) {
        const auto all = shop.window.findChildren<QWidget*>(str("cutPanel"));
        for (QWidget* one : all)
            if (!one->isHidden())
                return one;
        return nullptr;
    }
    static QString cutHint(Workshop& shop) {
        return cutStrip(shop)->findChild<QLabel*>(str("hint"))->text();
    }
    static double lengthOf(Workshop& shop) {
        double length = 0.0;
        for (const auto& layer : shop.project().view()->sheets[0].layers)
            for (const auto& one : layer.drawables)
                for (const geom::Contour& contour : one->contours)
                    length += contour.length();
        return length;
    }
    // Points there and cuts. What went is what was marked, in one step.
    static void cutsWhatItShows(Workshop& shop, geom::Vec2 at, double length) {
        shop.go(at + geom::Vec2{0.0, 40.0});
        shop.go(at);
        QVERIFY(shop.canvas().piece());
        const double marked = shop.canvas().piece()->length();
        QVERIFY2(std::abs(marked - length) < 1e-6, qPrintable(QString::number(marked)));
        const double before = lengthOf(shop);
        const auto revision = shop.project().view()->revision;
        shop.click(at);
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{});
        QCOMPARE(shop.project().view()->revision, revision + 1);
        QVERIFY(std::abs(before - lengthOf(shop) - marked) < 1e-6);
        QVERIFY(shop.canvas().isPicking());
    }

    void cutsPieces() {
        Workshop shop(2);
        line(shop, {30, 0}, {30, 60});
        line(shop, {50, 0}, {50, 60});
        shop.click({110, 25});
        QVERIFY(isSelected(shop, {str("v2")}));
        action(shop.window, "Scissors")->trigger();
        QVERIFY(action(shop.window, "Scissors")->isChecked() && cutStrip(shop));
        QVERIFY(!action(shop.window, "Select")->isChecked());

        cutsWhatItShows(shop, {40, 10}, 20); // between two others
        QCOMPARE(contoursOf(shop, 0).size(), std::size_t(1));
        QVERIFY(!contoursOf(shop, 0)[0].closed());
        QCOMPARE(contoursOf(shop, 0)[0].length(), 140.0);
        cutsWhatItShows(shop, {30, 55}, 20); // up to the end of an open one
        QCOMPARE(frameOf(shop, 2), str("30.00,0.00 30.00,40.00"));
        cutsWhatItShows(shop, {50, 25}, 30); // out of the middle, so that two are left
        QCOMPARE(objectsIn(shop.project()), std::size_t(5));
        // A click selects nothing, and what is selected stays so.
        QCOMPARE(shop.selected(), QStringList{str("v2")});
        for (int i = 0; i < 3; ++i)
            action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return contoursOf(shop, 0)[0].closed(); }));
        QCOMPARE(objectsIn(shop.project()), std::size_t(4));
        QCOMPARE(frameOf(shop, 2), str("30.00,0.00 30.00,60.00"));
    }

    // Through itself, in a group, and all of an object.
    void cutsOtherOutlines() {
        Workshop shop(0);
        QCOMPARE(run(shop.project(), "draw.polyline",
                     obj({{"on", "l1"},
                          {"points", QJsonArray{QJsonArray{100, 100}, QJsonArray{200, 100},
                                                QJsonArray{200, 150}, QJsonArray{150, 150},
                                                QJsonArray{150, 50}}}})),
                 QString());
        rectangleAt(shop, {300, 100}, 50, 50);
        line(shop, {320, 80}, {320, 200});
        line(shop, {340, 80}, {340, 200});
        rectangleAt(shop, {400, 100}, 50, 50);
        line(shop, {450, 120}, {500, 120});
        QVERIFY(hasObjects(shop, 6));
        QCOMPARE(run(shop.project(), "arrange.group", obj({{"objects", "v2 v3"}})), QString());
        QVERIFY(shop.settles());
        action(shop.window, "Scissors")->trigger();
        cutsWhatItShows(shop, {200, 125}, 200); // the loop
        cutsWhatItShows(shop, {330, 100}, 20);  // of an object in a group
        cutsWhatItShows(shop, {320, 190}, 50);
        // What it meets at its ends only goes as a whole, and is marked as a whole.
        const std::size_t before = objectsIn(shop.project());
        cutsWhatItShows(shop, {480, 120}, 50);
        QCOMPARE(objectsIn(shop.project()), before - 1);
        action(shop.window, "Undo")->trigger();
        QVERIFY(hasObjects(shop, before));
    }

    void saysWhyItCutsNothing() {
        Workshop shop(3); // v1 to v3, which do not meet
        // The mouse is on whole pixels, so they have to meet at one. The strip of the tool can move
        // the sheet, by as much as the font is large.
        action(shop.window, "Scissors")->trigger();
        QVERIFY(shop.settles());
        const geom::Vec2 pixel = shop.canvas().camera().toSheet(shop.at({30, 100}));
        line(shop, {pixel.x, pixel.y - 20}, {pixel.x, pixel.y + 20});
        line(shop, {260, 20}, {290, 20}); // touches v3
        line(shop, {pixel.x - 20, pixel.y}, {pixel.x + 20, pixel.y});
        QCOMPARE(run(shop.project(), "boolean.union", obj({{"objects", "v2 v3"}})), QString());
        line(shop, {300, 10}, {300, 60});
        QCOMPARE(run(shop.project(), "layer.add", obj({{"sheet", "s1"}, {"name", "Locked"}})),
                 QString());
        QVERIFY(shop.settles());
        const doc::Id upper = layerIds(shop)[1];
        QCOMPARE(
            run(shop.project(), "draw.line",
                obj({{"on", upper}, {"from", QJsonArray{400, 10}}, {"to", QJsonArray{400, 60}}})),
            QString());
        QCOMPARE(run(shop.project(), "layer.lock", obj({{"id", upper}})), QString());
        QVERIFY(shop.settles());
        action(shop.window, "Scissors")->trigger();
        const QString usual = cutHint(shop);
        const auto revision = shop.project().view()->revision;
        struct Case {
            geom::Vec2 at;
            const char* says;
        };
        for (const auto& [at, says] :
             // This one first: the message of a click can make the sheet a pixel lower.
             {Case{pixel, "Outlines meet here. Point at the piece that is to go."},
              Case{{300, 30}, "This outline meets nothing, so there is no piece to cut off."},
              Case{{400, 30}, "This outline is on a locked layer."},
              Case{{210, 25},
                   "Nothing would be left of this outline. Ungroup the object, or break it apart "
                   "into outlines, to remove one of them."}}) {
            shop.go(at);
            QCOMPARE(cutHint(shop), str(says));
            QVERIFY(!shop.canvas().piece());
            shop.click(at);
            QCOMPARE(shop.messages, QStringList{str(says)});
            shop.messages.clear();
            shop.go({250, 250});
            QCOMPARE(cutHint(shop), usual);
        }
        shop.click({250, 250});
        QCOMPARE(shop.messages, QStringList{str("There is no outline here.")});
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, revision);
    }

    // The next click may come before the first is done.
    void cutsFast() {
        Workshop shop(1);
        line(shop, {30, 0}, {30, 60});
        line(shop, {50, 0}, {50, 60});
        action(shop.window, "Scissors")->trigger();
        auto revision = shop.project().view()->revision;
        shop.click({40, 10});
        const auto marked = shop.canvas().piece();
        QVERIFY(marked);
        shop.go({40, 40});
        if (shop.project().view()->revision == revision)
            QVERIFY(shop.canvas().piece() == marked); // until it is gone
        shop.click({40, 40});
        QVERIFY(shop.settles());
        QVERIFY(until([&] { return shop.project().view()->revision == revision + 2; }));
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{});
        QCOMPARE(contoursOf(shop, 0)[0].length() + contoursOf(shop, 1)[0].length(), 120.0);

        // Three before the first is done, and one of them again.
        action(shop.window, "Undo")->trigger();
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return shop.project().view()->revision == revision + 4; }));
        QVERIFY(shop.settles());
        shop.click({40, 10});
        shop.click({40, 40});
        shop.click({60, 25});
        shop.click({40, 40});
        QVERIFY(until([&] { return shop.project().view()->revision == revision + 7; }));
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{});
        QCOMPARE(shop.project().view()->revision, revision + 7);
        for (int i = 0; i < 3; ++i)
            action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return shop.project().view()->revision == revision + 10; }));
        action(shop.window, "Redo")->trigger();
        action(shop.window, "Redo")->trigger();
        QVERIFY(until([&] { return shop.project().view()->revision == revision + 12; }));
        QVERIFY(shop.settles());
        revision += 10;

        // A double click is one.
        shop.go({30, 5});
        const QPoint at = shop.at({30, 5});
        QTest::mouseClick(&shop.canvas(), Qt::LeftButton, {}, at);
        QTest::mouseDClick(&shop.canvas(), Qt::LeftButton, {}, at);
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, revision + 3);

        // A click that waits is given up with the tool, and with the sheet it was on.
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return shop.project().view()->revision == revision + 4; }));
        action(shop.window, "Duplicate Sheet")->trigger();
        QVERIFY(until([&] { return shop.canvas().sheet() != str("s1"); }));
        for (const bool isLeft : {true, false}) {
            Lists{shop}.choose("sheets", 0);
            QCOMPARE(shop.canvas().sheet(), str("s1"));
            QVERIFY(shop.settles());
            const auto before = shop.project().view()->revision;
            shop.click({30, 5});
            shop.click({50, 5});
            if (isLeft)
                shop.key(Qt::Key_Escape);
            else
                Lists{shop}.choose("sheets", 1);
            // Also if the scissors are taken up again at once.
            if (isLeft)
                action(shop.window, "Scissors")->trigger();
            QVERIFY(shop.settles());
            QVERIFY(shop.settles());
            QCOMPARE(shop.messages,
                     QStringList{isLeft ? str("What was still waiting to be done was left out.")
                                        : str("Another sheet is shown by now. Nothing was cut.")});
            shop.messages.clear();
            QCOMPARE(shop.project().view()->revision, before + 1);
            action(shop.window, "Undo")->trigger();
            QVERIFY(until([&] { return shop.project().view()->revision == before + 2; }));
            action(shop.window, "Scissors")->trigger();
        }
    }

    void cutIsRefused() {
        Workshop shop(1);
        line(shop, {30, 0}, {30, 60});
        line(shop, {50, 0}, {50, 60});
        action(shop.window, "Scissors")->trigger();
        // What it was cut by has gone elsewhere, and the window does not know yet.
        QVERIFY(shop.settles());
        shop.go({40, 10});
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", "v2"}, {"by", QJsonArray{5, 0}}})));
        shop.click({40, 10});
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QCOMPARE(shop.messages.takeFirst(),
                 str("Another program changed this meanwhile: v2. Nothing was cut."));
        QVERIFY(shop.settles());
        QVERIFY(contoursOf(shop, 0)[0].closed());
        // The new piece is marked without a move of the mouse.
        QVERIFY(until([&] {
            return shop.canvas().piece() && std::abs(shop.canvas().piece()->length() - 15) < 1e-9;
        }));
        cutsWhatItShows(shop, {40, 10}, 15);
    }

    void leavesTheScissors() {
        Workshop shop(1);
        line(shop, {30, 0}, {30, 60});
        const Strip strip{shop};
        const auto isLeft = [&] {
            return !cutStrip(shop) && !shop.canvas().isPicking() && !shop.canvas().piece();
        };
        QAction* scissors = action(shop.window, "Scissors");
        scissors->trigger();
        shop.go({20, 10});
        QVERIFY(shop.canvas().piece());
        shop.key(Qt::Key_Escape);
        QVERIFY(isLeft() && action(shop.window, "Select")->isChecked());
        scissors->trigger();
        QVERIFY(press(cutStrip(shop), "Close"));
        QVERIFY(isLeft() && shop.canvas().hasFocus());
        scissors->trigger();
        action(shop.window, "Circle")->trigger();
        QVERIFY(isLeft() && strip.panel());
        scissors->trigger();
        QVERIFY(!strip.panel() && !shop.canvas().drawing() && cutStrip(shop));
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Join > By Coincident Nodes...")->trigger();
        const Below panel{shop};
        QVERIFY(isLeft() && panel.path());
        scissors->trigger();
        QVERIFY(!panel.path() && cutStrip(shop));
        QVERIFY(cutStrip(shop)->minimumSizeHint().width() < 1000);
        QVERIFY(killHost(shop.window.project(0)));
        QVERIFY(isLeft() && !scissors->isEnabled());
    }

    // Whatever lies there: what is marked goes, or the window says why nothing does.
    void cutsWhatItShowsAnywhere() {
        Workshop shop(0);
        std::mt19937 random(11);
        std::uniform_real_distribution<double> place(20.0, 380.0);
        for (int i = 0; i < 8; ++i)
            line(shop, {place(random), place(random)}, {place(random), place(random)});
        for (int i = 0; i < 3; ++i)
            rectangleAt(shop, {place(random) * 0.6, place(random) * 0.6}, 100, 80);
        for (int i = 0; i < 3; ++i)
            QCOMPARE(run(shop.project(), "draw.circle",
                         obj({{"on", "l1"},
                              {"centre", QJsonArray{place(random), 200}},
                              {"radius", 60}})),
                     QString());
        QVERIFY(hasObjects(shop, 14));
        action(shop.window, "Scissors")->trigger();
        int cuts = 0;
        for (int i = 0; i < 60; ++i) {
            // On an outline, as anywhere else there is little to see.
            const auto& drawables = shop.project().view()->sheets[0].layers[0].drawables;
            const auto& one = *drawables[random() % drawables.size()];
            const auto& segments = one.contours[0].segments();
            shop.go({390, 390});
            const geom::Vec2 at =
                segments[random() % segments.size()].pointAt(place(random) / 400.0);
            shop.go(at);
            const auto piece = shop.canvas().piece();
            const double before = lengthOf(shop);
            shop.messages.clear();
            shop.click(at);
            QVERIFY(shop.settles());
            QCOMPARE(shop.messages.isEmpty(), piece.has_value());
            QVERIFY(std::abs(before - lengthOf(shop) - (piece ? piece->length() : 0.0)) < 1e-6);
            cuts += piece.has_value();
        }
        QVERIFY(cuts > 20);
    }

    // ---- Moving, turning and sizing by numbers

    // With one rectangle from (10, 10) to (60, 40) that is selected.
    static void takeTool(Workshop& shop) {
        shop.click({10, 25});
        QVERIFY(isSelected(shop, {str("v1")}));
        action(shop.window, "Transform Tool")->trigger();
        const Numbers numbers{shop};
        QVERIFY(numbers.panel());
        numbers.anchor(Anchor::LowerLeft);
        QVERIFY(numbers.isAt({10, 10}));
    }

    void movesByNumbers() {
        Workshop shop(1);
        const Numbers numbers{shop};
        QSettings().remove(str("transformTool"));
        shop.click({10, 25});
        action(shop.window, "Transform Tool")->trigger();
        QVERIFY(numbers.panel() && action(shop.window, "Transform Tool")->isChecked());
        QVERIFY(!action(shop.window, "Select")->isChecked());
        QVERIFY(numbers.field("toX").hasFocus());
        QVERIFY(numbers.isAt({35, 25})); // the centre at first
        QVERIFY(!numbers.can("moveTo") && !numbers.can("moveBy"));
        numbers.anchor(Anchor::LowerLeft);
        QVERIFY(numbers.isAt({10, 10}));

        numbers.enter("toX", "100.5");
        QVERIFY(numbers.brings("100.50,10.00 150.50,40.00"));
        QVERIFY(numbers.isAt({100.5, 10}));
        // Both at once.
        numbers.type("toX", "0");
        numbers.type("toY", "-5");
        QVERIFY(numbers.can("moveTo"));
        numbers.press("moveTo");
        QVERIFY(numbers.brings("0.00,-5.00 50.00,25.00"));
        QVERIFY(!numbers.can("moveTo"));
        // By some way, and once more with the same key.
        numbers.enter("byX", "20.25");
        QVERIFY(numbers.brings("20.25,-5.00 70.25,25.00"));
        QCOMPARE(numbers.shows("byX"), Numbers::local("20.25"));
        QTest::keyClick(&numbers.field("byX"), Qt::Key_Return);
        QVERIFY(numbers.brings("40.50,-5.00 90.50,25.00"));
        QVERIFY(numbers.isAt({40.5, -5}));
        QVERIFY(shop.canvas().reference() == geom::Vec2(40.5, -5));
        // Each is one step, also with the keyboard in the field.
        QTest::keyClick(&numbers.field("byX"), Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(numbers.brings("20.25,-5.00 70.25,25.00"));
        QVERIFY(numbers.isAt({20.25, -5}));
        for (int i = 0; i < 3; ++i)
            action(shop.window, "Undo")->trigger();
        QVERIFY(numbers.brings("10.00,10.00 60.00,40.00"));
        QCOMPARE(shop.messages, QStringList{});
    }

    void turnsByNumbers() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        const auto revision = shop.project().view()->revision;
        numbers.enter("angle", "90");
        QVERIFY(numbers.brings("-20.00,10.00 10.00,60.00"));
        QCOMPARE(shop.project().view()->revision, revision + 1);
        // About the same point again, though it is another corner of the box now.
        QVERIFY(numbers.isAt({10, 10}));
        for (const Anchor each : {Anchor::LowerLeft, Anchor::LowerRight})
            QVERIFY(
                !numbers.part<QToolButton>(qPrintable(str("anchor%1").arg(static_cast<int>(each))))
                     .isChecked());
        QTest::keyClick(&numbers.field("angle"), Qt::Key_Return);
        QVERIFY(numbers.brings("-40.00,-20.00 10.00,10.00"));
        action(shop.window, "Undo")->trigger();
        action(shop.window, "Undo")->trigger();
        QVERIFY(numbers.brings("10.00,10.00 60.00,40.00"));
        QVERIFY(numbers.isAt({10, 10}));

        numbers.press("mirrorSides");
        QVERIFY(numbers.brings("-40.00,10.00 10.00,40.00"));
        numbers.press("mirrorHeights");
        QVERIFY(numbers.brings("-40.00,-20.00 10.00,10.00"));
        numbers.press("mirrorHeights");
        numbers.press("mirrorSides");
        QVERIFY(numbers.brings("10.00,10.00 60.00,40.00"));
        numbers.enter("slantX", "45");
        QVERIFY(numbers.brings("10.00,10.00 90.00,40.00"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // Faster than the host answers. Each is about what the one before made.
    void ordersThatWait() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.anchor(Anchor::Centre);
        QVERIFY(numbers.isAt({35, 25}));
        numbers.enter("angle", "90"); // 20,0 50,50
        numbers.enter("byX", "10");   // 30,0 60,50, about (45, 25)
        numbers.enter("angle", "90"); // 20,10 70,40
        numbers.enter("toX", "100");  // 75,10 125,40
        QVERIFY(numbers.brings("75.00,10.00 125.00,40.00"));
        QVERIFY(numbers.isAt({100, 25}));
        for (int i = 0; i < 4; ++i)
            action(shop.window, "Undo")->trigger();
        QVERIFY(numbers.brings("10.00,10.00 60.00,40.00"));
        // A size is that of what there is then, and not of what was there when it was typed.
        numbers.anchor(Anchor::LowerLeft);
        numbers.part<QCheckBox>("proportional").setChecked(false);
        numbers.part<QComboBox>("unit").setCurrentIndex(0);
        numbers.enter("angle", "90"); // -20,10 10,60
        numbers.enter("width", "90");
        QVERIFY(numbers.brings("-80.00,10.00 10.00,60.00"));
        action(shop.window, "Undo")->trigger();
        action(shop.window, "Undo")->trigger();
        QVERIFY(numbers.brings("10.00,10.00 60.00,40.00"));
        // Nor for the next time that the tool is taken.
        numbers.enter("angle", "90");
        numbers.enter("byX", "10");
        action(shop.window, "Select")->trigger();
        QVERIFY(!numbers.panel());
        action(shop.window, "Transform Tool")->trigger();
        QVERIFY(numbers.brings("-20.00,10.00 10.00,60.00"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(numbers.brings("10.00,10.00 60.00,40.00"));
        numbers.anchor(Anchor::Centre);
        // Not for other objects.
        rectangleAt(shop, {200, 100}, 20, 20);
        numbers.enter("angle", "90");
        numbers.enter("byX", "10");
        shop.click({200, 110});
        QVERIFY(numbers.brings("20.00,0.00 50.00,50.00"));
        QCOMPARE(frameOf(shop, 1), str("200.00,100.00 220.00,120.00"));
        // Once for the tool and once for the other object.
        const QString leftOut = str("What was still waiting to be done was left out.");
        QCOMPARE(shop.messages, (QStringList{leftOut, leftOut}));
    }

    // The last of them is what the person did last, though the host has not heard of it.
    void copiesByNumbers() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        const auto frames = [&] {
            QStringList all;
            for (std::size_t i = 0; i < std::size_t(objectsIn(shop.project())); ++i)
                all << frameOf(shop, i);
            all.sort();
            return all;
        };
        const auto first = shop.selected();
        const auto revision = shop.project().view()->revision;
        QVERIFY(!numbers.can("copyBy"));
        numbers.type("byX", "0");
        QVERIFY(!numbers.can("copyBy")); // it would lie on the first
        numbers.type("byX", "100");
        numbers.field("byY").clear(); // as good as 0
        numbers.press("copyBy");
        QVERIFY(until([&] { return hasObjects(shop, 2) && shop.selected() != first; }));
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, revision + 1);
        QCOMPARE(frames(),
                 (QStringList{str("10.00,10.00 60.00,40.00"), str("110.00,10.00 160.00,40.00")}));
        QCOMPARE(shop.selected().size(), 1);
        const auto second = shop.selected();
        // The point is on the copy, and the number is still there for the next.
        QVERIFY(numbers.isAt({110, 10}));
        QCOMPARE(numbers.shows("byX"), Numbers::local("100"));
        // Return in the field moves, as before there were copies.
        QTest::keyClick(&numbers.field("byX"), Qt::Key_Return);
        QVERIFY(until([&] { return numbers.shows("toX") == Numbers::shown(210); }));
        QVERIFY(shop.settles());
        QVERIFY(hasObjects(shop, 2));
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return numbers.shows("toX") == Numbers::shown(110); }));
        QCOMPARE(shop.selected(), second);
        // What was selected before is selected again, and with a Redo the copy.
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return hasObjects(shop, 1) && shop.selected() == first; }));
        QVERIFY(shop.settles());
        QCOMPARE(shop.selected(), first);
        QVERIFY(numbers.isAt({10, 10}));
        action(shop.window, "Redo")->trigger();
        QVERIFY(until([&] { return hasObjects(shop, 2) && shop.selected() == second; }));
        QVERIFY(shop.settles());
        QVERIFY(numbers.isAt({110, 10}));
        QCOMPARE(shop.messages, QStringList{});
    }

    // The Undo takes the copy away, and with it what the numbers are for.
    void numbersForWhatAnUndoTakesAway() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        const auto first = shop.selected();
        numbers.type("byX", "100");
        numbers.field("byY").clear();
        numbers.press("copyBy");
        QVERIFY(until([&] { return hasObjects(shop, 2) && shop.selected() != first; }));
        QVERIFY(shop.settles());
        action(shop.window, "Undo")->trigger();
        numbers.enter("angle", "90");
        // The first one is selected again, so it is the one that turns.
        QVERIFY(until([&] { return hasObjects(shop, 1); }));
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("-20.00,10.00 10.00,60.00"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // Nothing is selected afterwards, if nothing was before. The tool is left then.
    void numbersForWhatAnUndoLeavesNothingOf() {
        Workshop shop(1);
        rectangleAt(shop, {110, 10}, 50, 30);
        shop.click({110, 25});
        QCOMPARE(shop.selected().size(), 1);
        action(shop.window, "Transform Tool")->trigger();
        const Numbers numbers{shop};
        QVERIFY(numbers.panel());
        action(shop.window, "Undo")->trigger();
        numbers.enter("angle", "90");
        QVERIFY(until([&] { return hasObjects(shop, 1); }));
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages,
                 QStringList{str("What was still waiting to be done was left out.")});
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 60.00,40.00"));
    }

    // Each copy is of the one before, though that is not there yet when the button is pressed.
    void copiesInARow() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        const auto first = shop.selected();
        numbers.enter("angle", "90"); // -20,10 10,60
        numbers.type("byX", "40");
        numbers.type("byY", "5");
        for (int i = 0; i < 4; ++i)
            numbers.press("copyBy");
        QVERIFY(until([&] { return hasObjects(shop, 5); }));
        QVERIFY(shop.settles());
        QVERIFY(numbers.isAt({170, 30}));
        QStringList all;
        for (std::size_t i = 0; i < 5; ++i)
            all << frameOf(shop, i);
        for (const char* one :
             {"-20.00,10.00 10.00,60.00", "20.00,15.00 50.00,65.00", "60.00,20.00 90.00,70.00",
              "100.00,25.00 130.00,75.00", "140.00,30.00 170.00,80.00"})
            QVERIFY2(all.contains(str(one)), one);
        // One step each.
        for (std::size_t i = 4; i > 0; --i) {
            const auto behind = static_cast<double>(i - 1);
            action(shop.window, "Undo")->trigger();
            QVERIFY(until([&] { return hasObjects(shop, i); }));
            QVERIFY(shop.settles());
            QVERIFY(numbers.isAt({10.0 + 40 * behind, 10.0 + 5 * behind}));
        }
        QCOMPARE(shop.selected(), first);
        // Several at once.
        for (int i = 0; i < 4; ++i)
            action(shop.window, "Redo")->trigger();
        QVERIFY(until([&] { return hasObjects(shop, 5); }));
        QVERIFY(shop.settles());
        QVERIFY(numbers.isAt({170, 30}));
        for (int i = 0; i < 4; ++i)
            action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return hasObjects(shop, 1); }));
        QVERIFY(shop.settles());
        QCOMPARE(shop.selected(), first);
        QVERIFY(numbers.isAt({10, 10}));
        QCOMPARE(shop.messages, QStringList{});
    }

    // What the person selected since stays selected.
    // Faster than the window can show each.
    void copiesUndoneByAnother() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        const auto first = shop.selected();
        numbers.type("byX", "40");
        for (std::size_t i = 2; i < 5; ++i) {
            numbers.press("copyBy");
            QVERIFY(until([&] { return hasObjects(shop, i); }));
            QVERIFY(shop.settles());
        }
        const auto last = shop.selected();
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.isDoneUnseen("project.undo", {}));
        QVERIFY(until([&] { return hasObjects(shop, 1); }));
        QVERIFY(shop.settles());
        QCOMPARE(shop.selected(), first);
        QVERIFY(numbers.isAt({10, 10}));
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.isDoneUnseen("project.redo", {}));
        QVERIFY(until([&] { return hasObjects(shop, 4); }));
        QVERIFY(shop.settles());
        QCOMPARE(shop.selected(), last);
        QVERIFY(numbers.isAt({130, 10}));
        // One made instead of those that were undone, by another way.
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.isDoneUnseen("project.undo", {}));
        QVERIFY(until([&] { return hasObjects(shop, 1); }));
        QVERIFY(shop.settles());
        numbers.type("byX", "25");
        numbers.press("copyBy");
        QVERIFY(until([&] { return hasObjects(shop, 2); }));
        QVERIFY(shop.settles());
        QVERIFY(shop.selected() != first);
        QVERIFY(numbers.isAt({35, 10}));
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return hasObjects(shop, 1); }));
        QVERIFY(shop.settles());
        QCOMPARE(shop.selected(), first);
        QVERIFY(numbers.isAt({10, 10}));
        QCOMPARE(shop.messages, QStringList{});
    }

    void copiesLeaveOtherSelectionsAlone() {
        Workshop shop(2);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.type("byY", "100");
        numbers.press("copyBy");
        QVERIFY(until([&] { return hasObjects(shop, 3); }));
        QVERIFY(shop.settles());
        shop.click({110, 25});
        QVERIFY(isSelected(shop, {str("v2")}));
        QVERIFY(shop.settles());
        action(shop.window, "Undo")->trigger();
        QVERIFY(until([&] { return hasObjects(shop, 2); }));
        QVERIFY(shop.settles());
        QVERIFY(isSelected(shop, {str("v2")}));
        action(shop.window, "Redo")->trigger();
        QVERIFY(until([&] { return hasObjects(shop, 3); }));
        QVERIFY(shop.settles());
        QVERIFY(isSelected(shop, {str("v2")}));
        QVERIFY(numbers.isAt({110, 10}));
        QCOMPARE(shop.messages, QStringList{});
    }

    void turnsClockwise() {
        QSettings().remove(str("transformTool"));
        // Remembered from before there was a direction.
        QSettings().setValue(str("transformTool/angle"), 90.0);
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        auto& direction = numbers.part<QComboBox>("direction");
        QCOMPARE(direction.currentIndex(), 0);
        numbers.press("turn");
        QVERIFY(numbers.brings("-20.00,10.00 10.00,60.00"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(numbers.brings("10.00,10.00 60.00,40.00"));
        direction.setCurrentIndex(1);
        numbers.press("turn");
        QVERIFY(numbers.brings("10.00,-40.00 40.00,10.00"));
        // Only turns have a direction.
        numbers.type("byX", "40");
        numbers.press("moveBy");
        QVERIFY(numbers.brings("50.00,-40.00 80.00,10.00"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(numbers.brings("10.00,-40.00 40.00,10.00"));
        // Below 0 it is the other way.
        numbers.enter("angle", "-90");
        QVERIFY(numbers.brings("10.00,10.00 60.00,40.00"));
        // As it was typed, and with the direction.
        QCOMPARE(QSettings().value(str("transformTool/angle")).toDouble(), -90.0);
        action(shop.window, "Select")->trigger();
        QVERIFY(!numbers.panel());
        action(shop.window, "Transform Tool")->trigger();
        QVERIFY(numbers.panel());
        QCOMPARE(numbers.part<QComboBox>("direction").currentIndex(), 1);
        QCOMPARE(numbers.shows("angle"), Numbers::local("-90"));
        QSettings().remove(str("transformTool"));
        QCOMPARE(shop.messages, QStringList{});
    }

    void undoTakesBackAWaitingOrder() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        const auto revision = shop.project().view()->revision;
        numbers.enter("angle", "90"); // -20,10 10,60
        numbers.enter("byX", "10");   // -10,10 20,60
        numbers.enter("byX", "100");
        action(shop.window, "Undo")->trigger();
        QVERIFY(numbers.brings("-10.00,10.00 20.00,60.00"));
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, revision + 2);
        // Those that are done, and then the one that waits, are taken back in turn.
        action(shop.window, "Undo")->trigger();
        action(shop.window, "Undo")->trigger();
        QVERIFY(numbers.brings("10.00,10.00 60.00,40.00"));
        numbers.enter("angle", "90");
        numbers.enter("byX", "10");
        action(shop.window, "Undo")->trigger();
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.settles());
        QVERIFY(numbers.brings("10.00,10.00 60.00,40.00"));

        // Each is an edit, so there is nothing to redo after it.
        QCOMPARE(shop.messages, QStringList{});
        numbers.enter("angle", "90");
        numbers.enter("byX", "10");
        action(shop.window, "Redo")->trigger();
        QCOMPARE(std::exchange(shop.messages, {}), QStringList{str("Nothing to redo.")});
        QVERIFY(numbers.brings("-10.00,10.00 20.00,60.00"));
        // With none waiting it is up to the host again.
        action(shop.window, "Undo")->trigger();
        QVERIFY(numbers.brings("-20.00,10.00 10.00,60.00"));
        action(shop.window, "Redo")->trigger();
        QVERIFY(numbers.brings("-10.00,10.00 20.00,60.00"));
        QCOMPARE(shop.messages, QStringList{});
    }

    void sizesByNumbers() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        auto& proportional = numbers.part<QCheckBox>("proportional");
        auto& unit = numbers.part<QComboBox>("unit");
        proportional.setChecked(true);
        unit.setCurrentIndex(0);
        QCOMPARE(numbers.shows("width"), str("50"));
        QCOMPARE(numbers.shows("height"), str("30"));
        QVERIFY(!numbers.can("resize"));
        numbers.type("width", "75");
        QCOMPARE(numbers.shows("height"), str("45"));
        numbers.type("height", "60"); // now this one counts
        QCOMPARE(numbers.shows("width"), str("100"));
        numbers.press("resize");
        QVERIFY(numbers.brings("10.00,10.00 110.00,70.00"));
        QCOMPARE(numbers.shows("width"), str("100"));
        proportional.setChecked(false);
        numbers.enter("height", "30.5");
        QVERIFY(numbers.brings("10.00,10.00 110.00,40.50"));
        numbers.type("width", "60");
        numbers.type("height", "20");
        numbers.press("resize");
        QVERIFY(numbers.brings("10.00,10.00 70.00,30.00"));
        // In percent.
        unit.setCurrentIndex(1);
        QCOMPARE(numbers.shows("width"), str("100"));
        QCOMPARE(numbers.shows("height"), str("100"));
        numbers.enter("width", "50");
        QVERIFY(numbers.brings("10.00,10.00 40.00,30.00"));
        QCOMPARE(numbers.shows("width"), str("100"));
        proportional.setChecked(true);
        numbers.type("height", "200");
        QCOMPARE(numbers.shows("width"), str("200"));
        QTest::keyClick(&numbers.field("height"), Qt::Key_Return);
        QVERIFY(numbers.brings("10.00,10.00 70.00,50.00"));
        // What will not do is said, and not done.
        numbers.type("width", "0");
        QVERIFY(!numbers.can("resize"));
        QVERIFY(numbers.hint().startsWith(str("Width:")));
        numbers.type("width", "");
        QVERIFY(!numbers.can("resize"));
        QTest::keyClick(&numbers.field("width"), Qt::Key_Return);
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 70.00,50.00"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // A circle that is made larger as a whole stays one.
    void circlesStay() {
        Workshop shop(0);
        QCOMPARE(
            run(shop.project(), "draw.circle",
                obj({{"on", layerIds(shop)[0]}, {"centre", QJsonArray{50, 50}}, {"radius", 20}})),
            QString());
        QVERIFY(until([&] { return objectsIn(shop.project()) == 1; }));
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Transform Tool")->trigger();
        const Numbers numbers{shop};
        numbers.anchor(Anchor::Centre);
        numbers.part<QCheckBox>("proportional").setChecked(true);
        numbers.part<QComboBox>("unit").setCurrentIndex(0);
        numbers.enter("width", "60");
        QVERIFY(numbers.brings("20.00,20.00 80.00,80.00"));
        for (const geom::Segment& segment : contoursOf(shop, 0)[0].segments())
            QCOMPARE(segment.kind(), geom::Segment::Kind::Arc);
    }

    void picksTheReference() {
        Workshop shop(1);
        rectangleAt(shop, {200, 100}, 20, 20);
        takeTool(shop);
        const Numbers numbers{shop};
        auto& pick = numbers.part<QPushButton>("pick");
        numbers.press("pick");
        QVERIFY(pick.isChecked() && shop.canvas().isPicking());
        QVERIFY(action(shop.window, "Transform Tool")->isChecked());
        QCOMPARE(numbers.hint(), str("Click the reference point in the picture."));
        // With Ctrl it takes the place itself, also if the key was pressed while the keyboard was
        // elsewhere.
        const auto goWith = [&](Qt::KeyboardModifiers keys) {
            const QPointF at = shop.at({200.5, 100.5});
            QMouseEvent event(QEvent::MouseMove, at, shop.canvas().mapToGlobal(at), Qt::NoButton,
                              Qt::NoButton, keys);
            QCoreApplication::sendEvent(&shop.canvas(), &event);
        };
        goWith({});
        QVERIFY(shop.canvas().snap());
        goWith(Qt::ControlModifier);
        QVERIFY(!shop.canvas().snap());
        shop.go({200.5, 100.5});
        shop.click({200.5, 100.5}); // the corner of another one
        QVERIFY(!pick.isChecked() && !shop.canvas().isPicking());
        QVERIFY(numbers.isAt({200, 100}));
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        // So a place on it can be put on a place of something else, and it goes along.
        numbers.enter("toX", "100");
        QVERIFY(numbers.brings("-90.00,10.00 -40.00,40.00"));
        QVERIFY(numbers.isAt({100, 100}));
        numbers.enter("angle", "180");
        QVERIFY(numbers.brings("240.00,160.00 290.00,190.00"));
        QVERIFY(numbers.isAt({100, 100}));
        // Given up, with the keyboard here or there.
        numbers.press("pick");
        shop.key(Qt::Key_Escape);
        QVERIFY(numbers.panel() && !pick.isChecked() && !shop.canvas().isPicking());
        numbers.press("pick");
        QTest::keyClick(&numbers.field("toX"), Qt::Key_Escape);
        QVERIFY(numbers.panel() && !pick.isChecked() && !shop.canvas().isPicking());
        numbers.press("pick");
        numbers.press("pick");
        QVERIFY(!shop.canvas().isPicking());
        // Another selection begins on its own box.
        shop.click({200, 110});
        QVERIFY(isSelected(shop, {str("v2")}));
        QVERIFY(numbers.isAt({200, 100}));
        numbers.press("pick");
        shop.click({150, 50});
        QVERIFY(!shop.canvas().isPicking());
        shop.key(Qt::Key_Escape); // selects nothing
        QVERIFY(!shop.canvas().reference());
        QVERIFY(!numbers.field("toX").isEnabled() && !pick.isEnabled());
        QCOMPARE(numbers.shows("toX"), QString());
        QCOMPARE(numbers.hint(), str("Select what is to be moved, turned or sized."));
        // As when someone removes it in the middle of that.
        shop.click({200, 110});
        numbers.press("pick");
        QVERIFY(shop.canvas().isPicking());
        QCOMPARE(run(shop.project(), "arrange.delete", obj({{"objects", str("v2")}})), QString());
        QVERIFY(until([&] { return !pick.isEnabled(); }));
        QVERIFY(!pick.isChecked() && !shop.canvas().isPicking());
    }

    // ---- The same with handles

    void sizesByHandles() {
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        rectangleAt(shop, {200, 100}, 20, 20);
        takeTool(shop);
        const Numbers numbers{shop};
        const std::int64_t before = shop.project().view()->revision;
        // Its upper right corner onto the lower left one of the other. What asks for more counts.
        Pulling corner{shop, kUpperRight};
        corner.take();
        corner.go({200.3, 99.8});
        QVERIFY(shop.canvas().snap());
        QVERIFY(shop.canvas().pull());
        QVERIFY(!shop.canvas().handles());
        QCOMPARE(numbers.shows("width"), Numbers::shown(190));
        QCOMPARE(numbers.shows("height"), Numbers::shown(114));
        QVERIFY(numbers.hint().contains(str("Alt")));
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 60.00,40.00"));
        corner.release();
        QVERIFY(!numbers.hint().contains(str("Alt")));
        QCOMPARE(pictured(shop), str("10.00,10.00 200.00,124.00"));
        QVERIFY(!shop.canvas().pull());
        QVERIFY(numbers.brings("10.00,10.00 200.00,124.00"));
        QCOMPARE(shop.project().view()->revision, before + 1);
        QVERIFY(numbers.isAt({10, 10}));
        QCOMPARE(numbers.shows("width"), Numbers::shown(190));
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        action(shop.window, "Undo")->trigger();
        QVERIFY(numbers.brings("10.00,10.00 60.00,40.00"));
        // With Shift only along one of the two.
        Pulling right{shop, kRight};
        right.drag({200, 10}, Qt::ShiftModifier);
        QVERIFY(numbers.brings("10.00,10.00 200.00,40.00"));
        // In per cent it says how much larger it gets.
        numbers.part<QComboBox>("unit").setCurrentIndex(1);
        Pulling wider{shop, kRight};
        wider.take();
        wider.go({105, 10}, Qt::ShiftModifier | Qt::ControlModifier);
        QVERIFY(shop.canvas().pull());
        QCOMPARE(numbers.shows("width"), Numbers::shown(shop.canvas().pull()->factors.x * 100.0));
        QCOMPARE(numbers.shows("height"), Numbers::shown(100));
        shop.key(Qt::Key_Escape);
        wider.release();
        numbers.part<QComboBox>("unit").setCurrentIndex(0);
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 200.00,40.00"));
        // The other side stays, not the point, which goes along.
        numbers.anchor(Anchor::LowerLeft);
        Pulling left{shop, kLeft};
        left.drag({60, 10}, Qt::ShiftModifier | Qt::ControlModifier);
        QVERIFY(shop.settles());
        QVERIFY(frameOf(shop, 0).endsWith(str(" 200.00,40.00")));
        const double now = contoursOf(shop, 0).front().bounds().min.x;
        QVERIFY(std::abs(now - 60) < 1.0 && now != 10.0);
        QVERIFY(numbers.isAt({now, 10}));
        QCOMPARE(shop.messages, QStringList{});
    }

    // What it snaps to is not rounded, and it is not itself. Ctrl turns snapping off.
    void handlesSnap() {
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        rectangleAt(shop, {200.3137, 100.2718}, 20, 20);
        takeTool(shop);
        const QString before = frameOf(shop, 0);
        Pulling right{shop, kRight};
        right.take(Qt::ShiftModifier);
        right.go({200.0, 10}, Qt::ShiftModifier);
        QVERIFY(!shop.canvas().snap());
        // Beside its own nodes on the other side.
        right.go({10.4, 10.3}, Qt::ShiftModifier);
        QVERIFY(!shop.canvas().snap());
        right.go({200.0, 100.5}, Qt::ShiftModifier | Qt::ControlModifier);
        QVERIFY(!shop.canvas().snap());
        right.go({200.0, 100.5}, Qt::ShiftModifier);
        QVERIFY(shop.canvas().snap());
        right.release(Qt::ShiftModifier);
        QVERIFY(shop.settles());
        QVERIFY(frameOf(shop, 0) != before);
        const geom::Bounds now = contoursOf(shop, 0).front().bounds();
        QVERIFY(std::abs(now.max.x - 200.3137) < 1e-6);
        QCOMPARE(shop.messages, QStringList{});
    }

    // Both ways: the handles know what is ticked in the panel while they are there.
    void proportionsTickedForHandles() {
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        auto& proportional = numbers.part<QCheckBox>("proportional");
        const auto ratio = [&] {
            const geom::Bounds now = contoursOf(shop, 0).front().bounds();
            return now.width() / now.height();
        };
        QVERIFY(std::abs(ratio() - 50.0 / 30.0) < 1e-9);
        for (const bool isTicked : {false, true, false}) {
            proportional.setChecked(isTicked);
            const QString before = frameOf(shop, 0);
            Pulling corner{shop, kUpperRight};
            corner.drag(isTicked ? geom::Vec2{150, 40} : geom::Vec2{120, 90}, Qt::ControlModifier);
            QVERIFY(until([&] { return frameOf(shop, 0) != before; }));
            QCOMPARE(std::abs(ratio() - 50.0 / 30.0) < 1e-6, isTicked);
            action(shop.window, "Undo")->trigger();
            QVERIFY(numbers.brings("10.00,10.00 60.00,40.00"));
        }
        QCOMPARE(shop.messages, QStringList{});
    }

    // A key that is pressed or let go meanwhile counts at once.
    void sizesAboutTheReference() {
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        rectangleAt(shop, {200, 100}, 20, 20);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.anchor(Anchor::Centre);
        Pulling right{shop, kRight};
        right.take();
        right.go({200, 25});
        QCOMPARE(numbers.shows("width"), Numbers::shown(190));
        QTest::keyPress(&shop.canvas(), Qt::Key_Alt);
        QCOMPARE(numbers.shows("width"), Numbers::shown(330));
        QCOMPARE(numbers.shows("height"), Numbers::shown(198));
        QTest::keyPress(&shop.canvas(), Qt::Key_Shift, Qt::AltModifier);
        QCOMPARE(numbers.shows("height"), Numbers::shown(30));
        QTest::keyRelease(&shop.canvas(), Qt::Key_Alt, Qt::AltModifier | Qt::ShiftModifier);
        QCOMPARE(numbers.shows("width"), Numbers::shown(190));
        QTest::keyPress(&shop.canvas(), Qt::Key_Alt, Qt::ShiftModifier);
        right.release(Qt::AltModifier | Qt::ShiftModifier);
        QCOMPARE(pictured(shop), str("-130.00,10.00 200.00,40.00"));
        QVERIFY(numbers.brings("-130.00,10.00 200.00,40.00"));
        QVERIFY(numbers.isAt({35, 25}));
        QCOMPARE(shop.messages, QStringList{});
    }

    void turnsByHandles() {
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        const QString before = numbers.shows("angle");
        Pulling turn{shop, kTurn};
        turn.take();
        // It began about as far to the right as up from (10, 10).
        turn.go({-30, 40}, Qt::ShiftModifier);
        QVERIFY(shop.canvas().pull());
        const double stepped = shop.canvas().pull()->angle;
        QCOMPARE(stepped, 15.0 * std::round(stepped / 15.0));
        QVERIFY(stepped > 90.0 && stepped < 150.0);
        QCOMPARE(numbers.shows("angle"), Numbers::shown(stepped));
        numbers.part<QComboBox>("direction").setCurrentIndex(1);
        turn.go({-60, 10}, Qt::ShiftModifier);
        QVERIFY(shop.canvas().pull()->angle > stepped);
        QCOMPARE(numbers.shows("angle"), Numbers::shown(-shop.canvas().pull()->angle));
        numbers.part<QComboBox>("direction").setCurrentIndex(0);
        turn.go({-30, 40});
        const Pull pull = *shop.canvas().pull();
        QVERIFY(std::abs(pull.angle - stepped) <= 7.5);
        turn.release();
        const geom::Contour wanted = *geom::ContourBuilder(pull.transform()({10, 10}))
                                          .lineTo(pull.transform()({60, 10}))
                                          .lineTo(pull.transform()({60, 40}))
                                          .lineTo(pull.transform()({10, 40}))
                                          .close();
        const auto isAsWanted = [&](const geom::Bounds& is) {
            return geom::distance(is.min, wanted.bounds().min) < 1e-3 &&
                   geom::distance(is.max, wanted.bounds().max) < 1e-3;
        };
        QVERIFY(isAsWanted(
            shop.canvas().view()->sheets[0].layers[0].drawables[0]->contours.front().bounds()));
        QVERIFY(shop.settles());
        QVERIFY(isAsWanted(contoursOf(shop, 0).front().bounds()));
        QVERIFY(numbers.isAt({10, 10}));
        QCOMPARE(numbers.shows("angle"), before);
        action(shop.window, "Undo")->trigger();
        QVERIFY(numbers.brings("10.00,10.00 60.00,40.00"));
        QCOMPARE(shop.messages, QStringList{});
    }

    void movesTheReferenceByHand() {
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        const std::int64_t before = shop.project().view()->revision;
        Pulling point{shop, {Handle::Kind::Point}};
        point.take();
        point.go({59.6, 40.3});
        QVERIFY(shop.canvas().pulledPoint());
        QCOMPARE(*shop.canvas().pulledPoint(), (geom::Vec2{60, 40}));
        QCOMPARE(numbers.shows("toX"), Numbers::shown(60));
        QTest::keyClick(&shop.canvas(), Qt::Key_Escape);
        QVERIFY(!shop.canvas().pulledPoint());
        QVERIFY(numbers.isAt({10, 10}));
        point.release();
        QVERIFY(numbers.isAt({10, 10}));
        point.drag({59.6, 40.3});
        QVERIFY(numbers.isAt({60, 40}));
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, before);
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        numbers.enter("angle", "90");
        QVERIFY(numbers.brings("60.00,-10.00 90.00,40.00") ||
                frameOf(shop, 0) == str("60.00,-10.00 90.00,40.00"));
    }

    void handlesAreInNobodysWay() {
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        shop.click({10, 25});
        QVERIFY(isSelected(shop, {str("v1")}));
        QVERIFY(!shop.canvas().handles());
        takeTool(shop);
        const Numbers numbers{shop};
        const std::int64_t before = shop.project().view()->revision;
        // A click on one says nothing, and neither does a double click.
        Pulling corner{shop, kUpperRight};
        corner.take();
        corner.last = corner.grip;
        corner.release();
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        corner.send(QEvent::MouseButtonDblClick, corner.grip, {});
        corner.release();
        QVERIFY(numbers.panel());
        QVERIFY(!ShapeStrip{shop}.panel());
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        // Escape gives it up, and the next one leaves the selection.
        corner.take();
        corner.go({150, 90}, Qt::ControlModifier);
        QVERIFY(shop.canvas().pull());
        shop.key(Qt::Key_Escape);
        QVERIFY(!shop.canvas().pull());
        corner.release();
        QCOMPARE(numbers.shows("width"), Numbers::shown(50));
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, before);
        // The outline on a corner of the box is still what moves it.
        shop.press({60, 40});
        QVERIFY(!shop.canvas().pull());
        shop.go({80, 60});
        QVERIFY(!shop.canvas().pull());
        shop.release({80, 60});
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, before + 1);
        action(shop.window, "Select")->trigger();
        QVERIFY(!shop.canvas().handles());
        QVERIFY(!shop.canvas().box());
        QCOMPARE(shop.messages, QStringList{});
    }

    // What someone else did meanwhile.
    void refusedPulls() {
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        Pulling corner{shop, kUpperRight};
        corner.take();
        corner.go({150, 90}, Qt::ControlModifier);
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", str("v1")}, {"by", QJsonArray{0.0, 5.0}}})));
        corner.release();
        QVERIFY(pictured(shop) != str("10.00,10.00 60.00,40.00"));
        QVERIFY(numbers.brings("10.00,15.00 60.00,45.00"));
        QCOMPARE(pictured(shop), str("10.00,15.00 60.00,45.00"));
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY(numbers.isAt({10, 15}));
        QCOMPARE(numbers.shows("width"), Numbers::shown(50));
    }

    // One after another before the host has answered: the later one is about the earlier picture,
    // and goes with it if that never comes to be.
    void pullsInARow_data() {
        QTest::addColumn<bool>("isRefused");
        QTest::newRow("both done") << false;
        QTest::newRow("the first refused") << true;
    }
    void pullsInARow() {
        QFETCH(const bool, isRefused);
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        takeTool(shop);
        const auto shown = [&] {
            return shop.canvas().view()->sheets[0].layers[0].drawables[0]->contours.front();
        };
        if (isRefused)
            QVERIFY(shop.isDoneUnseen("transform.move",
                                      obj({{"objects", str("v1")}, {"by", QJsonArray{0.0, 5.0}}})));
        Pulling right{shop, kRight};
        right.drag({150, 25}, Qt::ShiftModifier | Qt::ControlModifier);
        const geom::Contour sized = shown();
        QVERIFY(sized.bounds().width() > 130.0);
        Pulling turn{shop, kTurn};
        turn.take();
        turn.go({-30, 40}, Qt::ControlModifier);
        QVERIFY(shop.canvas().pull());
        const geom::Bounds wanted = sized.transformed(shop.canvas().pull()->transform()).bounds();
        turn.release();
        if (!isRefused) {
            QVERIFY(geom::distance(shown().bounds().min, wanted.min) < 1e-3);
            QVERIFY(geom::distance(shown().bounds().max, wanted.max) < 1e-3);
        }
        QVERIFY(shop.settles());
        const geom::Bounds is = contoursOf(shop, 0).front().bounds();
        if (isRefused) {
            QCOMPARE(frameOf(shop, 0), str("10.00,15.00 60.00,45.00"));
            QCOMPARE(shop.messages.size(), 1);
        } else {
            QVERIFY(geom::distance(is.min, wanted.min) < 1e-3);
            QVERIFY(geom::distance(is.max, wanted.max) < 1e-3);
            QCOMPARE(shop.messages, QStringList{});
        }
    }

    // A circle is one afterwards, and has its number.
    void shapesStayWhatTheyAre() {
        QSettings().remove(str("transformTool"));
        Workshop shop(0);
        QCOMPARE(run(shop.project(), "draw.circle",
                     obj({{"on", layerIds(shop)[0]},
                          {"centre", QJsonArray{100.0, 100.0}},
                          {"radius", 20}})),
                 QString());
        QVERIFY(hasObjects(shop, 1));
        shop.click({80, 100});
        QCOMPARE(shop.selected().size(), 1);
        action(shop.window, "Transform Tool")->trigger();
        Pulling corner{shop, kUpperRight};
        corner.drag({171.3, 158.9}, Qt::ControlModifier);
        QVERIFY(shop.settles());
        Pulling turn{shop, kTurn};
        turn.drag({60, 170});
        QVERIFY(shop.settles());
        const QJsonObject one =
            shop.agent->command("query.get", obj({{"object", shop.selected().front()}}));
        const QJsonObject shape = one.value(str("value"))[str("object")][str("shape")].toObject();
        // Its numbers are those it was drawn with, and the matrix has what became of them.
        QCOMPARE(shape.value(str("rx")).toDouble(), shape.value(str("ry")).toDouble());
        const QJsonArray m = shape.value(str("matrix")).toArray();
        QCOMPARE(m.size(), 6);
        const geom::Transform matrix{m[0].toDouble(), m[1].toDouble(), m[2].toDouble(),
                                     m[3].toDouble(), m[4].toDouble(), m[5].toDouble()};
        QVERIFY(matrix.keepsCircles());
        QVERIFY2(matrix.largestScale() > 1.9, qPrintable(QString::number(matrix.largestScale())));
        QCOMPARE(shop.messages, QStringList{});
    }

    // ---- Review of the handles

    static std::vector<geom::Bounds> boxesOf(const proto::ViewPtr& view) {
        std::vector<geom::Bounds> all;
        for (const auto& layer : view->sheets[0].layers)
            for (const auto& one : layer.drawables) {
                geom::Bounds box;
                for (const auto& contour : one->contours)
                    box.include(contour.bounds());
                all.push_back(box);
            }
        return all;
    }
    // The most that a corner is elsewhere.
    static double apart(const std::vector<geom::Bounds>& a, const std::vector<geom::Bounds>& b) {
        if (a.size() != b.size())
            return std::numeric_limits<double>::infinity();
        double most = 0.0;
        for (std::size_t i = 0; i < a.size(); ++i)
            most = std::max(
                {most, geom::distance(a[i].min, b[i].min), geom::distance(a[i].max, b[i].max)});
        return most;
    }

    // A pull is about the box that the person saw. If that is no longer the box once something
    // before it has been done, it has to be left out, or to bring the side to the pointer.
    void pullsAboutAnOldPicture_data() {
        QTest::addColumn<bool>("isUndo");
        QTest::addColumn<bool>("isHeld");
        QTest::addColumn<QString>("without");
        QTest::newRow("after a typed turn") << false << false << str("-20.00,10.00 10.00,60.00");
        QTest::newRow("held during a typed turn")
            << false << true << str("-20.00,10.00 10.00,60.00");
        QTest::newRow("after Undo") << true << false << str("10.00,10.00 60.00,40.00");
        QTest::newRow("held during Undo") << true << true << str("10.00,10.00 60.00,40.00");
    }
    void pullsAboutAnOldPicture() {
        QFETCH(const bool, isUndo);
        QFETCH(const bool, isHeld);
        QFETCH(const QString, without);
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        const auto both = Qt::ShiftModifier | Qt::ControlModifier;
        if (isUndo) {
            Pulling first{shop, kRight};
            first.drag({150, 25}, both);
            QVERIFY(numbers.brings("10.00,10.00 150.00,40.00"));
        }
        const std::int64_t revision = shop.project().view()->revision;
        if (isUndo)
            action(shop.window, "Undo")->trigger();
        else
            numbers.enter("angle", "90");
        QCOMPARE(shop.project().view()->revision, revision);
        if (shop.canvas().handles()) {
            Pulling right{shop, kRight};
            right.take(both);
            right.go({290, 25}, both);
            if (isHeld)
                QVERIFY(until([&] { return shop.project().view()->revision > revision; }));
            right.release(both);
        }
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        const double side = contoursOf(shop, 0).front().bounds().max.x;
        QVERIFY2(frameOf(shop, 0) == without || std::abs(side - 290) < 1.0,
                 qPrintable(frameOf(shop, 0)));
    }

    // What was entered is about the point that was shown then, although it waits.
    void pointsBehindOrders_data() {
        QTest::addColumn<bool>("isDragged");
        QTest::newRow("another place") << false;
        QTest::newRow("dragged") << true;
    }

    void pointsBehindOrders() {
        QFETCH(const bool, isDragged);
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.anchor(Anchor::LowerLeft);
        QVERIFY(numbers.isAt({10, 10}));
        const std::int64_t revision = shop.project().view()->revision;
        numbers.enter("angle", "90");
        numbers.enter("angle", "90");
        if (isDragged)
            Pulling{shop, {Handle::Kind::Point}}.drag({100, 100}, Qt::ControlModifier);
        else
            numbers.anchor(Anchor::UpperRight);
        QCOMPARE(shop.project().view()->revision, revision);
        QVERIFY(numbers.brings("-40.00,-20.00 10.00,10.00"));
        QCOMPARE(shop.messages, QStringList{});
        // The next one is about the new point, which went along with nothing but moves and sizes.
        const auto point = shop.canvas().reference();
        QVERIFY(point && geom::distance(*point, {10, 10}) > 1.0);
        numbers.enter("angle", "180");
        QVERIFY(until([&] { return frameOf(shop, 0) != str("-40.00,-20.00 10.00,10.00"); }));
        const geom::Vec2 corner = contoursOf(shop, 0).front().bounds().min;
        QVERIFY(geom::distance(corner, 2.0 * *point - geom::Vec2{10, 10}) < 1e-6);
    }

    // Escape takes back what the mouse did, not what was typed before it.
    void typedNumbersOutliveEscape_data() {
        QTest::addColumn<Handle>("handle");
        QTest::addColumn<QString>("field");
        QTest::newRow("point") << Handle{Handle::Kind::Point} << str("toX");
        QTest::newRow("size") << kRight << str("width");
        QTest::newRow("turn") << kTurn << str("angle");
        QTest::newRow("width at a turn") << kTurn << str("width");
        QTest::newRow("x at a turn") << kTurn << str("toX");
    }

    void typedNumbersOutliveEscape() {
        QFETCH(const Handle, handle);
        QFETCH(const QString, field);
        const QByteArray name = field.toLatin1();
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.type(name.constData(), "77");
        Pulling pulling{shop, handle};
        pulling.take(Qt::ControlModifier);
        pulling.go({100, 90}, Qt::ControlModifier);
        QVERIFY(numbers.shows(name.constData()) != str("77"));
        shop.key(Qt::Key_Escape);
        QCOMPARE(numbers.shows(name.constData()), str("77"));
        pulling.release();
        QVERIFY(shop.settles());
        QCOMPARE(numbers.shows(name.constData()), str("77"));
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 60.00,40.00"));
        // What came of a pull replaces it. The point stays where it is at a turn.
        if (handle.kind != Handle::Kind::Turn || field == u"width") {
            pulling.drag({100, 90}, Qt::ControlModifier);
            QVERIFY(shop.settles());
            QVERIFY(numbers.shows(name.constData()) != str("77"));
        }
    }

    // Something else changes while a handle is held, and the numbers go on being about the pull.
    void numbersOfAPullStay() {
        QSettings().remove(str("transformTool"));
        Workshop shop(2);
        takeTool(shop);
        const Numbers numbers{shop};
        const auto both = Qt::ShiftModifier | Qt::ControlModifier;
        Pulling right{shop, kRight};
        right.take(both);
        right.go({150, 25}, both);
        QCOMPARE(numbers.shows("width"), Numbers::shown(140));
        const std::int64_t revision = shop.project().view()->revision;
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", str("v2")}, {"by", QJsonArray{0.0, 90.0}}})));
        QVERIFY(until([&] { return shop.project().view()->revision > revision; }));
        QCOMPARE(numbers.shows("width"), Numbers::shown(140));
        right.release(both);
        QVERIFY(numbers.brings("10.00,10.00 150.00,40.00"));
    }

    // The first one is refused while the next one is still held.
    void refusedWhileTheNextIsHeld() {
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", str("v1")}, {"by", QJsonArray{0.0, 5.0}}})));
        const auto both = Qt::ShiftModifier | Qt::ControlModifier;
        Pulling first{shop, kRight};
        first.drag({150, 25}, both);
        Pulling next{shop, kRight};
        next.take(both);
        next.go({290, 25}, both);
        QCOMPARE(numbers.shows("width"), Numbers::shown(280));
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        next.go({291, 25}, both);
        next.release(both);
        QVERIFY(numbers.brings("10.00,15.00 60.00,45.00"));
        QCOMPARE(pictured(shop), str("10.00,15.00 60.00,45.00"));
        QCOMPARE(numbers.shows("width"), Numbers::shown(50));
    }

    // Any handles and any keys, several before the host has answered: what is shown is what comes.
    void pullsGiveWhatTheyShow_data() {
        QTest::addColumn<int>("seed");
        for (int i = 1; i <= 8; ++i)
            QTest::addRow("%d", i) << i;
    }
    void pullsGiveWhatTheyShow() {
        QFETCH(const int, seed);
        QSettings().remove(str("transformTool"));
        Workshop shop(3);
        const QString on = layerIds(shop)[0];
        QCOMPARE(run(shop.project(), "arrange.group", obj({{"objects", str("v1 v2")}})), QString());
        QCOMPARE(run(shop.project(), "draw.circle",
                     obj({{"on", on}, {"centre", QJsonArray{120.0, 90.0}}, {"radius", 17.3}})),
                 QString());
        QCOMPARE(run(shop.project(), "draw.line",
                     obj({{"on", on},
                          {"from", QJsonArray{30.0, 60.0}},
                          {"to", QJsonArray{31.0, 130.0}}})),
                 QString());
        QCOMPARE(run(shop.project(), "draw.text",
                     obj({{"on", on},
                          {"at", QJsonArray{40.0, 150.0}},
                          {"text", str("Ab")},
                          {"em", 20},
                          {"family", str("DejaVu Sans")}})),
                 QString());
        QVERIFY(shop.settles());
        const auto kinds = [&] {
            QStringList all;
            for (const auto& one : shop.project().view()->sheets[0].layers[0].drawables)
                all << shop.agent->command("query.get", obj({{"object", one->id}}))
                           .value(str("value"))[str("object")][str("kind")]
                           .toString();
            return all;
        };
        const QStringList before = kinds();
        QVERIFY(before.contains(str("circle")) && before.contains(str("text")) &&
                before.contains(str("group")));
        action(shop.window, "Select All")->trigger();
        QVERIFY(shop.settles());
        action(shop.window, "Transform Tool")->trigger();
        std::mt19937 random(static_cast<unsigned>(seed));
        const auto below = [&](unsigned n) { return static_cast<unsigned>(random() % n); };
        // Until the answer an oval is the old outline made larger, and with it what that was off
        // by.
        constexpr double kMost = 4.0 * geom::tol::kCurve;
        int done = 0;
        for (int i = 0; i < 20; ++i) {
            QVERIFY(shop.canvas().handles());
            const auto places = shop.canvas().handles()->places(shop.canvas().camera());
            Pulling pull{shop, places[below(unsigned(places.size()))].handle};
            Qt::KeyboardModifiers keys;
            keys.setFlag(Qt::ShiftModifier, below(2) == 0);
            keys.setFlag(Qt::AltModifier, below(3) == 0);
            keys.setFlag(Qt::ControlModifier, below(2) == 0);
            pull.take(keys);
            pull.go({double(below(400)), double(below(300))}, keys);
            const auto now = shop.canvas().pull();
            const auto isUsual = [](double factor) { return factor > 0.4 && factor < 2.5; };
            if (now && !(isUsual(now->factors.x) && isUsual(now->factors.y)))
                shop.key(Qt::Key_Escape);
            else if (now)
                ++done;
            pull.release(keys);
            if (below(2) == 0)
                continue;
            const auto picture = boxesOf(shop.canvas().view());
            QVERIFY(shop.settles());
            const double most = apart(picture, boxesOf(shop.project().view()));
            QVERIFY2(most < kMost, qPrintable(QString::number(most)));
        }
        const auto picture = boxesOf(shop.canvas().view());
        QVERIFY(shop.settles());
        QVERIFY(apart(picture, boxesOf(shop.project().view())) < kMost);
        QVERIFY(done > 2);
        QCOMPARE(kinds(), before);
        QCOMPARE(shop.messages, QStringList{});
    }

    // Everything that ends a pull without a word leaves the drawing as it was.
    void endsOfAPull_data() {
        QTest::addColumn<QString>("end");
        for (const char* one : {"focus", "tool", "Undo", "locked"})
            QTest::newRow(one) << str(one);
    }
    void endsOfAPull() {
        QFETCH(const QString, end);
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        takeTool(shop);
        const auto both = Qt::ShiftModifier | Qt::ControlModifier;
        Pulling right{shop, kRight};
        right.take(both);
        right.go({150, 25}, both);
        QVERIFY(shop.canvas().pull());
        if (end == str("focus")) {
            QFocusEvent out(QEvent::FocusOut, Qt::ActiveWindowFocusReason);
            QCoreApplication::sendEvent(&shop.canvas(), &out);
        } else if (end == str("tool")) {
            action(shop.window, "Edit Nodes")->trigger();
        } else if (end == str("Undo")) {
            action(shop.window, "Undo")->trigger();
            action(shop.window, "Redo")->trigger();
        } else {
            const std::int64_t revision = shop.project().view()->revision;
            QVERIFY(shop.isDoneUnseen("layer.lock", obj({{"id", layerIds(shop)[0]}})));
            QVERIFY(until([&] { return shop.project().view()->revision > revision; }));
        }
        if (end != str("locked"))
            QVERIFY(!shop.canvas().pull());
        right.release(both);
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 60.00,40.00"));
        QCOMPARE(pictured(shop), str("10.00,10.00 60.00,40.00"));
        QVERIFY(!shop.canvas().pull());
    }

    // More than are named one by one.
    void pullsMany() {
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        write("many.dxf", manyLines(3000));
        Import import{shop, file("many.dxf")};
        QVERIFY(import.isShown() && import.isDone());
        QVERIFY(hasObjects(shop, 3001));
        QVERIFY(shop.settles());
        action(shop.window, "Select All")->trigger();
        QVERIFY(shop.settles());
        action(shop.window, "Transform Tool")->trigger();
        shop.canvas().reveal(*shop.canvas().box());
        const geom::Vec2 corner = shop.canvas().box()->max;
        const auto before = boxesOf(shop.canvas().view());
        const std::int64_t revision = shop.project().view()->revision;
        Pulling size{shop, kUpperRight};
        size.drag(corner + geom::Vec2{100, 50}, Qt::ControlModifier);
        Pulling turn{shop, kTurn};
        turn.drag({0, 300});
        const auto picture = boxesOf(shop.canvas().view());
        QVERIFY(apart(picture, before) > 1.0);
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, revision + 2);
        QVERIFY(apart(picture, boxesOf(shop.project().view())) < 1e-3);
    }

    // ---- Review of orders that wait and of pulls behind them

    // Orders and new points in any order, all entered before the first answer. The same is worked
    // out here from what was entered: each order is about the point that was shown then, and that
    // goes along with the moves and sizes before it. So does the point that is shown in the end.
    void ordersWithTheirPoints_data() {
        QTest::addColumn<int>("seed");
        QTest::addColumn<int>("objects");
        QTest::addColumn<bool>("isGroup");
        for (int i = 1; i <= 12; ++i)
            QTest::addRow("%d", i) << i << 1 << false;
        for (int i = 13; i <= 16; ++i) {
            QTest::addRow("%d, two objects", i) << i << 2 << false;
            QTest::addRow("%d, a group", i) << i << 2 << true;
        }
    }
    void ordersWithTheirPoints() {
        QFETCH(const int, seed);
        QFETCH(const int, objects);
        QFETCH(const bool, isGroup);
        QSettings().remove(str("transformTool"));
        Workshop shop(objects);
        if (isGroup)
            QCOMPARE(run(shop.project(), "arrange.group", obj({{"objects", str("v1 v2")}})),
                     QString());
        QVERIFY(shop.settles());
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Transform Tool")->trigger();
        const Numbers numbers{shop};
        numbers.part<QCheckBox>("proportional").setChecked(false);
        std::mt19937 random(static_cast<unsigned>(seed));
        const auto below = [&](unsigned n) { return static_cast<unsigned>(random() % n); };

        struct Entered {
            unsigned kind;
            double value;
            geom::Vec2 about;
        };
        std::vector<Entered> all;
        const auto enter = [&](unsigned kind, double value) {
            all.push_back({kind, value, *shop.canvas().reference()});
            constexpr const char* kNames[] = {"angle", "byX",   "byY",    "toX",
                                              "toY",   "width", "height", "slantX"};
            if (kind < std::size(kNames))
                numbers.enter(kNames[kind], QByteArray::number(value, 'f', 4).constData());
            else
                numbers.press("mirrorSides");
        };
        const std::int64_t revision = shop.project().view()->revision;
        enter(0, 30); // so that the others have to wait
        for (int i = 0; i < 7; ++i) {
            const geom::Vec2 at{double(below(200)), double(below(150))};
            switch (below(6)) {
            case 0:
                Pulling{shop, {Handle::Kind::Point}}.drag(at, Qt::ControlModifier);
                break;
            case 1:
                numbers.press("pick");
                shop.click(at);
                QVERIFY(!shop.canvas().isPicking());
                break;
            case 2:
            case 3:
                numbers.anchor(static_cast<Anchor>(below(9)));
                break;
            default:
                break;
            }
            const unsigned kind = below(9);
            const bool isAngle = kind == 0 || kind == 7;
            // Never the same number twice, as that could be nothing to do.
            enter(kind, (isAngle ? 10.0 : 20.0) + below(isAngle ? 40 : 100) + (i + 1) / 16.0);
        }
        QCOMPARE(shop.project().view()->revision, revision);
        geom::Vec2 last = *shop.canvas().reference();
        QVERIFY(until([&] {
            shop.agent->pump();
            return shop.project().view()->revision == revision + std::int64_t(all.size());
        }));
        QVERIFY(shop.settles());

        std::vector<geom::Vec2> corners;
        for (int i = 0; i < objects; ++i)
            for (const geom::Vec2 corner : {geom::Vec2{10, 10}, {60, 10}, {60, 40}, {10, 40}})
                corners.push_back(corner + geom::Vec2{100.0 * i, 0.0});
        const auto boxOf = [&] {
            geom::Bounds box;
            for (const geom::Vec2 corner : corners)
                box.include(corner);
            return box;
        };
        geom::Vec2 by;
        for (std::size_t i = 0; i < all.size(); ++i) {
            const auto [kind, value, about] = all[i];
            const geom::Bounds box = boxOf();
            geom::Transform way;
            if (kind == 0)
                way = geom::Transform::rotationDegrees(value, about);
            else if (kind == 1 || kind == 2) {
                // What stands in the other field counts as well.
                (kind == 1 ? by.x : by.y) = value;
                way = geom::Transform::translation(by);
            } else if (kind == 3 || kind == 4)
                way = geom::Transform::translation(kind == 3 ? geom::Vec2{value - about.x, 0}
                                                             : geom::Vec2{0, value - about.y});
            else if (kind == 5)
                way = geom::Transform::scaling(value / box.width(), 1.0, about);
            else if (kind == 6)
                way = geom::Transform::scaling(1.0, value / box.height(), about);
            else if (kind == 7) {
                const double slope = std::tan(value * std::numbers::pi / 180.0);
                way = {1.0, 0.0, slope, 1.0, -slope * about.y, 0.0};
            } else
                way = geom::Transform::scaling(-1.0, 1.0, about);
            for (geom::Vec2& corner : corners)
                corner = way(corner);
            if (kind == 0 || kind >= 7)
                continue;
            for (std::size_t k = i + 1; k < all.size(); ++k)
                all[k].about = way(all[k].about);
            last = way(last);
        }
        geom::Bounds is;
        for (const geom::Bounds& box : boxesOf(shop.project().view()))
            is.include(box);
        QVERIFY2(apart({boxOf()}, {is}) < 1e-6,
                 qPrintable(QString::number(apart({boxOf()}, {is}))));
        QVERIFY(geom::distance(*shop.canvas().reference(), last) < 1e-6);
        QCOMPARE(shop.messages, QStringList{});
    }

    // A copy of what the orders before it make, about the point that was shown then.
    void copiesBehindAnOrder() {
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.anchor(Anchor::LowerLeft);
        const std::int64_t revision = shop.project().view()->revision;
        numbers.enter("angle", "90");
        numbers.type("byX", "100");
        numbers.press("copyBy");
        numbers.enter("angle", "90");
        QCOMPARE(shop.project().view()->revision, revision);
        QVERIFY(until([&] {
            shop.agent->pump();
            return shop.project().view()->revision == revision + 3;
        }));
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("-20.00,10.00 10.00,60.00"));
        // The turn after it was about the point of the first, and is done to the copy.
        QCOMPARE(frameOf(shop, 1), str("60.00,-20.00 110.00,10.00"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // A pull that waits for what was done before it, and what else can happen until its turn.
    void pullsThatWait_data() {
        QTest::addColumn<QString>("frame");
        QTest::addColumn<int>("messages");
        QTest::newRow("another object") << str("10.00,10.00 110.00,40.00") << 0;
        QTest::newRow("tool") << str("-20.00,10.00 10.00,60.00") << 1;
        QTest::newRow("twice") << str("-20.00,10.00 10.00,60.00") << 2;
        // It takes back the pull, as the last thing that was asked for.
        QTest::newRow("Undo behind it") << str("-20.00,10.00 10.00,60.00") << 0;
        QTest::newRow("half a turn") << str("10.00,10.00 110.00,40.00") << 0;
        QTest::newRow("point") << str("-20.00,10.00 10.00,60.00") << 0;
        QTest::newRow("number behind it") << str("-10.00,10.00 20.00,60.00") << 1;
    }
    void pullsThatWait() {
        QFETCH(const QString, frame);
        QFETCH(const int, messages);
        const QByteArray row = QTest::currentDataTag();
        QSettings().remove(str("transformTool"));
        Workshop shop(2);
        if (row == "another object")
            QCOMPARE(run(shop.project(), "transform.move",
                         obj({{"objects", str("v2")}, {"by", QJsonArray{0.0, 90.0}}})),
                     QString());
        QVERIFY(shop.settles());
        takeTool(shop);
        const Numbers numbers{shop};
        const std::int64_t revision = shop.project().view()->revision;
        if (row == "another object") {
            action(shop.window, "Undo")->trigger();
        } else if (row == "half a turn") {
            numbers.anchor(Anchor::Centre);
            numbers.enter("angle", "180");
        } else {
            numbers.enter("angle", "90");
        }
        QCOMPARE(shop.project().view()->revision, revision);
        const auto both = Qt::ShiftModifier | Qt::ControlModifier;
        if (row == "point")
            Pulling{shop, {Handle::Kind::Point}}.drag({110, 80}, both);
        else
            Pulling{shop, kRight}.drag({110, 25}, both);
        if (row == "twice")
            Pulling{shop, kTurn}.drag({80, 100}, both);
        if (row == "Undo behind it")
            action(shop.window, "Undo")->trigger();
        if (row == "tool")
            action(shop.window, "Select")->trigger();
        if (row == "number behind it")
            numbers.enter("byX", "10");
        QCOMPARE(shop.project().view()->revision, revision);
        QVERIFY(until([&] { return shop.project().view()->revision > revision; }));
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), frame);
        QCOMPARE(pictured(shop), frame);
        if (shop.messages.size() != messages)
            qWarning() << shop.messages;
        QCOMPARE(shop.messages.size(), messages);
        if (row == "point")
            QVERIFY(numbers.isAt({110, 80}));
    }

    // Each Escape brings back what was typed before that pull, not what an earlier one kept.
    void typedAgainBetweenEscapes() {
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        const auto giveUp = [&](Handle handle) {
            Pulling pulling{shop, handle};
            pulling.take(Qt::ControlModifier);
            pulling.go({100, 90}, Qt::ControlModifier);
            shop.key(Qt::Key_Escape);
            pulling.release();
        };
        numbers.type("toX", "77");
        numbers.type("angle", "12");
        giveUp({Handle::Kind::Point});
        numbers.type("toX", "33");
        giveUp(kTurn);
        giveUp({Handle::Kind::Point});
        giveUp(kRight);
        QCOMPARE(numbers.shows("toX"), str("33"));
        QCOMPARE(numbers.shows("toY"), str("10"));
        QCOMPARE(numbers.shows("angle"), str("12"));
        QCOMPARE(numbers.shows("width"), str("50"));
        // It is still what was typed, and is about the same point.
        numbers.field("toX").setFocus();
        QTest::keyClick(&numbers.field("toX"), Qt::Key_Return);
        QVERIFY(numbers.brings("33.00,10.00 83.00,40.00"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // The object changes while a handle is held, so what was typed for it does not come back.
    void typedForWhatHasChanged() {
        QSettings().remove(str("transformTool"));
        Workshop shop(2);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.type("width", "77");
        Pulling pulling{shop, kRight};
        pulling.take(Qt::ControlModifier);
        pulling.go({100, 90}, Qt::ControlModifier);
        const std::int64_t revision = shop.project().view()->revision;
        QVERIFY(shop.isDoneUnseen("transform.scale", obj({{"objects", str("v1")},
                                                          {"x", 2.0},
                                                          {"y", 1.0},
                                                          {"about", QJsonArray{10.0, 10.0}}})));
        QVERIFY(until([&] { return shop.project().view()->revision > revision; }));
        shop.key(Qt::Key_Escape);
        pulling.release();
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 110.00,40.00"));
        QCOMPARE(numbers.shows("width"), str("100"));
    }

    // A number that was typed but not entered does not outlast a pull, also if that has to wait.
    void typedBeforeAPullThatWaits() {
        QSettings().remove(str("transformTool"));
        Workshop shop(2);
        QCOMPARE(run(shop.project(), "transform.move",
                     obj({{"objects", str("v2")}, {"by", QJsonArray{0.0, 90.0}}})),
                 QString());
        QVERIFY(shop.settles());
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.type("width", "77");
        action(shop.window, "Undo")->trigger();
        const std::int64_t revision = shop.project().view()->revision;
        Pulling{shop, kRight}.drag({110, 25}, Qt::ShiftModifier | Qt::ControlModifier);
        QCOMPARE(shop.project().view()->revision, revision);
        QCOMPARE(numbers.shows("width"), str("50"));
        QVERIFY(numbers.brings("10.00,10.00 110.00,40.00"));
        QVERIFY(shop.settles());
        QCOMPARE(numbers.shows("width"), str("100"));
    }

    // One of two objects goes while a handle is held. The frame stays the same, but the number was
    // typed for both.
    void typedForOneMore() {
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        QVERIFY(shop.isDoneUnseen("draw.rectangle", obj({{"on", layerIds(shop)[0]},
                                                         {"corner", QJsonArray{10, 10}},
                                                         {"size", QJsonArray{50, 30}}})));
        QVERIFY(hasObjects(shop, 2));
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Transform Tool")->trigger();
        const Numbers numbers{shop};
        numbers.type("width", "77");
        Pulling pulling{shop, kRight};
        pulling.take(Qt::ControlModifier);
        pulling.go({100, 90}, Qt::ControlModifier);
        QVERIFY(shop.isDoneUnseen("arrange.delete", obj({{"objects", str("v2")}})));
        QVERIFY(hasObjects(shop, 1));
        shop.key(Qt::Key_Escape);
        pulling.release();
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 60.00,40.00"));
        QCOMPARE(numbers.shows("width"), str("50"));
    }

    // The mouse and the arrow keys go on working, and the numbers follow.
    void movesByHandToo() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        shop.canvas().setFocus();
        shop.key(Qt::Key_Right);
        QTest::keyRelease(&shop.canvas(), Qt::Key_Right);
        QVERIFY(numbers.isAt({11, 10}));
        shop.press({11, 25}, Qt::ControlModifier);
        shop.go({40, 45});
        shop.go({61, 55});
        QTest::mouseRelease(&shop.canvas(), Qt::LeftButton, Qt::ControlModifier, shop.at({61, 55}));
        QVERIFY(shop.settles());
        const auto at = contoursOf(shop, 0)[0].bounds().min;
        QVERIFY(at.x > 50);
        QVERIFY(numbers.isAt(at));
        // Others too.
        QVERIFY(shop.isDoneUnseen(
            "transform.move",
            obj({{"objects", str("v1")}, {"by", QJsonArray{10 - at.x, 10 - at.y}}})));
        QVERIFY(numbers.brings("10.00,10.00 60.00,40.00"));
        QVERIFY(numbers.isAt({10, 10}));
        // What is being typed stays meanwhile.
        numbers.type("toX", "77");
        QCOMPARE(run(shop.project(), "transform.move",
                     obj({{"objects", str("v1")}, {"by", QJsonArray{0, 5}}})),
                 QString());
        QVERIFY(numbers.brings("10.00,15.00 60.00,45.00"));
        QCOMPARE(numbers.shows("toX"), str("77"));
        QCOMPARE(numbers.shows("toY"), str("15"));
        QTest::keyClick(&numbers.field("toX"), Qt::Key_Return);
        QVERIFY(numbers.brings("77.00,15.00 127.00,45.00"));
        // An arrow key that is still down is done with first. Where a click on a button leaves the
        // keyboard alone, as on macOS, nothing else would end it.
        numbers.type("toX", "100");
        shop.canvas().setFocus();
        QTest::keyPress(&shop.canvas(), Qt::Key_Right);
        numbers.part<QPushButton>("moveTo").click();
        QTest::keyRelease(&shop.canvas(), Qt::Key_Right);
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("100.00,15.00 150.00,45.00"));
        QCOMPARE(shop.messages, QStringList{});
    }

    void fieldsOfNumbers() {
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        rectangleAt(shop, {200.25, 100}, 20, 20);
        takeTool(shop);
        const Numbers numbers{shop};
        const auto isChosen = [&](Anchor place) {
            return numbers
                .part<QToolButton>(qPrintable(str("anchor%1").arg(static_cast<int>(place))))
                .isChecked();
        };
        QVERIFY(isChosen(Anchor::LowerLeft) && !isChosen(Anchor::Centre));
        // The next key replaces what was entered.
        numbers.enter("byX", "20");
        QVERIFY(numbers.brings("30.00,10.00 80.00,40.00"));
        QTest::keyClicks(&numbers.field("byX"), str("5"));
        QCOMPARE(numbers.shows("byX"), str("5"));
        // Nothing is as good as 0 for a way, but it is no place.
        numbers.field("byX").clear();
        numbers.enter("byY", "5");
        QVERIFY(numbers.brings("30.00,15.00 80.00,45.00"));
        numbers.type("toY", "1");
        QVERIFY(numbers.can("moveTo"));
        numbers.field("toX").clear();
        QVERIFY(!numbers.can("moveTo"));
        QVERIFY(numbers.hint().startsWith(str("Move to X:")));
        // A button that has done its work gives the keyboard back.
        numbers.type("toX", "40");
        auto& there = numbers.part<QPushButton>("moveTo");
        there.setFocus();
        QTest::keyClick(&there, Qt::Key_Space);
        QVERIFY(numbers.field("toX").hasFocus());
        QVERIFY(numbers.brings("40.00,1.00 90.00,31.00"));
        // What was typed for these is not for others.
        numbers.type("width", "75");
        shop.click({200.25, 110});
        QVERIFY(isSelected(shop, {str("v2")}));
        QVERIFY(numbers.isAt({200.25, 100}));
        QCOMPARE(numbers.shows("width"), str("20"));
        // And not in another unit.
        numbers.type("width", "75");
        numbers.part<QComboBox>("unit").setCurrentIndex(1);
        QCOMPARE(numbers.shows("width"), str("100"));
        QVERIFY(!numbers.can("resize"));

        // The next time they are as they were left.
        QVERIFY(numbers.part<QCheckBox>("proportional").isChecked());
        numbers.part<QCheckBox>("proportional").setChecked(false);
        numbers.enter("angle", "30");
        QVERIFY(shop.settles());
        // That would do nothing, and is not worth keeping.
        numbers.enter("angle", "0");
        QVERIFY(!numbers.can("turn"));
        QVERIFY(press(numbers.panel(), "Close"));
        action(shop.window, "Transform Tool")->trigger();
        QCOMPARE(numbers.part<QComboBox>("unit").currentIndex(), 1);
        QVERIFY(!numbers.part<QCheckBox>("proportional").isChecked());
        QCOMPARE(numbers.shows("angle"), str("30"));
        QSettings().remove(str("transformTool"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // A place is shown rounded. The side that nobody typed must not be moved to that.
    void movesOnlyWhatWasTyped() {
        Workshop shop(0);
        rectangleAt(shop, {10, 20.0004}, 50, 30);
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Transform Tool")->trigger();
        const Numbers numbers{shop};
        numbers.anchor(Anchor::LowerLeft);
        QCOMPARE(numbers.shows("toY"), str("20"));
        numbers.enter("toX", "100");
        QVERIFY(numbers.brings("100.00,20.00 150.00,50.00"));
        QCOMPARE(contoursOf(shop, 0)[0].bounds().min.y, 20.0004);
    }

    // There is no factor that would make it higher.
    void sizesALine() {
        Workshop shop(0);
        line(shop, {10, 20}, {60, 20});
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Transform Tool")->trigger();
        const Numbers numbers{shop};
        numbers.anchor(Anchor::LowerLeft);
        auto& unit = numbers.part<QComboBox>("unit");
        unit.setCurrentIndex(0);
        QVERIFY(numbers.field("width").isEnabled() && !numbers.field("height").isEnabled());
        unit.setCurrentIndex(1);
        QVERIFY(numbers.field("height").isEnabled());
        unit.setCurrentIndex(0);
        numbers.enter("width", "25");
        QVERIFY(numbers.brings("10.00,20.00 35.00,20.00"));
    }

    // Someone else was faster.
    void refusesNumbers() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", str("v1")}, {"by", QJsonArray{100, 0}}})));
        numbers.enter("width", "10");
        QVERIFY(until([&] {
            shop.agent->pump();
            return !shop.messages.isEmpty();
        }));
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("110.00,10.00 160.00,40.00"));
        QVERIFY(numbers.isAt({110, 10}));
        QCOMPARE(numbers.shows("width"), str("50"));
        QCOMPARE(shop.messages.size(), 1);
    }

    void leavesTheNumbers() {
        Workshop shop(1);
        const Numbers numbers{shop};
        QAction* tool = action(shop.window, "Transform Tool");
        QCOMPARE(tool->shortcut(), QKeySequence(Qt::CTRL | Qt::Key_T));
        QVERIFY(std::ranges::any_of(shop.window.menuBar()->findChildren<QMenu*>(),
                                    [&](QMenu* menu) { return menu->actions().contains(tool); }));
        // It may be taken before anything is selected.
        tool->trigger();
        QVERIFY(numbers.panel() && shop.canvas().hasFocus());
        QVERIFY(numbers.panel()->minimumSizeHint().width() < 950);
        shop.click({10, 25});
        QVERIFY(isSelected(shop, {str("v1")}));
        QVERIFY(numbers.field("toX").isEnabled());
        tool->trigger();
        QVERIFY(numbers.field("toX").hasFocus());
        numbers.anchor(Anchor::UpperRight);
        QTest::keyClick(&numbers.field("toX"), Qt::Key_Escape);
        const auto isLeft = [&] {
            return !numbers.panel() && !shop.canvas().reference() && !shop.canvas().isPicking();
        };
        QVERIFY(isLeft() && action(shop.window, "Select")->isChecked());
        QVERIFY(shop.canvas().hasFocus());
        // The next time it begins where the point was the last time.
        tool->trigger();
        QVERIFY(numbers.isAt({60, 40}));
        numbers.press("pick");
        action(shop.window, "Scissors")->trigger();
        QVERIFY(!numbers.panel() && cutStrip(shop) && !shop.canvas().reference());
        shop.go({30, 10});
        QVERIFY(!shop.canvas().snap()); // these take the very place
        tool->trigger();
        QVERIFY(!cutStrip(shop) && numbers.panel() && !shop.canvas().isPicking());
        // A tool without questions of its own leaves it open, others do not.
        action(shop.window, "Rotate a Quarter to the Left")->trigger();
        QVERIFY(shop.settles());
        QVERIFY(numbers.panel());
        action(shop.window, "Rotate...")->trigger();
        const Below below{shop};
        QVERIFY(isLeft() && below.path());
        tool->trigger();
        QVERIFY(!below.path() && numbers.panel());
        QVERIFY(press(numbers.panel(), "Close"));
        QVERIFY(isLeft());
        tool->trigger();
        QVERIFY(killHost(shop.window.project(0)));
        QVERIFY(isLeft() && !tool->isEnabled());
    }

    // ---- Nodes

    // With one rectangle from (10, 10) to (60, 40) that is selected.
    static void takeNodes(Workshop& shop) {
        shop.click({10, 25});
        QVERIFY(isSelected(shop, {str("v1")}));
        action(shop.window, "Edit Nodes")->trigger();
        const Nodes nodes{shop};
        QVERIFY(nodes.panel());
        QVERIFY(nodes.says("Click a node"));
    }

    void takesTheNodeTool() {
        Workshop shop(2);
        const Nodes nodes{shop};
        QAction* tool = action(shop.window, "Edit Nodes");
        // With its key, and before anything is selected.
        shop.key(Qt::Key_N);
        QVERIFY(nodes.panel() && tool->isChecked() && shop.canvas().hasFocus());
        QVERIFY(!action(shop.window, "Select")->isChecked());
        // 1000 pixels with letters of the usual size.
        QVERIFY(nodes.panel()->minimumSizeHint().width() * 96 < 1000 * shop.window.logicalDpiX());
        QVERIFY(nodes.says("Click the outline"));
        for (const char* each : {"line", "arc", "curve", "corner", "smooth", "symmetric", "add",
                                 "remove", "cut", "start", "reverse"})
            QVERIFY2(!nodes.button(each).isEnabled(), each);
        QVERIFY(!nodes.field("x").isEnabled() && !nodes.field("y").isEnabled());
        shop.click({10, 25});
        QVERIFY(nodes.says("Click a node"));
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        QVERIFY(nodes.button("reverse").isEnabled() && !nodes.button("line").isEnabled());
        // What is chosen goes first, then the tool.
        shop.click({10, 25});
        QVERIFY(nodes.says("1 segment"));
        QVERIFY(nodes.button("curve").isEnabled() && nodes.button("add").isEnabled());
        QVERIFY(!nodes.button("cut").isEnabled());
        shop.key(Qt::Key_Escape);
        QVERIFY(nodes.panel() && nodes.says("Click a node"));
        // Beside everything it stays the same object, and another outline is taken instead.
        shop.click({35, 100});
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        shop.click({110, 25});
        QCOMPARE(shop.selected(), QStringList{str("v2")});
        QVERIFY(nodes.says("Click a node"));
        shop.click({110, 10});
        QVERIFY(nodes.says("1 node(s)"));
        QVERIFY(nodes.isAt("110", "10"));
        shop.key(Qt::Key_Escape);
        shop.key(Qt::Key_Escape);
        QVERIFY(!nodes.panel() && action(shop.window, "Select")->isChecked());
        // Two show the nodes of both, and a click is for what is under it.
        shop.click({10, 25}, Qt::ShiftModifier);
        QVERIFY(isSelected(shop, {str("v1"), str("v2")}));
        tool->trigger();
        QVERIFY(nodes.says("Click a node"));
        shop.click({10, 25});
        QVERIFY(isSelected(shop, {str("v1"), str("v2")}));
        QVERIFY(nodes.says("1 segment(s)"));
        // Other tools take its place, and it theirs.
        action(shop.window, "Scissors")->trigger();
        QVERIFY(!nodes.panel() && cutStrip(shop));
        tool->trigger();
        QVERIFY(nodes.panel() && !cutStrip(shop));
        QVERIFY(press(nodes.panel(), "Close"));
        QVERIFY(!nodes.panel() && shop.canvas().hasFocus());
        tool->trigger();
        QVERIFY(killHost(shop.window.project(0)));
        QVERIFY(!nodes.panel() && !tool->isEnabled());
    }

    void movesNodes() {
        Workshop shop(2);
        takeNodes(shop);
        const Nodes nodes{shop};
        QVERIFY(nodes.shows("10,10 60,10 60,40 10,40"));
        const std::int64_t before = shop.project().view()->revision;
        // It snaps to the corner of the other, and shows at once.
        shop.press({60, 10});
        QVERIFY(nodes.isAt("60", "10"));
        shop.go({80, 12});
        QVERIFY(!shop.canvas().snap());
        shop.go({110, 10.5});
        QVERIFY(shop.canvas().snap());
        QVERIFY(nodes.isAt("110", "10"));
        shop.release({110, 10.5});
        QVERIFY(!shop.canvas().snap());
        QVERIFY(nodes.shows("10,10 110,10 60,40 10,40"));
        QVERIFY(nodes.brings("10,10 110,10 60,40 10,40"));
        QCOMPARE(shop.project().view()->revision, before + 1);
        QVERIFY(nodes.says("1 node(s)"));
        // By numbers. One that was not changed stays as it is.
        nodes.enter("y", "-2.125");
        QVERIFY(shop.settles());
        QVERIFY(nodes.isAt("110", "-2.125"));
        QCOMPARE(geom::nodesOf(contoursOf(shop, 0)[0])[1].at, geom::Vec2(110, -2.125));
        // What is typed is forgotten with Escape.
        nodes.field("x").setFocus();
        nodes.field("x").selectAll();
        QTest::keyClicks(&nodes.field("x"), str("7"));
        QTest::keyClick(&nodes.field("x"), Qt::Key_Escape);
        QVERIFY(shop.canvas().hasFocus());
        QVERIFY(nodes.isAt("110", "-2.125"));
        nodes.enter("x", "-");
        QVERIFY(nodes.hint().startsWith(str("Type a number")));
        QTest::keyClick(&nodes.field("x"), Qt::Key_Escape);
        // The letter is one of the text there.
        nodes.field("x").setFocus();
        QTest::keyClick(&nodes.field("x"), Qt::Key_N);
        QVERIFY(nodes.panel());
        // All that are in a frame go along. The arrow keys are one step until the key is released.
        shop.press({5, 50});
        shop.go({30, 45});
        shop.go({80, 30});
        shop.release({80, 30});
        QVERIFY(nodes.says("2 node(s)"));
        QVERIFY(!nodes.field("x").isEnabled());
        const std::int64_t then = shop.project().view()->revision;
        QTest::keyPress(&shop.canvas(), Qt::Key_Up);
        QTest::keyPress(&shop.canvas(), Qt::Key_Up, Qt::ShiftModifier);
        QTest::keyPress(&shop.canvas(), Qt::Key_Up, Qt::ControlModifier);
        QTest::keyRelease(&shop.canvas(), Qt::Key_Up);
        QVERIFY(nodes.brings("10,10 110,-2.1 60,51.1 10,51.1"));
        QCOMPARE(shop.project().view()->revision, then + 1);
        for (int i = 0; i < 3; ++i)
            action(shop.window, "Undo")->trigger();
        QVERIFY(nodes.brings("10,10 60,10 60,40 10,40"));
        // The nodes are still the same ones.
        QVERIFY(nodes.says("2 node(s)"));
        QCOMPARE(shop.messages, QStringList{});
    }

    void leavesADrag() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        const std::int64_t before = shop.project().view()->revision;
        shop.press({60, 40});
        shop.go({80, 60});
        QVERIFY(!nodes.isAt("60", "40"));
        shop.key(Qt::Key_Escape);
        QVERIFY(nodes.isAt("60", "40"));
        shop.release({80, 60});
        QTest::keyPress(&shop.canvas(), Qt::Key_Left);
        QVERIFY(nodes.isAt("59", "40"));
        shop.key(Qt::Key_Escape);
        QTest::keyRelease(&shop.canvas(), Qt::Key_Left);
        QVERIFY(nodes.isAt("60", "40"));
        // A click that trembles moves nothing.
        shop.press({60, 40});
        shop.go({60.9, 40.9});
        shop.release({60.9, 40.9});
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, before);
        QVERIFY(nodes.panel() && nodes.shows("10,10 60,10 60,40 10,40"));
    }

    void shapesSegments() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({35, 40});
        nodes.push("curve");
        QVERIFY(nodes.shows("10,10 60,10 60,40b 10,40"));
        shop.key(Qt::Key_L);
        QVERIFY(nodes.shows("10,10 60,10 60,40 10,40"));
        QVERIFY(!nodes.button("line").isEnabled() && !nodes.button("arc").isEnabled());
        // A pull at a line makes an arc of it that goes there.
        const auto isNear = [&](geom::Vec2 point) {
            const auto hit = shop.canvas().index().at(point, 1.0);
            return hit == str("v1");
        };
        shop.press({35, 10});
        shop.go({35, 0});
        shop.go({35, -10});
        shop.release({35, -10});
        QVERIFY(nodes.brings("10,10a 60,10 60,40 10,40"));
        QVERIFY(isNear({35, -10}));
        // It stays about where it is as a curve, and as an arc again. How high the arc is depends
        // on the pixel that the mouse was on.
        const geom::Segment arc = contoursOf(shop, 0)[0].segments()[0];
        const auto inThirds = [&](const char* kind) {
            const geom::Vec2 one = arc.pointAt(1.0 / 3.0);
            const geom::Vec2 two = arc.pointAt(2.0 / 3.0);
            return (Nodes::place({10, 10}) + str(kind) + u' ' + Nodes::place(one) + str(kind) +
                    u' ' + Nodes::place(two) + str(kind) + str(" 60,10 60,40 10,40"))
                .toLatin1();
        };
        nodes.push("curve");
        QVERIFY(nodes.brings(inThirds("b").constData()));
        shop.key(Qt::Key_A);
        QVERIFY(nodes.brings(inThirds("a").constData()));
        nodes.push("curve");
        QVERIFY(nodes.brings(inThirds("b").constData()));
        // The handles of a chosen node can be dragged. Those of a smooth one turn together.
        shop.click({60, 25});
        nodes.push("curve");
        shop.click({60, 10});
        shop.key(Qt::Key_S);
        QVERIFY(shop.settles());
        const auto node = [&] {
            const auto all = geom::nodesOf(contoursOf(shop, 0)[0]);
            return *std::ranges::find(all, geom::Vec2(60, 10), &geom::Node::at);
        };
        QCOMPARE(node().type, geom::NodeType::Smooth);
        nodes.push("symmetric");
        QVERIFY(shop.settles());
        QCOMPARE(node().type, geom::NodeType::Symmetric);
        const geom::Vec2 in = *node().in;
        shop.press(in);
        shop.go({40, 5});
        shop.go({40, 10});
        shop.release({40, 10});
        QVERIFY(shop.settles());
        QVERIFY(geom::distance(*node().in, {40, 10}) < 1.0);
        QVERIFY(geom::distance(*node().out, {80, 10}) < 1.0);
        // With Shift the other one stays.
        const geom::Vec2 out = *node().out;
        shop.press(*node().in);
        shop.go({45, 5});
        shop.go({50, 0});
        QTest::keyPress(&shop.canvas(), Qt::Key_Shift);
        shop.release({50, 0});
        QTest::keyRelease(&shop.canvas(), Qt::Key_Shift);
        QVERIFY(shop.settles());
        QVERIFY(geom::distance(*node().in, {50, 0}) < 1.0);
        QVERIFY(geom::distance(*node().out, out) < 1e-6);
        shop.key(Qt::Key_K);
        QVERIFY(shop.settles());
        QCOMPARE(node().type, geom::NodeType::Corner);
        QCOMPARE(shop.messages, QStringList{});
    }

    void addsAndRemovesNodes() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        nodes.doubleClick({35, 40});
        QVERIFY(nodes.says("1 node(s)"));
        QCOMPARE(geom::nodesOf(contoursOf(shop, 0)[0]).size(), std::size_t(4)); // not sent yet
        QVERIFY(until([&] { return geom::nodesOf(contoursOf(shop, 0)[0]).size() == 5; }));
        shop.key(Qt::Key_Backspace);
        QVERIFY(nodes.brings("10,10 60,10 60,40 10,40"));
        // In the middle of the chosen segment, or where the pointer is.
        shop.click({40, 10});
        nodes.push("add");
        QVERIFY(nodes.brings("10,10 35,10 60,10 60,40 10,40"));
        action(shop.window, "Delete")->trigger();
        QVERIFY(nodes.brings("10,10 60,10 60,40 10,40"));
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        shop.go({60, 25});
        shop.key(Qt::Key_I);
        QVERIFY(shop.settles());
        QCOMPARE(geom::nodesOf(contoursOf(shop, 0)[0]).size(), std::size_t(5));
        shop.key(Qt::Key_D);
        QVERIFY(nodes.brings("10,10 60,10 60,40 10,40"));
        // Where it starts, and which way it goes.
        shop.click({60, 40});
        shop.key(Qt::Key_P);
        QVERIFY(nodes.brings("60,40 10,40 10,10 60,10"));
        nodes.push("reverse");
        QVERIFY(nodes.brings("60,40 60,10 10,10 10,40"));
        // All of them are the whole object.
        action(shop.window, "Select All")->trigger();
        QVERIFY(nodes.says("4 node(s)"));
        action(shop.window, "Select None")->trigger();
        QVERIFY(nodes.says("Click a node"));
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Delete")->trigger();
        QVERIFY(hasObjects(shop, 0));
        QVERIFY(nodes.says("Click the outline"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(hasObjects(shop, 1));
        QCOMPARE(shop.messages, QStringList{});
    }

    // Whether Delete is about nodes or segments is known only when it is its turn.
    void removesWhatWasChosenLast() {
        Workshop shop(1);
        takeNodes(shop);
        shop.click({60, 40});
        shop.key(Qt::Key_Right);
        QVERIFY(shop.settles());
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_Delete); // the node
        shop.click({35, 10});
        shop.key(Qt::Key_Delete);
        settleAll(shop);
        QCOMPARE(Nodes::of(shop.project().view(), 0), str("60,10 10,40 10,10"));
        QVERIFY(!contoursOf(shop, 0)[0].closed());
        QCOMPARE(shop.messages, QStringList{});
    }

    // The outline of another object, and a node of it before the host has said whether it has any.
    void clicksANodeOfAnotherAtOnce() {
        Workshop shop(2);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({135, 10});
        shop.click({160, 40});
        QVERIFY(until([&] { return nodes.field("x").isEnabled(); }));
        QVERIFY(nodes.isAt("160", "40"));
        // And what is asked for behind that is about this node.
        shop.click({35, 10});
        shop.click({60, 40});
        shop.key(Qt::Key_Delete);
        settleAll(shop);
        QCOMPARE(Nodes::of(shop.project().view(), 0), str("10,10 60,10 10,40"));
        QCOMPARE(Nodes::of(shop.project().view(), 1), str("110,10 160,10 160,40 110,40"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(nodes.brings("10,10 60,10 60,40 10,40"));
        QCOMPARE(shop.messages, QStringList{});
    }
    // Of two that are chosen, the one that is clicked again stays. Also before any is known.
    void clicksOneOfTwoNodesAtOnce() {
        Workshop shop(2);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({135, 10});
        shop.click({160, 40});
        shop.click({160, 10}, Qt::ShiftModifier);
        shop.click({160, 40});
        QVERIFY(until([&] { return nodes.field("x").isEnabled(); }));
        shop.key(Qt::Key_Delete);
        settleAll(shop);
        QCOMPARE(Nodes::of(shop.project().view(), 1), str("110,10 160,10 110,40"));
        QCOMPARE(shop.messages, QStringList{});
    }
    // The button is still held when the answer comes. From then on the node goes along.
    void dragsANodeOfAnotherAtOnce() {
        Workshop shop(2);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({135, 10});
        shop.press({160, 40});
        shop.go({180, 60});
        QVERIFY(until([&] { return nodes.field("x").isEnabled(); }));
        shop.go({170, 70});
        shop.release({170, 70});
        settleAll(shop);
        // The pointer is on whole pixels.
        const auto& outline = shop.project().view()->sheets[0].layers[0].drawables[1]->contours[0];
        QCOMPARE(geom::nodesOf(outline).size(), std::size_t(4));
        QVERIFY(geom::distance(outline.segments()[1].end(), {170, 70}) < 0.5);
        QCOMPARE(outline.segments()[0].start(), (geom::Vec2{110, 10}));
        QCOMPARE(outline.segments()[0].end(), (geom::Vec2{160, 10}));
        QCOMPARE(outline.segments()[2].end(), (geom::Vec2{110, 40}));
        QCOMPARE(shop.messages, QStringList{});
    }
    // Then what was clicked turns out to have no nodes, or to be gone.
    void clicksANodeThatIsNone_data() {
        QTest::addColumn<bool>("isGone");
        QTest::newRow("group") << false;
        QTest::newRow("gone") << true;
    }
    void clicksANodeThatIsNone() {
        QFETCH(const bool, isGone);
        Workshop shop(3);
        QVERIFY(doneAt(shop.agent->command("arrange.group", obj({{"objects", str("v2 v3")}}))) > 0);
        QVERIFY(shop.settles());
        takeNodes(shop);
        const Nodes nodes{shop};
        const doc::Id group = shop.canvas().view()->sheets[0].layers[0].drawables[1]->id;
        if (isGone)
            QVERIFY(shop.isDoneUnseen("arrange.delete", obj({{"objects", group}})));
        shop.click({135, 10});
        shop.click({160, 40});
        settleAll(shop);
        QVERIFY(nodes.says(isGone ? "Click the outline" : "This is a group."));
        QVERIFY(!nodes.field("x").isEnabled());
        QCOMPARE(shop.messages, QStringList{});
        // Nothing of it is left for the next one.
        shop.click({35, 10});
        QVERIFY(nodes.says("Click a node"));
        shop.click({60, 40});
        QVERIFY(nodes.isAt("60", "40"));
        shop.key(Qt::Key_Delete);
        QVERIFY(nodes.brings("10,10 60,10 10,40"));
        QCOMPARE(shop.messages, QStringList{});
    }

    void removesSegments() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        QVERIFY(!nodes.button("removeSegments").isEnabled());
        shop.click({40, 10});
        QVERIFY(nodes.button("removeSegments").isEnabled());
        nodes.push("removeSegments");
        QVERIFY(nodes.brings("60,10 60,40 10,40 10,10"));
        QVERIFY(!contoursOf(shop, 0)[0].closed());
        QVERIFY(nodes.says("Click a node"));
        // With the key, and with Delete if there are no nodes that it could be about.
        shop.click({40, 40});
        shop.key(Qt::Key_X);
        QVERIFY(shop.settles());
        QCOMPARE(contoursOf(shop, 0).size(), std::size_t(2));
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        action(shop.window, "Undo")->trigger();
        QVERIFY(nodes.brings("60,10 60,40 10,40 10,10"));
        shop.click({60, 25});
        action(shop.window, "Delete")->trigger();
        QVERIFY(nodes.brings("60,40 10,40 10,10"));
        shop.click({10, 25});
        shop.key(Qt::Key_Backspace);
        QVERIFY(nodes.brings("60,40 10,40"));
        // A chosen node comes first.
        action(shop.window, "Undo")->trigger();
        QVERIFY(nodes.brings("60,40 10,40 10,10"));
        shop.click({10, 25});
        shop.click({10, 40}, Qt::ShiftModifier);
        shop.key(Qt::Key_Delete);
        QVERIFY(nodes.brings("60,40 10,10"));
        // The last one is the whole object.
        shop.click({35, 25});
        shop.key(Qt::Key_Delete);
        QVERIFY(hasObjects(shop, 0));
        action(shop.window, "Undo")->trigger();
        QVERIFY(hasObjects(shop, 1));
        QCOMPARE(shop.messages, QStringList{});
    }

    void cutsAtNodes() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({10, 10});
        shop.click({60, 40}, Qt::ShiftModifier);
        QVERIFY(nodes.says("2 node(s)"));
        nodes.push("cut");
        QVERIFY(hasObjects(shop, 2));
        QVERIFY(shop.settles());
        for (std::size_t i = 0; i < 2; ++i) {
            QCOMPARE(contoursOf(shop, i).size(), std::size_t(1));
            QVERIFY(!contoursOf(shop, i)[0].closed());
            QCOMPARE(contoursOf(shop, i)[0].segments().size(), std::size_t(2));
        }
        action(shop.window, "Undo")->trigger();
        QVERIFY(hasObjects(shop, 1));
        QVERIFY(nodes.brings("10,10 60,10 60,40 10,40"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // Each finds what the one before left, however slow the host is.
    void nodesThatWait() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        for (int i = 0; i < 5; ++i)
            shop.key(Qt::Key_Right);
        QVERIFY(nodes.shows("10,10 60,10 65,40 10,40"));
        shop.key(Qt::Key_P);
        nodes.enter("x", "70");
        QVERIFY(nodes.shows("70,40 10,40 10,10 60,10"));
        // What the window does not know yet comes first.
        action(shop.window, "Undo")->trigger();
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_R);
        nodes.enter("y", "50");
        QVERIFY(nodes.shows("70,40 10,40 10,10 60,10"));
        QVERIFY(nodes.brings("10,10 10,40 65,50 60,10"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // What waits is for the object that was edited then, not for the one that is taken next.
    void nodesOfWhatIsLeft() {
        Workshop shop(2);
        takeNodes(shop);
        shop.click({60, 40});
        shop.key(Qt::Key_Right);
        shop.key(Qt::Key_R);
        shop.click({110, 25});
        QCOMPARE(shop.selected(), QStringList{str("v2")});
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(Nodes::of(shop.project().view(), 1), str("110,10 160,10 160,40 110,40"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // What waits for an undone step is for the object of then.
    void whatWaitsStaysWithItsObject() {
        Workshop shop(2);
        takeNodes(shop);
        shop.click({60, 40});
        shop.key(Qt::Key_Right);
        QVERIFY(shop.settles());
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_R);
        shop.click({110, 25});
        QCOMPARE(shop.selected(), QStringList{str("v2")});
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(Nodes::of(shop.project().view(), 0), str("10,10 60,10 60,40 10,40"));
        QCOMPARE(Nodes::of(shop.project().view(), 1), str("110,10 160,10 160,40 110,40"));
        QCOMPARE(shop.messages,
                 QStringList{str("What was still waiting to be done was left out.")});
    }

    // An Undo behind it would take back something older than what the person meant.
    void nodesUndoBehindWhatIsLeftOut_data() {
        QTest::addColumn<bool>("isLeaving");
        QTest::newRow("another object") << false;
        QTest::newRow("another tool") << true;
    }
    void nodesUndoBehindWhatIsLeftOut() {
        QFETCH(const bool, isLeaving);
        Workshop shop(2);
        savedOnce(shop);
        takeNodes(shop);
        shop.click({60, 40});
        shop.key(Qt::Key_Right);
        QVERIFY(shop.settles());
        shop.key(Qt::Key_Right);
        QVERIFY(shop.settles());
        const QString once = str("10,10 60,10 61,40 10,40");
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_Delete);
        action(shop.window, "Save")->trigger();
        action(shop.window, "Undo")->trigger();
        if (isLeaving)
            action(shop.window, "Select")->trigger();
        else
            shop.click({110, 25});
        settleAll(shop);
        QCOMPARE(shop.messages, QStringList{str("What was still waiting to be done was left out. "
                                                "What was to follow was left out too.")});
        QCOMPARE(Nodes::of(shop.project().view(), 0), once);
    }

    // The node is gone by the first order, so the second has nothing to do.
    void nodesUndoBehindAnOrderForNothing_data() {
        QTest::addColumn<QString>("second");
        for (const char* second : {"delete", "move", "add", "cut"})
            QTest::newRow(second) << str(second);
    }
    void nodesUndoBehindAnOrderForNothing() {
        QFETCH(const QString, second);
        Workshop shop(1);
        savedOnce(shop);
        takeNodes(shop);
        shop.click({60, 40});
        shop.key(Qt::Key_Right);
        QVERIFY(shop.settles());
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_Delete);
        const Nodes nodes{shop};
        if (second == str("delete"))
            shop.key(Qt::Key_Delete);
        else if (second == str("move"))
            nodes.enter("x", "30");
        else if (second == str("add"))
            nodes.doubleClick({60, 25}); // on a side that goes with the node
        else
            nodes.push("cut");
        action(shop.window, "Save")->trigger();
        action(shop.window, "Undo")->trigger();
        settleAll(shop);
        QCOMPARE(Nodes::of(shop.project().view(), 0), str("10,10 60,10 10,40"));
        QCOMPARE(shop.messages, QStringList{str("Nothing was changed. What was to follow was left "
                                                "out too.")});
    }

    // An order is about what was chosen when it was given, also if something else is by its turn.
    // The place is the one the pointer was at, wherever it goes until then.
    void newNodeWaitsWithItsPlace() {
        Workshop shop(1);
        takeNodes(shop);
        shop.click({60, 40});
        shop.key(Qt::Key_Right);
        QVERIFY(shop.settles());
        action(shop.window, "Undo")->trigger();
        shop.go({35, 10});
        shop.key(Qt::Key_I);
        shop.go({35, 40});
        settleAll(shop);
        QCOMPARE(contoursOf(shop, 0)[0].segments().size(), std::size_t(5));
        QVERIFY(isNodeNear(shop, 0, {10, 10}) && isNodeNear(shop, 1, {35, 10}));
        QVERIFY(isNodeNear(shop, 2, {60, 10}));
        QCOMPARE(shop.messages, QStringList{});
    }

    // Nor may it reach the hand of a tool that was left.
    void whatIsChosenIsNotForOthers_data() {
        QTest::addColumn<bool>("isLeft");
        QTest::newRow("another object") << false;
        QTest::newRow("the tool left") << true;
    }
    void whatIsChosenIsNotForOthers() {
        QFETCH(const bool, isLeft);
        Workshop shop(2);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        shop.key(Qt::Key_Right);
        QVERIFY(shop.settles());
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_Delete);
        action(shop.window, "Select All")->trigger();
        if (isLeft) {
            action(shop.window, "Select")->trigger();
            settleAll(shop);
            QVERIFY(!nodes.panel());
        } else {
            shop.click({135, 10});
            settleAll(shop);
            QCOMPARE(shop.selected(), QStringList{str("v2")});
            QVERIFY(nodes.says("Click a node"));
        }
        for (const std::size_t i : {0U, 1U})
            QCOMPARE(contoursOf(shop, i)[0].segments().size(), std::size_t(4));
    }

    // An order that does something is taken back by the Undo behind it.
    void nodesUndoBehindAnOrder() {
        Workshop shop(1);
        savedOnce(shop);
        takeNodes(shop);
        shop.click({60, 40});
        shop.key(Qt::Key_Right);
        QVERIFY(shop.settles());
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_Delete);
        action(shop.window, "Save")->trigger();
        action(shop.window, "Undo")->trigger();
        settleAll(shop);
        QCOMPARE(Nodes::of(shop.project().view(), 0), str("10,10 60,10 60,40 10,40"));
        QCOMPARE(shop.messages, QStringList{});
        // It was carried out, not only left out.
        action(shop.window, "Redo")->trigger();
        settleAll(shop);
        QCOMPARE(Nodes::of(shop.project().view(), 0), str("10,10 60,10 10,40"));
    }

    void whatIsChosenNextWaits_data() {
        QTest::addColumn<QString>("next");
        QTest::addColumn<QString>("says");
        QTest::addColumn<QString>("shape");
        const QString without = str("10,10 60,10 10,40");
        QTest::newRow("click") << str("click") << str("1 node(s)") << without;
        QTest::newRow("click with Shift") << str("shift") << str("1 node(s)") << without;
        QTest::newRow("click beside") << str("beside") << str("Click a node") << without;
        QTest::newRow("frame") << str("frame") << str("2 node(s)") << without;
        QTest::newRow("all") << str("all") << str("3 node(s)") << without;
        QTest::newRow("none") << str("none") << str("Click a node") << without;
        QTest::newRow("drag") << str("drag") << str("1 node(s)") << QString();
        // The click is no step to undo, so this takes back the Delete.
        QTest::newRow("undo") << str("undo") << str("1 node(s)") << str("10,10 60,10 60,40 10,40");
    }
    void whatIsChosenNextWaits() {
        QFETCH(const QString, next);
        QFETCH(const QString, says);
        QFETCH(const QString, shape);
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        shop.key(Qt::Key_Right);
        QVERIFY(shop.settles());
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_Delete);
        if (next == str("click") || next == str("undo")) {
            shop.click({10, 40});
        } else if (next == str("shift")) {
            shop.click({10, 40}, Qt::ShiftModifier);
        } else if (next == str("beside")) {
            shop.click({200, 200});
        } else if (next == str("frame")) {
            shop.press({0, 0});
            shop.go({5, 30});
            shop.go({20, 50});
            shop.release({20, 50});
        } else if (next == str("drag")) {
            shop.press({10, 40});
            settleAll(shop);
            shop.go({15, 50});
            shop.go({20, 60});
            shop.release({20, 60});
        } else {
            action(shop.window, next == str("all") ? "Select All" : "Select None")->trigger();
        }
        if (next == str("undo"))
            action(shop.window, "Undo")->trigger();
        settleAll(shop);
        if (next == str("drag")) {
            QCOMPARE(contoursOf(shop, 0)[0].segments().size(), std::size_t(3));
            QVERIFY(isNodeNear(shop, 0, {10, 10}) && isNodeNear(shop, 1, {60, 10}));
            QVERIFY(isNodeNear(shop, 2, {20, 60}));
        } else {
            QCOMPARE(Nodes::of(shop.project().view(), 0), shape);
        }
        QVERIFY(nodes.says(says.toLatin1().constData()));
        QCOMPARE(shop.messages, QStringList{});
    }

    void dragsWhatIsChosen() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        // A frame with Shift adds to what is chosen, one without starts anew.
        const auto frame = [&](geom::Vec2 from, geom::Vec2 to, Qt::KeyboardModifiers keys) {
            shop.press(from, keys);
            shop.go({(from.x + to.x) / 2, (from.y + to.y) / 2});
            shop.go(to);
            shop.release(to);
        };
        frame({50, 0}, {70, 20}, {});
        QVERIFY(nodes.says("1 node(s)"));
        frame({50, 30}, {70, 50}, Qt::ShiftModifier);
        QVERIFY(nodes.says("2 node(s)"));
        // Each of them takes the others along.
        shop.press({60, 40});
        shop.go({70, 45});
        shop.go({80, 50});
        shop.release({80, 50});
        QVERIFY(shop.settles());
        QVERIFY(nodes.says("2 node(s)"));
        const auto all = geom::nodesOf(contoursOf(shop, 0)[0]);
        QCOMPARE(all.size(), std::size_t(4));
        // Both the grip and the place are on whole pixels, which are less than 1 mm.
        QVERIFY(geom::distance(all[1].at, {80, 20}) < 1.0);
        QVERIFY(geom::distance(all[2].at, {80, 50}) < 1.0);
        QCOMPARE(all[2].at - all[1].at, geom::Vec2(0, 30));
        QCOMPARE(all[0].at, geom::Vec2(10, 10));
        QCOMPARE(all[3].at, geom::Vec2(10, 40));
        frame({0, 0}, {20, 20}, {});
        QVERIFY(nodes.says("1 node(s)"));
        QCOMPARE(shop.messages, QStringList{});
    }

    void snapsNodes() {
        Workshop shop(2);
        takeNodes(shop);
        const Nodes nodes{shop};
        const auto node = [&](std::size_t i) {
            return geom::nodesOf(
                shop.canvas().view()->sheets[0].layers[0].drawables[0]->contours[0])[i];
        };
        // To the other nodes of the same object, exactly.
        shop.press({60, 40});
        shop.go({40, 41});
        shop.go({10.8, 40.8});
        QVERIFY(shop.canvas().snap());
        shop.release({10.8, 40.8});
        QCOMPARE(node(2).at, geom::Vec2(10, 40));
        QVERIFY(shop.settles());
        action(shop.window, "Undo")->trigger();
        QVERIFY(nodes.brings("10,10 60,10 60,40 10,40"));
        // Ctrl switches it off for as long as it is held.
        shop.press({60, 40});
        shop.go({90, 41});
        shop.go({110.8, 40.8});
        QVERIFY(shop.canvas().snap());
        QTest::keyPress(&shop.canvas(), Qt::Key_Control);
        QVERIFY(!shop.canvas().snap());
        QTest::keyRelease(&shop.canvas(), Qt::Key_Control);
        QVERIFY(shop.canvas().snap());
        QTest::keyPress(&shop.canvas(), Qt::Key_Control);
        QTest::mouseRelease(&shop.canvas(), Qt::LeftButton, Qt::ControlModifier,
                            shop.at({110.8, 40.8}));
        QTest::keyRelease(&shop.canvas(), Qt::Key_Control);
        // Both the grip and the place are on whole pixels, which are less than 1 mm.
        QVERIFY(geom::distance(node(2).at, {110.8, 40.8}) < 1.0);
        QVERIFY(node(2).at != geom::Vec2(110, 40));
        QVERIFY(shop.settles());
        action(shop.window, "Undo")->trigger();
        QVERIFY(nodes.brings("10,10 60,10 60,40 10,40"));
        // With snapping off it is the other way round.
        shop.canvas().setSnapping(false);
        shop.press({60, 40});
        shop.go({90, 41});
        shop.go({110.8, 40.8});
        QVERIFY(!shop.canvas().snap());
        QTest::keyPress(&shop.canvas(), Qt::Key_Control);
        QVERIFY(shop.canvas().snap());
        shop.key(Qt::Key_Escape);
        QTest::keyRelease(&shop.canvas(), Qt::Key_Control);
        shop.release({110.8, 40.8});
        shop.canvas().setSnapping(true);
        // The end of a handle goes where the pointer is.
        shop.click({60, 25});
        nodes.push("curve");
        shop.click({60, 40});
        QVERIFY(shop.settles());
        QVERIFY(node(2).in);
        shop.press(*node(2).in);
        shop.go({90, 41});
        shop.go({110.8, 40.8});
        QVERIFY(!shop.canvas().snap());
        shop.release({110.8, 40.8});
        QVERIFY(geom::distance(*node(2).in, {110.8, 40.8}) < 1.0);
        QVERIFY(*node(2).in != geom::Vec2(110, 40));
        QCOMPARE(shop.messages, QStringList{});
    }

    // ---- The nodes of several objects

    static void takeNodesOfAll(Workshop& shop) {
        shop.canvas().selectAll();
        action(shop.window, "Edit Nodes")->trigger();
        QVERIFY(Nodes{shop}.says("Click a node"));
    }
    // Those of the first two, in the project and then in the picture.
    static bool bringsBoth(Workshop& shop, const char* wanted) {
        const auto both = [](const proto::ViewPtr& view) {
            return Nodes::of(view, 0) + str(" | ") + Nodes::of(view, 1);
        };
        const bool does = until([&] {
            shop.agent->pump();
            return both(shop.project().view()) == str(wanted);
        });
        if (!does)
            qWarning() << both(shop.project().view()) << shop.messages;
        return does && shop.settles() && both(shop.canvas().view()) == str(wanted);
    }
    // Around the right side of the first and the left one of the second.
    static void frameBetween(Workshop& shop) {
        shop.press({45, 52});
        shop.go({90, 30});
        shop.go({125, 3});
        shop.release({125, 3});
    }

    // Another client changes which of them comes first while a node of one is held.
    void nodeOfTheSameObjectInAnotherOrder() {
        Workshop shop(2);
        shop.canvas().setSnapping(false);
        takeNodesOfAll(shop);
        QVERIFY(bringsBoth(shop, kTwo));
        shop.press({110, 40});
        const std::int64_t revision = shop.project().view()->revision;
        QVERIFY(shop.isDoneUnseen("arrange.reorder",
                                  obj({{"objects", str("v1")}, {"to", str("front")}})));
        QVERIFY(until([&] { return shop.project().view()->revision > revision; }));
        shop.go({112, 60});
        shop.go({115, 90});
        shop.release({115, 90});
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{});
        // The second one is the lower one now.
        QCOMPARE(frameOf(shop, 1), str("10.00,10.00 60.00,40.00"));
        const geom::Vec2 at = geom::nodesOf(contoursOf(shop, 0)[0])[3].at;
        QVERIFY(geom::distance(at, {115, 90}) < 1.0);
    }

    // Taken hold of before the window knows which nodes there are.
    void dragsANodeOfTwoObjectsTooEarly() {
        Workshop shop(2);
        shop.canvas().setSnapping(false);
        shop.canvas().selectAll();
        action(shop.window, "Edit Nodes")->trigger();
        shop.press({110, 40});
        shop.go({112, 60});
        shop.go({115, 90});
        shop.release({115, 90});
        QVERIFY(until([&] {
            shop.agent->pump();
            return frameOf(shop, 1) != str("110.00,10.00 160.00,40.00");
        }));
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 60.00,40.00"));
        QVERIFY(geom::distance(geom::nodesOf(contoursOf(shop, 1)[0])[3].at, {115, 90}) < 1.0);
    }

    void movesNodesOfTwoObjects() {
        Workshop shop(2);
        shop.canvas().setSnapping(false);
        takeNodesOfAll(shop);
        const Nodes nodes{shop};
        frameBetween(shop);
        QVERIFY(nodes.says("4 node(s)"));
        QVERIFY(!nodes.field("x").isEnabled());
        // With a key, and as one step.
        shop.key(Qt::Key_Right);
        QVERIFY(bringsBoth(shop, "10,10 61,10 61,40 10,40 | 111,10 160,10 160,40 111,40"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(bringsBoth(shop, kTwo));
        action(shop.window, "Redo")->trigger();
        QVERIFY(bringsBoth(shop, "10,10 61,10 61,40 10,40 | 111,10 160,10 160,40 111,40"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(bringsBoth(shop, kTwo));
        // With the mouse all go the same way, whichever is taken.
        QVERIFY(nodes.says("4 node(s)"));
        shop.press({110, 40});
        shop.go({112, 60});
        shop.go({115, 90});
        shop.release({115, 90});
        QVERIFY(shop.settles());
        const auto node = [&](std::size_t object, std::size_t i) {
            return geom::nodesOf(contoursOf(shop, object)[0])[i].at;
        };
        const geom::Vec2 by = node(1, 3) - geom::Vec2{110, 40};
        QVERIFY(geom::distance(by, {5, 50}) < 1.0);
        QVERIFY(geom::distance(node(0, 1), geom::Vec2{60, 10} + by) < 1e-6);
        QVERIFY(geom::distance(node(0, 2), geom::Vec2{60, 40} + by) < 1e-6);
        QVERIFY(geom::distance(node(1, 0), geom::Vec2{110, 10} + by) < 1e-6);
        QCOMPARE(node(0, 0), geom::Vec2(10, 10));
        QCOMPARE(node(1, 2), geom::Vec2(160, 40));
        action(shop.window, "Undo")->trigger();
        QVERIFY(bringsBoth(shop, kTwo));
        // One of them has a place, and only its object changes.
        shop.click({160, 40});
        QVERIFY(nodes.says("1 node(s)"));
        QVERIFY(nodes.isAt("160", "40"));
        nodes.enter("x", "170");
        QVERIFY(bringsBoth(shop, "10,10 60,10 60,40 10,40 | 110,10 160,10 170,40 110,40"));
        QCOMPARE(shop.messages, QStringList{});
    }

    void dragsNodesOfTwoObjectsOntoAThird() {
        Workshop shop(3);
        shop.click({10, 25});
        shop.click({110, 25}, Qt::ShiftModifier);
        action(shop.window, "Edit Nodes")->trigger();
        const Nodes nodes{shop};
        QVERIFY(nodes.says("Click a node"));
        frameBetween(shop);
        QVERIFY(nodes.says("4 node(s)"));
        // To a node of the other one that stays, and to one of an object that is not edited.
        shop.press({110, 40});
        shop.go({140, 41});
        shop.go({160.6, 40.6});
        QVERIFY(shop.canvas().snap());
        QCOMPARE(shop.canvas().snap()->point, geom::Vec2(160, 40));
        shop.go({210.6, 40.6});
        QVERIFY(shop.canvas().snap());
        shop.release({210.6, 40.6});
        QVERIFY(bringsBoth(shop, "10,10 160,10 160,40 10,40 | 210,10 160,10 160,40 210,40"));
        // What is not among them is edited alone, once it is clicked.
        shop.click({260, 25});
        QVERIFY(isSelected(shop, {str("v3")}));
        QCOMPARE(shop.messages, QStringList{});
    }

    void changesNodesOfTwoObjects() {
        Workshop shop(2);
        takeNodesOfAll(shop);
        const Nodes nodes{shop};
        // Nothing is chosen: both turn round. One is: only its object does.
        shop.key(Qt::Key_R);
        QVERIFY(bringsBoth(shop, "10,10 10,40 60,40 60,10 | 110,10 110,40 160,40 160,10"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(bringsBoth(shop, kTwo));
        shop.click({110, 40});
        shop.key(Qt::Key_R);
        QVERIFY(bringsBoth(shop, "10,10 60,10 60,40 10,40 | 110,10 110,40 160,40 160,10"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(bringsBoth(shop, kTwo));
        // A new start is for one node, and a new node for one segment.
        frameBetween(shop);
        QVERIFY(nodes.says("4 node(s)"));
        QVERIFY(!nodes.button("start").isEnabled());
        QVERIFY(!nodes.button("add").isEnabled());
        // The segments between the chosen nodes.
        shop.key(Qt::Key_B);
        QVERIFY(bringsBoth(shop, "10,10 60,10b 60,40 10,40 | 110,10 160,10 160,40 110,40b"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(bringsBoth(shop, kTwo));
        shop.key(Qt::Key_X);
        QVERIFY(bringsBoth(shop, "60,40 10,40 10,10 60,10 | 110,10 160,10 160,40 110,40"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(bringsBoth(shop, kTwo));
        // A new node is then the only one that is chosen.
        shop.click({10, 40});
        shop.click({160, 25}, Qt::ShiftModifier);
        QVERIFY(nodes.says("1 node(s) and 1 segment(s)"));
        nodes.push("add");
        QVERIFY(bringsBoth(shop, "10,10 60,10 60,40 10,40 | 110,10 160,10 160,25 160,40 110,40"));
        QVERIFY(nodes.says("1 node(s) chosen"));
        QVERIFY(nodes.isAt("160", "25"));
        shop.click({10, 40}, Qt::ShiftModifier);
        QVERIFY(nodes.says("2 node(s)"));
        shop.key(Qt::Key_Delete);
        QVERIFY(bringsBoth(shop, "10,10 60,10 60,40 | 110,10 160,10 160,40 110,40"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(bringsBoth(shop, "10,10 60,10 60,40 10,40 | 110,10 160,10 160,25 160,40 110,40"));
        QCOMPARE(shop.messages, QStringList{});
    }

    void cutsTwoObjectsAtNodes() {
        Workshop shop(2);
        takeNodesOfAll(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        shop.click({110, 40}, Qt::ShiftModifier);
        QVERIFY(nodes.says("2 node(s)"));
        shop.key(Qt::Key_C);
        QVERIFY(bringsBoth(shop, "60,40 10,40 10,10 60,10 60,40 | "
                                 "110,40 110,10 160,10 160,40 110,40"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(bringsBoth(shop, kTwo));
        QCOMPARE(shop.messages, QStringList{});
    }

    // If one cannot be changed, no other is.
    void refusesNodesOfTwoObjectsTogether() {
        Workshop shop(2);
        takeNodesOfAll(shop);
        const Nodes nodes{shop};
        frameBetween(shop);
        QVERIFY(nodes.says("4 node(s)"));
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", str("v2")}, {"by", QJsonArray{0, 100}}})));
        shop.key(Qt::Key_Right);
        QVERIFY(bringsBoth(shop, "10,10 60,10 60,40 10,40 | 110,110 160,110 160,140 110,140"));
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY2(shop.messages[0].endsWith(str("The nodes were not changed.")),
                 qPrintable(shop.messages[0]));
    }

    // One of them is gone when all its nodes are, and what waits is for the other.
    void removesOneOfTwoWithItsNodes() {
        Workshop shop(2);
        takeNodesOfAll(shop);
        const Nodes nodes{shop};
        shop.press({2, 48});
        shop.go({30, 30});
        shop.go({70, 4});
        shop.release({70, 4});
        shop.click({160, 25}, Qt::ShiftModifier);
        QVERIFY(nodes.says("4 node(s) and 1 segment(s)"));
        shop.key(Qt::Key_Delete);
        QVERIFY(nodes.says("1 segment(s)"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(bringsBoth(shop, kTwo));
        QCOMPARE(shop.messages, QStringList{});
    }

    // The same behind an Undo, where both have to wait.
    void removesOneOfTwoWhileItWaits() {
        Workshop shop(2);
        takeNodesOfAll(shop);
        const Nodes nodes{shop};
        shop.press({2, 48});
        shop.go({30, 30});
        shop.go({70, 4});
        shop.release({70, 4});
        shop.click({160, 25}, Qt::ShiftModifier);
        QVERIFY(nodes.says("4 node(s) and 1 segment(s)"));
        shop.key(Qt::Key_Down);
        QVERIFY(shop.settles());
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_Delete);
        shop.key(Qt::Key_Right);
        QVERIFY(until([&] {
            shop.agent->pump();
            return objectsIn(shop.project()) == 1 &&
                   Nodes::of(shop.project().view()) == str("110,10 161,10 161,40 110,40");
        }));
        QVERIFY(shop.settles());
        QVERIFY(nodes.says("1 segment(s)"));
        QCOMPARE(shop.messages, QStringList{});
    }

    void leavesGroupsAmongSeveral() {
        Workshop shop(3);
        QVERIFY(doneAt(shop.agent->command("arrange.group", obj({{"objects", str("v2 v3")}}))) > 0);
        QVERIFY(shop.settles());
        takeNodesOfAll(shop);
        const Nodes nodes{shop};
        shop.key(Qt::Key_A, Qt::ControlModifier);
        shop.canvas().selectAll();
        QVERIFY(nodes.says("4 node(s)"));
        shop.key(Qt::Key_Up);
        QVERIFY(bringsBoth(shop, "10,11 60,11 60,41 10,41 | "
                                 "110,10 160,10 160,40 110,40 210,10 260,10 260,40 210,40"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // Before it is known which of them have nodes.
    void framesNodesOfTwoObjectsTooEarly() {
        Workshop shop(2);
        shop.canvas().selectAll();
        QVERIFY(shop.settles());
        action(shop.window, "Edit Nodes")->trigger();
        frameBetween(shop);
        shop.key(Qt::Key_Right);
        QVERIFY(bringsBoth(shop, "10,10 61,10 61,40 10,40 | 111,10 160,10 160,40 111,40"));
        QCOMPARE(shop.messages, QStringList{});
    }

    void limitsWhoseNodesAreShown() {
        Workshop shop(1);
        QVERIFY(doneAt(shop.agent->command("transform.array",
                                           obj({{"objects", str("v1")},
                                                {"kind", str("grid")},
                                                {"columns", 41},
                                                {"rows", 25},
                                                {"spacing", QJsonArray{0.5, 0.5}}}))) > 0);
        QVERIFY(shop.settles());
        shop.canvas().selectAll();
        QCOMPARE(shop.canvas().selectedHere().size(), NodeEditors::kMost + 1);
        action(shop.window, "Edit Nodes")->trigger();
        const Nodes nodes{shop};
        QVERIFY(nodes.says("The nodes of at most 1024"));
        shop.click({10, 25});
        QVERIFY(nodes.says("Click a node"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // Three edits before the first is answered: of the first, of both, and of the second. With the
    // first refused, the one of both never happens, and the last counted on what it would have
    // made.
    void dropsWhatCountsOnADroppedEdit() {
        Workshop shop(2);
        shop.canvas().setSnapping(false);
        takeNodesOfAll(shop);
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", str("v1")}, {"by", QJsonArray{0, 100}}})));
        shop.click({10, 40});
        shop.key(Qt::Key_Right);
        shop.click({60, 40});
        shop.click({110, 10}, Qt::ShiftModifier);
        shop.key(Qt::Key_Delete);
        // It has another number without the first node.
        shop.click({160, 40});
        shop.key(Qt::Key_Right);
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QVERIFY(bringsBoth(shop, "10,110 60,110 60,140 10,140 | 110,10 160,10 160,40 110,40"));
        QVERIFY(!shop.messages.isEmpty());
    }

    // The end of an open contour is no place to cut, but the node of the other one is.
    void cutsWhatCanBeCutOfTwoObjects() {
        Workshop shop(1);
        line(shop, {110, 10}, {160, 10});
        takeNodesOfAll(shop);
        shop.click({60, 40});
        shop.click({110, 10}, Qt::ShiftModifier);
        QVERIFY(Nodes{shop}.says("2 node(s)"));
        shop.key(Qt::Key_C);
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{});
        QVERIFY(bringsBoth(shop, "60,40 10,40 10,10 60,10 60,40 | 110,10 160,10"));
    }

    // The refused edit is about v1, the next about v1 and v2, then v2 and v3, then v3 alone. What
    // is about others goes on, and so does an Undo of the last of that.
    void dropsAllThatCountOnDroppedEdits() {
        Workshop shop(5);
        shop.canvas().setSnapping(false);
        takeNodesOfAll(shop);
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", str("v1")}, {"by", QJsonArray{0, 100}}})));
        shop.click({10, 40});
        shop.key(Qt::Key_Right);
        shop.click({310, 40});
        shop.key(Qt::Key_Right);
        shop.click({60, 40});
        shop.click({110, 10}, Qt::ShiftModifier);
        shop.key(Qt::Key_Delete);
        shop.click({160, 40});
        shop.click({210, 10}, Qt::ShiftModifier);
        shop.key(Qt::Key_Delete);
        shop.click({260, 40});
        shop.key(Qt::Key_Right);
        shop.click({360, 40});
        shop.click({410, 10}, Qt::ShiftModifier);
        shop.key(Qt::Key_Delete);
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        const auto all = [&] {
            QStringList each;
            for (std::size_t i = 0; i < 5; ++i)
                each << Nodes::of(shop.canvas().view(), i);
            return each;
        };
        QStringList wanted{str("10,110 60,110 60,140 10,140"), str("110,10 160,10 160,40 110,40"),
                           str("210,10 260,10 260,40 210,40"), str("310,10 360,10 311,40"),
                           str("460,10 460,40 410,40")};
        QCOMPARE(all(), wanted);
        QCOMPARE(shop.messages.size(), 1);
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        wanted[3] = str("310,10 360,10 360,40 311,40");
        wanted[4] = str("410,10 460,10 460,40 410,40");
        QCOMPARE(all(), wanted);
    }

    // An Undo of an edit that was dropped as it counted on a dropped one takes back nothing else.
    void undoesNothingForAnEditDroppedInTurn() {
        Workshop shop(3);
        shop.canvas().setSnapping(false);
        takeNodesOfAll(shop);
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", str("v1")}, {"by", QJsonArray{0, 100}}})));
        shop.click({10, 40});
        shop.key(Qt::Key_Right);
        shop.click({60, 40});
        shop.click({110, 10}, Qt::ShiftModifier);
        shop.key(Qt::Key_Delete);
        shop.click({160, 40});
        shop.key(Qt::Key_Right);
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t{3});
        QVERIFY(bringsBoth(shop, "10,110 60,110 60,140 10,140 | 110,10 160,10 160,40 110,40"));
        // The nodes are as they are at the host again.
        shop.click({160, 40});
        shop.key(Qt::Key_Right);
        QVERIFY(bringsBoth(shop, "10,110 60,110 60,140 10,140 | 110,10 160,10 161,40 110,40"));
    }

    // All nodes of a closed path, of an open one with a node in the middle and of a line.
    void cutsAtAllNodesOfSeveral() {
        Workshop shop(1);
        line(shop, {110, 10}, {160, 10});
        line(shop, {110, 60}, {160, 60});
        takeNodesOfAll(shop);
        shop.click({135, 10});
        Nodes{shop}.push("add");
        QVERIFY(shop.settles());
        QCOMPARE(Nodes::of(shop.project().view(), 1), str("110,10 135,10 160,10"));
        shop.canvas().selectAll();
        QVERIFY(Nodes{shop}.says("9 node(s)"));
        shop.key(Qt::Key_C);
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{});
        QStringList all;
        for (const auto& each : shop.project().view()->sheets[0].layers[0].drawables)
            for (const geom::Contour& contour : each->contours)
                all << (contour.closed() ? str("closed")
                                         : QString::number(contour.segments().size()));
        QCOMPARE(all, QStringList(7, str("1")));
        QCOMPARE(objectsIn(shop.project()), std::size_t{7});
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t{3});
        QVERIFY(bringsBoth(shop, "10,10 60,10 60,40 10,40 | 110,10 135,10 160,10"));
    }

    // Then the host says why, once.
    void cutsNothingAtTheEndsOfSeveral() {
        Workshop shop(0);
        line(shop, {110, 10}, {160, 10});
        line(shop, {110, 60}, {160, 60});
        takeNodesOfAll(shop);
        shop.canvas().selectAll();
        QVERIFY(Nodes{shop}.says("4 node(s)"));
        const std::int64_t revision = shop.project().view()->revision;
        shop.key(Qt::Key_C);
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY2(shop.messages.front().contains(str("An open contour is not cut at its own ends.")),
                 qPrintable(shop.messages.front()));
        QCOMPARE(shop.project().view()->revision, revision);
        QVERIFY(Nodes{shop}.says("4 node(s)"));
    }

    // With every node of 1024 objects in the hand.
    void movesNodesOfAsManyAsCanBe() {
        Workshop shop(1);
        QVERIFY(doneAt(shop.agent->command("transform.array",
                                           obj({{"objects", str("v1")},
                                                {"kind", str("grid")},
                                                {"columns", 32},
                                                {"rows", 32},
                                                {"spacing", QJsonArray{0.5, 0.5}}}))) > 0);
        QVERIFY(shop.settles());
        shop.canvas().setSnapping(false);
        shop.canvas().selectAll();
        QCOMPARE(shop.canvas().selectedHere().size(), NodeEditors::kMost);
        action(shop.window, "Edit Nodes")->trigger();
        const Nodes nodes{shop};
        QVERIFY(nodes.says("Click a node"));
        shop.key(Qt::Key_A, Qt::ControlModifier);
        shop.canvas().selectAll();
        QVERIFY(nodes.says("4096 node(s)"));
        QElapsedTimer timer;
        timer.start();
        shop.press({10, 10});
        for (int i = 1; i <= 20; ++i) {
            shop.go({10.0 + i, 10.0 + i});
            shop.canvas().repaint();
        }
        qInfo("20 moves with 4096 nodes in %lld ms", static_cast<long long>(timer.elapsed()));
        shop.key(Qt::Key_Escape);
        shop.release({30, 30});
        shop.key(Qt::Key_Up);
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("10.00,11.00 60.00,41.00"));
        QCOMPARE(frameOf(shop, 1023), str("25.50,26.50 75.50,56.50"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 60.00,40.00"));
        QCOMPARE(frameOf(shop, 1023), str("25.50,25.50 75.50,55.50"));
        QCOMPARE(shop.messages, QStringList{});
    }

    void undoesNodesOfTwoObjectsInQuickSuccession() {
        Workshop shop(2);
        shop.canvas().setSnapping(false);
        takeNodesOfAll(shop);
        frameBetween(shop);
        QVERIFY(Nodes{shop}.says("4 node(s)"));
        shop.key(Qt::Key_Right);
        shop.key(Qt::Key_B);
        shop.key(Qt::Key_Up);
        for (int i = 0; i < 3; ++i)
            action(shop.window, "Undo")->trigger();
        for (int i = 0; i < 2; ++i)
            action(shop.window, "Redo")->trigger();
        shop.key(Qt::Key_Right);
        action(shop.window, "Undo")->trigger();
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.settles());
        QVERIFY(bringsBoth(shop, "10,10 61,10 61,40 10,40 | 111,10 160,10 160,40 111,40"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // While a node of both is dragged, one of them goes: by another client, or by Undo.
    void oneOfTwoGoesInADrag() {
        Workshop shop(2);
        shop.canvas().setSnapping(false);
        takeNodesOfAll(shop);
        const Nodes nodes{shop};
        frameBetween(shop);
        QVERIFY(nodes.says("4 node(s)"));
        shop.press({110, 40});
        shop.go({112, 60});
        shop.go({115, 90});
        QVERIFY(doneAt(shop.agent->command("arrange.delete", obj({{"objects", str("v1")}}))) > 0);
        QVERIFY(until([&] {
            shop.agent->pump();
            return objectsIn(shop.project()) == 1;
        }));
        shop.go({116, 92});
        shop.release({116, 92});
        QVERIFY(shop.settles());
        QCOMPARE(Nodes::of(shop.project().view()), str("110,10 160,10 160,40 110,40"));
        QVERIFY(nodes.says("2 node(s)"));
        shop.key(Qt::Key_Right);
        QVERIFY(nodes.brings("111,10 160,10 160,40 111,40"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // And before the window can know of it, while it still asks which of them are paths.
    void oneOfTwoGoesBeforeTheAnswer() {
        Workshop shop(2);
        shop.canvas().selectAll();
        QVERIFY(shop.settles());
        QVERIFY(shop.isDoneUnseen("arrange.delete", obj({{"objects", str("v1")}})));
        action(shop.window, "Edit Nodes")->trigger();
        const Nodes nodes{shop};
        shop.key(Qt::Key_Right);
        QVERIFY(nodes.says("Click a node"));
        QVERIFY(shop.settles());
        QCOMPARE(Nodes::of(shop.project().view()), str("110,10 160,10 160,40 110,40"));
        shop.click({110, 40});
        shop.key(Qt::Key_Right);
        QVERIFY(nodes.brings("110,10 160,10 160,40 111,40"));
    }

    // Others are chosen before the answer. What was pressed then is not for them.
    void choosesOthersBeforeTheAnswer() {
        Workshop shop(3);
        shop.canvas().selectAll();
        action(shop.window, "Edit Nodes")->trigger();
        frameBetween(shop);
        shop.key(Qt::Key_Right);
        shop.canvas().selectOnly({str("v2")});
        shop.canvas().setFocus();
        shop.click({110, 10});
        shop.key(Qt::Key_Down);
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(Nodes::of(shop.project().view(), 0), str("10,10 60,10 60,40 10,40"));
        QCOMPARE(Nodes::of(shop.project().view(), 1), str("110,9 160,10 160,40 110,40"));
    }

    // The tool or the whole project goes while the answer is on its way.
    void leavesNodesOfTwoObjectsTooEarly() {
        Workshop shop(2);
        shop.canvas().selectAll();
        action(shop.window, "Edit Nodes")->trigger();
        frameBetween(shop);
        shop.key(Qt::Key_Right);
        action(shop.window, "Scissors")->trigger();
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 60.00,40.00"));
        action(shop.window, "Select")->trigger();
        shop.canvas().selectAll();
        action(shop.window, "Edit Nodes")->trigger();
        shop.press({110, 40});
        shop.go({115, 60});
        action(shop.window, "Close Project")->trigger();
        // Waits for what is still held.
        QTest::qWait(100);
        QVERIFY(shop.window.findChildren<QMessageBox*>().isEmpty());
        shop.release({115, 60});
        QMessageBox* box = question(shop.window);
        QVERIFY(box && press(box, "Don't Save"));
        QVERIFY(until([&] { return shop.window.projectCount() == 0; }));
    }

    // Everything that can be bent, turned and typed, with objects that share a place.
    void changesNodesOfObjectsAtTheSamePlace() {
        Workshop shop(1);
        rectangleAt(shop, {60, 10}, 50, 30);
        shop.canvas().setSnapping(false);
        takeNodesOfAll(shop);
        const Nodes nodes{shop};
        // The two on each other go together, and stay together.
        shop.press({52, 48});
        shop.go({60, 30});
        shop.go({68, 32});
        shop.release({68, 32});
        QVERIFY(nodes.says("2 node(s)"));
        QVERIFY(!nodes.field("x").isEnabled());
        shop.key(Qt::Key_Up, Qt::ShiftModifier);
        QVERIFY(bringsBoth(shop, "10,10 60,10 60,50 10,40 | 60,10 110,10 110,40 60,50"));
        shop.key(Qt::Key_Escape);
        // One of them alone, by its number.
        shop.click({60, 50});
        QVERIFY(nodes.says("1 node(s)"));
        nodes.enter("y", "40.5");
        QVERIFY(bringsBoth(shop, "10,10 60,10 60,50 10,40 | 60,10 110,10 110,40 60,40.5"));
        shop.canvas().setFocus();
        shop.key(Qt::Key_Delete);
        QVERIFY(bringsBoth(shop, "10,10 60,10 60,50 10,40 | 60,10 110,10 110,40"));
        // A segment is bent in its own object.
        shop.press({110, 25});
        shop.go({120, 25});
        shop.go({130, 25});
        shop.release({130, 25});
        QVERIFY(shop.settles());
        QCOMPARE(Nodes::of(shop.project().view(), 0), str("10,10 60,10 60,50 10,40"));
        QCOMPARE(Nodes::of(shop.project().view(), 1), str("60,10 110,10a 110,40"));
        for (int i = 0; i < 4; ++i)
            action(shop.window, "Undo")->trigger();
        QVERIFY(shop.settles());
        QVERIFY(bringsBoth(shop, "10,10 60,10 60,40 10,40 | 60,10 110,10 110,40 60,40"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // Where the outlines of the moving objects were is nothing to snap to, of none of them.
    void snapsToNothingOfTheMovingObjects() {
        Workshop shop(2);
        takeNodesOfAll(shop);
        frameBetween(shop);
        QVERIFY(Nodes{shop}.says("4 node(s)"));
        shop.press({110, 40});
        shop.go({100, 30});
        for (const geom::Vec2 at : {geom::Vec2{60.4, 25.2}, geom::Vec2{110.4, 25.2}}) {
            shop.go(at);
            QVERIFY(!shop.canvas().snap());
        }
        shop.key(Qt::Key_Escape);
        shop.release({110.4, 25.2});
        QVERIFY(shop.settles());
        QVERIFY(bringsBoth(shop, kTwo));
    }

    // Two groups have nothing to edit, and a click on one of them does not take the other away.
    void clicksOneOfTwoGroups() {
        Workshop shop(4);
        for (const char* pair : {"v1 v2", "v3 v4"})
            QVERIFY(doneAt(shop.agent->command("arrange.group", obj({{"objects", str(pair)}}))) >
                    0);
        QVERIFY(shop.settles());
        shop.canvas().selectAll();
        action(shop.window, "Edit Nodes")->trigger();
        const Nodes nodes{shop};
        QVERIFY(nodes.says("These are groups"));
        const QStringList both = shop.selected();
        QCOMPARE(both.size(), 2);
        shop.click({10, 25});
        QVERIFY(shop.settles());
        QCOMPARE(shop.selected(), both);
        QVERIFY(nodes.says("These are groups"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // Both at once come out as each of them on its own.
    void changesKindsOfTwoObjectsAsOfEach() {
        // Returns what it was before the last step.
        const auto bend = [](Workshop& shop, const char* name) {
            frameBetween(shop);
            shop.key(Qt::Key_B);
            shop.key(Qt::Key_Right);
            // A curve that is straight does not say where an arc would go, and corners cannot be
            // made corners.
            if (str(name) == str("arc") || str(name) == str("corner"))
                shop.key(Qt::Key_S);
            const bool isDone = shop.settles() && shop.settles();
            std::vector before{contoursOf(shop, 0), contoursOf(shop, 1)};
            Nodes{shop}.push(name);
            if (!isDone || !shop.settles())
                before.clear();
            return before;
        };
        for (const char* name :
             {"line", "arc", "corner", "smooth", "symmetric", "remove", "removeSegments"}) {
            Workshop both(2);
            both.canvas().setSnapping(false);
            takeNodesOfAll(both);
            const auto before = bend(both, name);
            QCOMPARE(before.size(), std::size_t{2});
            Workshop each(2);
            each.canvas().setSnapping(false);
            for (const char* id : {"v1", "v2"}) {
                each.canvas().selectOnly({str(id)});
                if (!action(each.window, "Edit Nodes")->isChecked())
                    action(each.window, "Edit Nodes")->trigger();
                QVERIFY(Nodes{each}.says("Click a node"));
                QVERIFY(!bend(each, name).empty());
            }
            for (std::size_t i = 0; i < 2; ++i)
                QVERIFY2(contoursOf(both, i) == contoursOf(each, i), name);
            QCOMPARE(both.messages, QStringList{});
            // One step for both.
            QVERIFY2(contoursOf(both, 0) != before[0] && contoursOf(both, 1) != before[1], name);
            action(both.window, "Undo")->trigger();
            QVERIFY(both.settles());
            QVERIFY(both.settles());
            QVERIFY2(contoursOf(both, 0) == before[0] && contoursOf(both, 1) == before[1], name);
        }
    }

    // The program behind the window dies before it has said which of them have nodes, and with
    // nodes of both in the hand.
    void theHostDiesWithNodesOfTwoObjects() {
        for (const bool isHeld : {false, true}) {
            Workshop shop(2);
            shop.canvas().selectAll();
            QVERIFY(shop.settles());
            action(shop.window, "Edit Nodes")->trigger();
            if (isHeld) {
                QVERIFY(Nodes{shop}.says("Click a node"));
                frameBetween(shop);
                shop.press({110, 40});
                shop.go({112, 60});
                shop.go({115, 90});
            } else {
                frameBetween(shop);
                shop.key(Qt::Key_Right);
            }
            QVERIFY(killHost(shop.window.project(0)));
            shop.key(Qt::Key_Delete);
            shop.release({115, 90});
            QVERIFY(press(shop.window.project(0), "Reopen"));
            QVERIFY(shows(shop.window, 0));
            QCOMPARE(Nodes::of(shop.project().view(), 0) + str(" | ") +
                         Nodes::of(shop.project().view(), 1),
                     str(kTwo));
        }
    }

    // Live shapes become paths by it, and the layer of one can be locked.
    void changesNodesOfLiveShapes() {
        Workshop shop(1);
        QCOMPARE(
            run(shop.project(), "draw.circle",
                obj({{"on", layerIds(shop)[0]}, {"centre", QJsonArray{150, 25}}, {"radius", 20}})),
            QString());
        QVERIFY(shop.settles());
        QCOMPARE(run(shop.project(), "layer.add", obj({{"sheet", "s1"}, {"name", "Upper"}})),
                 QString());
        QVERIFY(shop.settles());
        QCOMPARE(run(shop.project(), "draw.rectangle",
                     obj({{"on", layerIds(shop)[1]},
                          {"corner", QJsonArray{210, 10}},
                          {"size", QJsonArray{50, 30}}})),
                 QString());
        QVERIFY(shop.settles());
        takeNodesOfAll(shop);
        const Nodes nodes{shop};
        shop.canvas().selectAll();
        shop.key(Qt::Key_A, Qt::ControlModifier);
        QVERIFY(nodes.says("10 node(s)"));
        shop.key(Qt::Key_Up);
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("10.00,11.00 60.00,41.00"));
        QCOMPARE(frameOf(shop, 1), str("130.00,6.00 170.00,46.00"));
        // One of the layers is locked: its object is no longer among them.
        (void)shop.agent->command("layer.lock", obj({{"id", layerIds(shop)[1]}, {"locked", true}}));
        QVERIFY(nodes.says("6 node(s)"));
        shop.key(Qt::Key_Down);
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 60.00,40.00"));
        const auto& upper = shop.project().view()->sheets[0].layers[1].drawables;
        QCOMPARE(upper.at(0)->contours[0].bounds().min, geom::Vec2(210, 11));
        // Locked by someone else, before the window can know of it.
        QVERIFY(
            shop.isDoneUnseen("layer.lock", obj({{"id", layerIds(shop)[0]}, {"locked", true}})));
        shop.key(Qt::Key_Down);
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 60.00,40.00"));
        QCOMPARE(shop.messages.size(), 1);
    }

    // It moves by as much as the pointer, wherever on the mark that took it, to a round number.
    void keepsTheGripOfANode() {
        Workshop shop(1);
        takeNodes(shop);
        const Camera& camera = shop.canvas().camera();
        const QPoint from = shop.at({60, 40}) + QPoint(3, -2);
        const QPoint to = from + QPoint(97, -53);
        QTest::mousePress(&shop.canvas(), Qt::LeftButton, {}, from);
        QTest::mouseMove(&shop.canvas(), from + QPoint(40, -20));
        QTest::mouseMove(&shop.canvas(), to);
        QTest::mouseRelease(&shop.canvas(), Qt::LeftButton, {}, to);
        QVERIFY(shop.settles());
        const geom::Vec2 is = geom::nodesOf(contoursOf(shop, 0)[0])[2].at;
        const geom::Vec2 wanted =
            geom::Vec2{60, 40} + (camera.toSheet(QPointF(to)) - camera.toSheet(QPointF(from)));
        const double steps = camera.stepsPerMm();
        QCOMPARE(is, geom::Vec2(roundedTo(wanted.x, steps), roundedTo(wanted.y, steps)));
        QVERIFY(is != wanted); // or this would not show that it is rounded
        QCOMPARE(shop.messages, QStringList{});
    }

    // A click on one of several leaves only that one. Several can be dragged by it, so it is not
    // before the button is released.
    void choosesOneOfSeveralNodes() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 10});
        shop.click({60, 40}, Qt::ShiftModifier);
        shop.click({10, 40}, Qt::ShiftModifier);
        QVERIFY(nodes.says("3 node(s)"));
        shop.press({60, 40});
        QVERIFY(nodes.says("3 node(s)"));
        shop.release({60, 40});
        QVERIFY(nodes.says("1 node(s)"));
        QVERIFY(nodes.isAt("60", "40"));
        // With Shift it goes, and a click on nothing with it changes nothing.
        shop.click({10, 40}, Qt::ShiftModifier);
        shop.click({60, 40}, Qt::ShiftModifier);
        QVERIFY(nodes.isAt("10", "40"));
        shop.click({35, 25}, Qt::ShiftModifier);
        QVERIFY(nodes.isAt("10", "40"));
        QCOMPARE(shop.messages, QStringList{});
    }

    void keysOfTheNodeTool() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        const std::int64_t before = shop.project().view()->revision;
        // Those with Ctrl or Alt are for the menus.
        for (const Qt::KeyboardModifier with : {Qt::ControlModifier, Qt::AltModifier}) {
            QTest::keyClick(&shop.canvas(), Qt::Key_P, with);
            QVERIFY(shop.settles());
            QCOMPARE(shop.project().view()->revision, before);
        }
        // Two arrow keys that are held together are one step, until both are released.
        QTest::keyPress(&shop.canvas(), Qt::Key_Right);
        QTest::keyPress(&shop.canvas(), Qt::Key_Up);
        QTest::keyRelease(&shop.canvas(), Qt::Key_Right);
        QTest::keyPress(&shop.canvas(), Qt::Key_Up);
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, before);
        QTest::keyRelease(&shop.canvas(), Qt::Key_Up);
        QVERIFY(nodes.brings("10,10 60,10 61,42 10,40"));
        QCOMPARE(shop.project().view()->revision, before + 1);
        // One that is held sends releases too, which are none.
        const auto send = [&](QEvent::Type type, bool isRepeat) {
            QKeyEvent event(type, Qt::Key_Left, {}, {}, isRepeat);
            QCoreApplication::sendEvent(&shop.canvas(), &event);
        };
        send(QEvent::KeyPress, false);
        for (int i = 0; i < 3; ++i) {
            send(QEvent::KeyRelease, true);
            send(QEvent::KeyPress, true);
        }
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, before + 1);
        send(QEvent::KeyRelease, false);
        QVERIFY(nodes.brings("10,10 60,10 57,42 10,40"));
        QCOMPARE(shop.project().view()->revision, before + 2);
        QVERIFY2(shop.messages.isEmpty(), qPrintable(shop.messages.join(str(" | "))));
    }

    // As with the other tools: what waits is what the person did last.
    void undoTakesBackAWaitingNodeEdit() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        shop.key(Qt::Key_Right);
        QVERIFY(shop.settles());
        QVERIFY(nodes.shows("10,10 60,10 61,40 10,40"));
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_R); // these two wait for it
        nodes.enter("y", "50");
        action(shop.window, "Undo")->trigger();
        QVERIFY(nodes.brings("10,10 10,40 60,40 60,10"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(nodes.brings("10,10 60,10 60,40 10,40"));

        shop.key(Qt::Key_Right);
        QVERIFY(shop.settles());
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_R);
        action(shop.window, "Undo")->trigger();
        // Nothing waits any more, so the first step can be had again.
        action(shop.window, "Redo")->trigger();
        QVERIFY(nodes.brings("10,10 60,10 61,40 10,40"));
        QCOMPARE(shop.messages, QStringList{});
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_R);
        action(shop.window, "Redo")->trigger();
        QCOMPARE(shop.messages, QStringList{str("Nothing to redo.")});
        QVERIFY(nodes.brings("10,10 10,40 60,40 60,10"));
    }

    // Right after an Undo it is not known yet where the nodes are.
    void nudgesNodesBehindAnUndo() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        shop.key(Qt::Key_Right);
        QVERIFY(shop.settles());
        QVERIFY(nodes.shows("10,10 60,10 61,40 10,40"));
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_Up, Qt::ShiftModifier);
        shop.key(Qt::Key_Left);
        QVERIFY(nodes.brings("10,10 60,10 59,50 10,40"));
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{});
        // And nothing hangs on to the next one.
        shop.key(Qt::Key_Down);
        QVERIFY(nodes.brings("10,10 60,10 59,49 10,40"));
    }

    // With Alt, or once the menu is open.
    void lettersOfTheMenus() {
        Workshop shop(1);
        const auto letterOf = [](const QString& title) {
            const qsizetype at = QString(title).remove(str("&&")).indexOf(u'&');
            return at < 0 ? QChar() : QString(title).remove(str("&&"))[at + 1].toLower();
        };
        const auto letters = [&](const QList<QAction*>& actions) {
            QString all;
            for (const QAction* each : actions)
                if (const QChar letter = letterOf(each->text()); !letter.isNull())
                    all += letter;
            return all;
        };
        const auto twice = [](const QString& all) {
            return std::ranges::any_of(all, [&](QChar c) { return all.count(c) > 1; });
        };
        const QString bar = letters(shop.window.menuBar()->actions());
        QVERIFY2(!twice(bar), qPrintable(bar));
        for (const QMenu* menu : shop.window.menuBar()->findChildren<QMenu*>()) {
            const QString all = letters(menu->actions());
            QVERIFY2(!twice(all), qPrintable(menu->title() + str(": ") + all));
        }
        // Those of a panel work beside the ones of the bar.
        shop.click({10, 25});
        action(shop.window, "Copies in a Circle...")->trigger();
        const auto boxes =
            shop.window.findChildren<PathPanel*>().back()->findChildren<QCheckBox*>();
        QVERIFY(!boxes.isEmpty());
        for (const QCheckBox* box : boxes)
            QVERIFY2(!bar.contains(letterOf(box->text())), qPrintable(box->text()));
    }

    // There is one order for what is done to nodes and for everything else.
    void nodeEditsAndOthersInTurn() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        shop.key(Qt::Key_Right);
        QVERIFY(shop.settles());
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_R); // from here on they wait
        action(shop.window, "Rotate a Quarter to the Left")->trigger();
        QVERIFY(nodes.brings("50,0 20,0 20,50 50,50"));
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_R);
        action(shop.window, "Rotate a Quarter to the Left")->trigger();
        action(shop.window, "Undo")->trigger();
        QVERIFY(nodes.brings("10,10 60,10 60,40 10,40"));
        QCOMPARE(shop.messages, QStringList{});
        // What still waits when the tool is left is not done, and that is said.
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_R);
        action(shop.window, "Select")->trigger();
        QVERIFY(!nodes.panel());
        QVERIFY(shop.settles() && shop.settles());
        QCOMPARE(Nodes::of(shop.project().view(), 0), str("10,10 10,40 60,40 60,10"));
        QCOMPARE(shop.messages,
                 QStringList{str("What was still waiting to be done was left out.")});
    }

    void nodeEditAfterARefusal() {
        Workshop shop(1);
        takeNodes(shop);
        shop.click({60, 40});
        shop.key(Qt::Key_Right);
        QVERIFY(shop.settles());
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", str("v1")}, {"by", QJsonArray{0, 100}}})));
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_R);
        QVERIFY(until([&] {
            shop.agent->pump();
            return !shop.messages.isEmpty();
        }));
        QVERIFY(shop.settles() && shop.settles());
        QCOMPARE(Nodes::of(shop.project().view(), 0), str("10,110 60,110 61,140 10,140"));
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY(shop.messages[0].startsWith(str("Someone else changed the project")));
        QVERIFY(shop.messages[0].endsWith(str("What was to follow was left out too.")));
    }

    void nodesThatOthersChange() {
        Workshop shop(2);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", str("v1")}, {"by", QJsonArray{0, 100}}})));
        shop.key(Qt::Key_Right);
        QVERIFY(until([&] {
            shop.agent->pump();
            return !shop.messages.isEmpty();
        }));
        QVERIFY(shop.settles());
        QVERIFY(nodes.shows("10,110 60,110 60,140 10,140"));
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY(shop.messages[0].startsWith(str("Another program changed this meanwhile")));
        QVERIFY(shop.messages[0].endsWith(str("The nodes were not changed.")));
        // It is still the same node, but none once there are others.
        QVERIFY(nodes.isAt("60", "140"));
        QVERIFY(doneAt(shop.agent->command(
                    "node.add", obj({{"object", str("v1")}, {"at", QJsonArray{35, 110}}}))) > 0);
        QVERIFY(nodes.brings("10,110 35,110 60,110 60,140 10,140"));
        QVERIFY(nodes.says("Click a node"));
        QVERIFY(!nodes.field("x").isEnabled());
        // A group has no nodes of its own.
        shop.key(Qt::Key_Escape);
        shop.click({10, 125});
        shop.click({110, 25}, Qt::ShiftModifier);
        action(shop.window, "Group")->trigger();
        QVERIFY(shop.settles());
        action(shop.window, "Edit Nodes")->trigger();
        QVERIFY(nodes.says("This is a group."));
        QVERIFY(!nodes.button("reverse").isEnabled());
        action(shop.window, "Ungroup")->trigger();
        QVERIFY(nodes.says("Click a node"));
        QVERIFY(shop.settles());
        shop.messages.clear(); // of the group
        // Those on a locked layer are left alone.
        shop.click({110, 25});
        QVERIFY(nodes.says("1 segment(s)"));
        (void)shop.agent->command("layer.lock", obj({{"id", layerIds(shop)[0]}, {"locked", true}}));
        QVERIFY(nodes.says("Click the outline"));
        QVERIFY(!nodes.button("reverse").isEnabled());
        shop.click({110, 25});
        QVERIFY(shop.settles());
        QVERIFY(nodes.says("Click the outline"));
        QCOMPARE(shop.messages, QStringList{});
    }

    static bool isNodeNear(Workshop& shop, std::size_t node, geom::Vec2 point) {
        const geom::Vec2 is = geom::nodesOf(contoursOf(shop, 0)[0]).at(node).at;
        if (geom::distance(is, point) < 1.0) // the pointer is on whole pixels, of about half a mm
            return true;
        qWarning() << node << is.x << is.y;
        return false;
    }

    // The numbers of the nodes in the picture are not those the host has by then.
    void nodesPressedTooEarly() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        shop.key(Qt::Key_P);
        QVERIFY(nodes.brings("60,40 10,40 10,10 60,10"));
        action(shop.window, "Undo")->trigger();
        shop.press({60, 10});
        shop.go({75, 15});
        shop.go({80, 20});
        QVERIFY(nodes.shows("60,40 10,40 10,10 60,10"));
        QVERIFY(shop.settles());
        shop.go({85, 25});
        shop.release({85, 25});
        QVERIFY(shop.settles());
        QVERIFY(isNodeNear(shop, 0, {10, 10}) && isNodeNear(shop, 1, {85, 25}));
        QVERIFY(isNodeNear(shop, 2, {60, 40}) && isNodeNear(shop, 3, {10, 40}));
        // Also if the pointer only rests from then on.
        action(shop.window, "Undo")->trigger();
        shop.press({60, 40});
        shop.go({75, 55});
        QVERIFY(shop.settles());
        shop.release({75, 55});
        QVERIFY(shop.settles());
        QVERIFY(isNodeNear(shop, 1, {60, 10}) && isNodeNear(shop, 2, {75, 55}));
        // Released before that it has its turn, as the node is still where it was seen.
        action(shop.window, "Undo")->trigger();
        shop.press({10, 10});
        shop.go({25, 25});
        shop.release({25, 25});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QVERIFY(isNodeNear(shop, 0, {25, 25}) && isNodeNear(shop, 1, {60, 10}));
        QVERIFY(isNodeNear(shop, 2, {60, 40}) && isNodeNear(shop, 3, {10, 40}));
        QVERIFY(nodes.says("1 node(s)"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(nodes.brings("10,10 60,10 60,40 10,40"));
        // The arrow keys are for the node that was chosen, not for the one that had its number.
        shop.click({60, 40});
        shop.key(Qt::Key_P);
        QVERIFY(shop.settles());
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_Right);
        QVERIFY(nodes.brings("10,10 60,10 61,40 10,40"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // Choosing changes nothing, so a frame does not wait. A drag does, and does not count as a
    // click meanwhile, which would leave one of the two.
    void choosesWhileAnEditIsOnItsWay() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        const auto chosen = [&] { return nodes.hint().section(u' ', 0, 0); };
        shop.click({60, 40});
        shop.key(Qt::Key_P);
        QVERIFY(shop.settles());
        action(shop.window, "Undo")->trigger();
        shop.press({50, 0});
        shop.go({60, 25});
        shop.go({70, 50});
        shop.release({70, 50});
        QCOMPARE(chosen(), str("2"));
        shop.press({60, 40});
        shop.go({75, 55});
        shop.release({75, 55});
        QCOMPARE(chosen(), str("2"));
        // All of that was before the host had answered.
        QVERIFY(nodes.shows("60,40 10,40 10,10 60,10"));
        // Then the node goes that was seen there, though it has another number now.
        QVERIFY(until([&] { return isNodeNear(shop, 2, {75, 55}); }));
        QVERIFY(isNodeNear(shop, 0, {10, 10}) && isNodeNear(shop, 3, {10, 40}));
        QCOMPARE(shop.messages, QStringList{});
    }

    // The node that is taken early has gone elsewhere by the time it can be dragged.
    void dragsANodeThatHasGone() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        nodes.enter("x", "80");
        QVERIFY(nodes.brings("10,10 60,10 80,40 10,40"));
        QVERIFY(shop.settles());
        shop.messages.clear();
        action(shop.window, "Undo")->trigger();
        shop.press({80, 40});
        shop.go({90, 55});
        shop.go({95, 60});
        shop.release({95, 60});
        QVERIFY(nodes.brings("10,10 60,10 60,40 10,40"));
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{str("What was dragged has changed meanwhile. It was "
                                                "left as it was.")});
    }

    // Under the pointer there is another node by the time it goes along.
    void pressedNodeBecomesAnother() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        nodes.enter("x", "30");
        nodes.enter("y", "20");
        QVERIFY(shop.settles());
        shop.click({10, 40});
        nodes.enter("x", "60");
        QVERIFY(nodes.brings("10,10 60,10 30,20 60,40"));
        for (int i = 0; i < 3; ++i)
            action(shop.window, "Undo")->trigger();
        shop.press({60, 40});
        QVERIFY(shop.settles());
        QVERIFY(nodes.shows("10,10 60,10 60,40 10,40"));
        shop.go({75, 55});
        shop.go({80, 60});
        shop.release({80, 60});
        QVERIFY(shop.settles());
        QVERIFY(isNodeNear(shop, 2, {80, 60}) && isNodeNear(shop, 3, {10, 40}));
        QVERIFY(nodes.says("1 node(s)"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // Its handle shows once it is pressed, and is nearer to the pointer then.
    void pressedNodeStaysTheOne() {
        Workshop shop(2);
        (void)shop.agent->command(
            "node.set-kind",
            obj({{"object", "v1"}, {"segments", QJsonArray{0}}, {"kind", "curve"}}));
        QVERIFY(doneAt(shop.agent->command("node.move-handle", obj({{"object", "v1"},
                                                                    {"node", 0},
                                                                    {"side", "out"},
                                                                    {"to", QJsonArray{12, 10}}}))) >
                0);
        QVERIFY(shop.settles());
        takeNodes(shop);
        shop.press({11.5, 10});
        QVERIFY(Nodes{shop}.says("1 node(s)"));
        QVERIFY(doneAt(shop.agent->command(
                    "transform.move", obj({{"objects", "v2"}, {"by", QJsonArray{0, 50}}}))) > 0);
        QVERIFY(shop.settles());
        shop.go({21.5, 20});
        shop.go({31.5, 30});
        shop.release({31.5, 30});
        QVERIFY(shop.settles());
        QVERIFY(isNodeNear(shop, 0, {30, 30}));
        QCOMPARE(shop.messages, QStringList{});
    }

    // A key that is still held is done before what is asked for next.
    void nodeOrderEndsAHeldKey() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        QTest::keyPress(&shop.canvas(), Qt::Key_Right);
        shop.key(Qt::Key_P);
        QTest::keyRelease(&shop.canvas(), Qt::Key_Right);
        QVERIFY(nodes.brings("61,40 10,40 10,10 60,10"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(nodes.brings("10,10 60,10 61,40 10,40"));
        QCOMPARE(shop.messages, QStringList{});
    }

    void typesThePlaceOfANode() {
        Workshop shop(2);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 10});
        // What is typed stays while others work on something else.
        nodes.field("x").setFocus();
        nodes.field("x").selectAll();
        QTest::keyClicks(&nodes.field("x"), str("7"));
        const auto agent = [&](const char* command, const QJsonObject& args) {
            return doneAt(shop.agent->command(command, args)) > 0 && shop.settles();
        };
        QVERIFY(agent("transform.move", obj({{"objects", "v2"}, {"by", QJsonArray{0, 50}}})));
        QCOMPARE(nodes.field("x").text(), str("7"));
        QTest::keyClick(&nodes.field("x"), Qt::Key_Escape);
        // The one that was not typed stays as it is, not as it is shown.
        QVERIFY(agent(
            "node.move",
            obj({{"object", "v1"}, {"nodes", QJsonArray{1}}, {"by", QJsonArray{0, 0.00004}}})));
        const auto place = [&] { return geom::nodesOf(contoursOf(shop, 0)[0])[1].at; };
        const double y = place().y;
        QVERIFY(y != 10.0 && nodes.isAt("60", "10"));
        nodes.enter("x", "70");
        QVERIFY(shop.settles());
        QCOMPARE(place(), geom::Vec2(70, y));
        // The keyboard goes back to the picture when there is nothing to type a place for.
        nodes.field("x").setFocus();
        QVERIFY(agent("node.add", obj({{"object", "v1"}, {"at", QJsonArray{35, 10}}})));
        QVERIFY(!nodes.field("x").isEnabled());
        QVERIFY(shop.canvas().hasFocus());
        QCOMPARE(shop.messages, QStringList{});
    }

    void nodesLookLikeNodes() {
        Workshop shop(1);
        takeNodes(shop);
        const auto colour = [&](geom::Vec2 point) {
            return shop.canvas().grab().toImage().pixelColor(shop.at(point));
        };
        QCOMPARE(colour({60, 40}), QColor(Qt::white));
        shop.click({60, 40});
        QVERIFY(colour({60, 40}) != QColor(Qt::white));
        QCOMPARE(colour({10, 40}), QColor(Qt::white));
    }

    // What others select meanwhile counts after the drag.
    void selectionWaitsForANodeDrag() {
        Workshop shop(2);
        takeNodes(shop);
        QVERIFY(shop.settles());
        shop.press({60, 40});
        shop.go({70, 50});
        shop.go({75, 55});
        QVERIFY(
            shop.agent->command("selection.set", obj({{"select", "v2"}})).contains(str("value")));
        QVERIFY(shop.settles() && shop.settles());
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        shop.release({75, 55});
        QVERIFY(until([&] {
            shop.agent->pump();
            return shop.selected() == QStringList{str("v2")};
        }));
        QVERIFY(shop.settles());
        QVERIFY(isNodeNear(shop, 2, {75, 55}));
        QCOMPARE(shop.messages, QStringList{});
    }

    // The fields say 60 by 20 when the box is ticked. What is done must be what they say.
    void ticksProportionsLate() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        auto& proportional = numbers.part<QCheckBox>("proportional");
        numbers.part<QComboBox>("unit").setCurrentIndex(0);
        proportional.setChecked(false);
        numbers.type("width", "60");
        numbers.type("height", "20");
        proportional.setChecked(true);
        const QString width = numbers.shows("width");
        const QString height = numbers.shows("height");
        numbers.press("resize");
        QVERIFY(shop.settles());
        const geom::Bounds box = contoursOf(shop, 0)[0].bounds();
        QCOMPARE(numberText(roundedTo(box.width(), 1000.0)), width);
        QCOMPARE(numberText(roundedTo(box.height(), 1000.0)), height);
    }

    // What was typed and taken back again was not typed.
    void takesBackTypedNumbers() {
        Workshop shop(0);
        rectangleAt(shop, {10, 20.0004}, 50, 30);
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Transform Tool")->trigger();
        const Numbers numbers{shop};
        numbers.anchor(Anchor::LowerLeft);
        QCOMPARE(numbers.shows("toY"), str("20"));
        numbers.type("toY", "5");
        QTest::keyClick(&numbers.field("toY"), Qt::Key_Z, Qt::ControlModifier);
        if (numbers.shows("toY") != str("20")) // selectAll and the digit are two steps
            QTest::keyClick(&numbers.field("toY"), Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(numbers.shows("toY"), str("20"));
        numbers.enter("toX", "100");
        QVERIFY(numbers.brings("100.00,20.00 150.00,50.00"));
        QCOMPARE(contoursOf(shop, 0)[0].bounds().min.y, 20.0004);
    }

    // The first one is refused, so the person has not seen what the second one would be about.
    void ordersAfterARefusal() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.part<QCheckBox>("proportional").setChecked(false);
        numbers.part<QComboBox>("unit").setCurrentIndex(0);
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", str("v1")}, {"by", QJsonArray{100, 0}}})));
        numbers.enter("angle", "90");
        numbers.enter("width", "10");
        QVERIFY(until([&] {
            shop.agent->pump();
            return !shop.messages.isEmpty();
        }));
        QVERIFY(shop.settles() && shop.settles());
        QCOMPARE(frameOf(shop, 0), str("110.00,10.00 160.00,40.00"));
    }

    // A turn from the menu after a size that waits comes after it.
    void menuAfterAWaitingOrder() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.part<QCheckBox>("proportional").setChecked(false);
        numbers.part<QComboBox>("unit").setCurrentIndex(0);
        numbers.enter("angle", "90"); // -20,10 10,60
        numbers.enter("width", "90"); // -80,10 10,60
        action(shop.window, "Rotate a Quarter to the Left")->trigger();
        QVERIFY(shop.settles() && shop.settles() && shop.settles());
        QCOMPARE(frameOf(shop, 0), str("-60.00,-10.00 -10.00,80.00"));
    }

    // And Undo is then about that turn.
    void undoAfterAMenuAndAWaitingOrder() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.part<QCheckBox>("proportional").setChecked(false);
        numbers.part<QComboBox>("unit").setCurrentIndex(0);
        numbers.enter("angle", "90"); // -20,10 10,60
        numbers.enter("width", "90"); // -80,10 10,60
        action(shop.window, "Rotate a Quarter to the Left")->trigger();
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.settles() && shop.settles() && shop.settles());
        QCOMPARE(frameOf(shop, 0), str("-80.00,10.00 10.00,60.00"));
    }

    // Two that wait, and an arrow key that is held down when the answer comes.
    void heldKeyKeepsTheOrder_data() {
        QTest::addColumn<bool>("isHeld");
        QTest::newRow("no key") << false;
        QTest::newRow("held") << true;
    }
    void heldKeyKeepsTheOrder() {
        QFETCH(const bool, isHeld);
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.part<QCheckBox>("proportional").setChecked(false);
        numbers.part<QComboBox>("unit").setCurrentIndex(0);
        numbers.enter("angle", "90"); // -20,10 10,60
        numbers.enter("width", "90"); // -80,10 10,60
        numbers.enter("angle", "90"); // about (10, 10): -40,-80 10,10
        shop.canvas().setFocus();
        if (isHeld)
            QTest::keyPress(&shop.canvas(), Qt::Key_Right);
        QVERIFY(shop.settles() && shop.settles() && shop.settles());
        if (isHeld)
            QTest::keyRelease(&shop.canvas(), Qt::Key_Right);
        QVERIFY(shop.settles());
        const geom::Bounds box = contoursOf(shop, 0)[0].bounds();
        QCOMPARE(numberText(roundedTo(box.width(), 1000.0)), str("50"));
        QCOMPARE(numberText(roundedTo(box.height(), 1000.0)), str("90"));
    }

    // What was entered before Save is in the file.
    void savesWhatWaits_data() {
        QTest::addColumn<bool>("isWaiting");
        QTest::newRow("done") << false;
        QTest::newRow("waiting") << true;
    }
    void savesWhatWaits() {
        QFETCH(const bool, isWaiting);
        Workshop shop(1);
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("r.hbl")}})), QString());
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.enter("angle", "90");
        numbers.enter("byX", "10");
        if (!isWaiting)
            QVERIFY(shop.settles() && shop.settles());
        action(shop.window, "Save")->trigger();
        QVERIFY(shop.settles() && shop.settles() && shop.settles());
        QVERIFY(numbers.brings("-10.00,10.00 20.00,60.00"));
        QVERIFY2(!shop.window.windowTitle().contains(u'*'), qPrintable(shop.window.windowTitle()));
    }

    // Too far is refused, and the point is back where it was.
    void comesBackFromFarAway_data() {
        QTest::addColumn<QString>("way");
        QTest::addColumn<bool>("isPicked");
        for (const char* way : {"2000000000", "123456789012", "1e17", "1e300", "1.7e308"})
            for (const bool isPicked : {false, true})
                QTest::addRow("%s %d", way, int(isPicked)) << str(way) << isPicked;
    }
    void comesBackFromFarAway() {
        QFETCH(const QString, way);
        QFETCH(const bool, isPicked);
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        if (isPicked) {
            numbers.press("pick");
            shop.click({200, 100});
        }
        const geom::Vec2 before = *shop.canvas().reference();
        numbers.enter("byX", way.toLatin1());
        QVERIFY(shop.settles() && shop.settles());
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 60.00,40.00"));
        // A little is lost with 2e9 and does no harm.
        QVERIFY(shop.canvas().reference());
        QVERIFY(geom::distance(*shop.canvas().reference(), before) < 1e-3);
    }

    // The objects go away while the keyboard is in a number.
    void keyboardWhenNothingIsLeft() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.field("width").setFocus();
        QCOMPARE(run(shop.project(), "arrange.delete", obj({{"objects", str("v1")}})), QString());
        QVERIFY(until([&] { return !numbers.field("toX").isEnabled(); }));
        const QWidget* at = QApplication::focusWidget();
        QVERIFY(!qobject_cast<const QComboBox*>(at) && !qobject_cast<const QAbstractButton*>(at));
    }

    // A line straight up has no width, and the next field may be one of another kind.
    void keyboardWhenAFieldGoes() {
        Workshop shop(1);
        line(shop, {300, 50}, {300, 150});
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.part<QComboBox>("unit").setCurrentIndex(0);
        numbers.field("width").setFocus();
        QVERIFY(shop.settles()); // or the own selection counts, as the later one
        QVERIFY(
            shop.agent->command("selection.set", obj({{"select", "v2"}})).contains(str("value")));
        QVERIFY(until([&] {
            shop.agent->pump();
            return !numbers.field("width").isEnabled();
        }));
        QVERIFY(numbers.field("toX").isEnabled());
        QCOMPARE(QApplication::focusWidget(), &numbers.field("toX"));
    }

    void transformsNothingLocked() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        const QString layer = layerIds(shop)[0];
        for (const char* what : {"locked", "hidden"}) {
            const bool isLock = str(what) == u"locked";
            QCOMPARE(isLock ? run(shop.project(), "layer.lock", obj({{"id", layer}}))
                            : run(shop.project(), "layer.show",
                                  obj({{"id", layer}, {"visible", false}})),
                     QString());
            QVERIFY(until([&] { return !numbers.field("toX").isEnabled(); }));
            QVERIFY(!shop.canvas().reference());
            for (const char* button :
                 {"moveTo", "moveBy", "turn", "resize", "slant", "mirrorSides", "mirrorHeights"})
                QVERIFY2(!numbers.can(button), button);
            action(shop.window, "Undo")->trigger();
            QVERIFY(until([&] { return numbers.field("toX").isEnabled(); }));
            QVERIFY(numbers.isAt({10, 10}));
        }
    }

    // Undone and done again, without waiting for anything.
    void pointAfterUndoAndRedo() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.press("pick");
        shop.click({200, 100});
        const geom::Vec2 at = *shop.canvas().reference();
        numbers.enter("byX", "50");
        numbers.enter("angle", "90");
        numbers.enter("byY", "7"); // and once more by 50
        QVERIFY(shop.settles() && shop.settles() && shop.settles());
        const QString end = frameOf(shop, 0);
        QVERIFY(numbers.isAt(at + geom::Vec2{100, 7}));
        for (int i = 0; i < 3; ++i)
            action(shop.window, "Undo")->trigger();
        QVERIFY(numbers.brings("10.00,10.00 60.00,40.00"));
        QVERIFY(numbers.isAt(at));
        for (int i = 0; i < 3; ++i)
            action(shop.window, "Redo")->trigger();
        QVERIFY(numbers.brings(qPrintable(end)));
        QVERIFY(numbers.isAt(at + geom::Vec2{100, 7}));
        QCOMPARE(shop.messages, QStringList{});
    }

    // Nothing that is no number is sent.
    void refusesNonsense() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        const auto revision = shop.project().view()->revision;
        for (const char* name :
             {"toX", "toY", "byX", "byY", "angle", "width", "height", "slantX", "slantY"})
            for (const char* text :
                 {"-", "e", "1e", "nan", "inf", "1e999", "1,2,3", "0x10", "--1", "1 000", "5mm"}) {
                numbers.field(name).setFocus();
                numbers.field(name).selectAll();
                QTest::keyClicks(&numbers.field(name), str(text));
                QTest::keyClick(&numbers.field(name), Qt::Key_Return);
                if (shop.project().seen() != revision)
                    QFAIL(qPrintable(str(name) + u' ' + str(text)));
            }
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, revision);
        // Either sign, whatever the system uses.
        for (const char* text : {"0,5", "0.5"}) {
            numbers.field("byX").setFocus();
            numbers.field("byX").selectAll();
            QTest::keyClicks(&numbers.field("byX"), str(text));
            numbers.field("byY").clear();
            QTest::keyClick(&numbers.field("byX"), Qt::Key_Return);
            QVERIFY(shop.settles());
        }
        QCOMPARE(frameOf(shop, 0), str("11.00,10.00 61.00,40.00"));
    }

    void numbersOfOtherSheets() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.type("toX", "77");
        QCOMPARE(run(shop.project(), "sheet.add", obj({{"name", str("Two")}})), QString());
        const Lists lists{shop};
        QVERIFY(until([&] { return lists.sheets().size() == 2; }));
        lists.choose("sheets", 1);
        QVERIFY(until([&] { return !numbers.field("toX").isEnabled(); }));
        QVERIFY(!shop.canvas().reference());
        QCOMPARE(numbers.shows("toX"), QString());
        lists.choose("sheets", 0);
        QVERIFY(until([&] { return numbers.field("toX").isEnabled(); }));
        QVERIFY(numbers.isAt({10, 10}));
        // Each project has its own tool.
        shop.window.newProject({100, 100});
        QVERIFY(shows(shop.window, 1));
        QVERIFY(!action(shop.window, "Transform Tool")->isChecked());
        QVERIFY(shop.window.project(0)->tool().kind == Tool::Kind::Transform);
        QVERIFY(shop.window.project(1)->tool() == Tool{});
    }

    // Several, open and closed, about a point beside them, and as many selected as go by the
    // selection and not by their names.
    void transformsVeryMany() {
        Workshop shop(0);
        write("many.dxf", manyLines(20000));
        QCOMPARE(run(shop.project(), "project.import",
                     obj({{"sheet", str("s1")}, {"file", file("many.dxf")}})),
                 QString());
        QVERIFY(until([&] { return shop.project().view()->sheets[0].layers.size() > 1; }));
        action(shop.window, "Select All")->trigger();
        QVERIFY(shop.settles());
        action(shop.window, "Transform Tool")->trigger();
        const Numbers numbers{shop};
        numbers.anchor(Anchor::LowerLeft);
        const geom::Vec2 at = *shop.canvas().reference();
        numbers.enter("byX", "10");
        QVERIFY(numbers.isAt(at + geom::Vec2{10, 0}));
        numbers.enter("angle", "90");
        numbers.enter("byX", "5");
        QVERIFY(shop.settles() && shop.settles() && shop.settles());
        QVERIFY(numbers.isAt(at + geom::Vec2{15, 0}));
        QCOMPARE(shop.messages, QStringList{});
    }

    // ---- What waits for its turn

    // A rectangle of 50 by 30 that is turned, and then made 90 wide once that is done.
    static void turnAndWiden(const Numbers& numbers) {
        numbers.part<QCheckBox>("proportional").setChecked(false);
        numbers.part<QComboBox>("unit").setCurrentIndex(0);
        numbers.enter("angle", "90"); // -20,10 10,60
        numbers.enter("width", "90"); // -80,10 10,60
    }

    void deletesAfterAWaitingOrder() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        turnAndWiden(numbers);
        shop.canvas().setFocus();
        shop.key(Qt::Key_Delete);
        // It is the last one, so this is about it.
        action(shop.window, "Undo")->trigger();
        QVERIFY(numbers.brings("-80.00,10.00 10.00,60.00"));
        turnAndWiden(numbers);
        shop.canvas().setFocus();
        shop.key(Qt::Key_Delete);
        QVERIFY(hasObjects(shop, 0));
        action(shop.window, "Undo")->trigger();
        QVERIFY(hasObjects(shop, 1));
        QVERIFY(shop.settles());
        QCOMPARE(numberText(roundedTo(contoursOf(shop, 0)[0].bounds().width(), 1000.0)), str("90"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // It is what the field shows, but no longer what there is once its turn has come.
    void entersWhatIsStillShown() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.part<QCheckBox>("proportional").setChecked(false);
        numbers.part<QComboBox>("unit").setCurrentIndex(0);
        numbers.enter("angle", "90"); // -20,10 10,60
        numbers.enter("width", "50"); // -40,10 10,60
        QVERIFY(numbers.brings("-40.00,10.00 10.00,60.00"));
        const std::int64_t before = shop.project().view()->revision;
        // Now it is, so there is nothing to do.
        numbers.enter("width", "50");
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, before);
        QCOMPARE(shop.messages, QStringList{});
    }

    // The mouse has it before the picture shows what was entered.
    void dragsAfterAWaitingOrder() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        turnAndWiden(numbers);
        shop.press({10, 25});
        shop.go({60, 25});
        shop.go({110, 25});
        shop.release({110, 25});
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        geom::Bounds box = contoursOf(shop, 0)[0].bounds();
        QVERIFY(std::abs(box.width() - 90) < 1e-6 && std::abs(box.height() - 50) < 1e-6);
        QVERIFY(std::abs(box.min.x - 20) < 2);
        action(shop.window, "Undo")->trigger();
        QVERIFY(numbers.brings("-80.00,10.00 10.00,60.00"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // One in the panel too. If it is taken back while it waits, the panel says so.
    void takesBackAWaitingEditOfThePanel() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        const Lists lists{shop};
        const auto isShown = [&] {
            return lists.list("layers").topLevelItem(0)->checkState(3) == Qt::Checked;
        };
        const bool wasShown = isShown();
        turnAndWiden(numbers);
        lists.list("layers").topLevelItem(0)->setCheckState(3,
                                                            wasShown ? Qt::Unchecked : Qt::Checked);
        QVERIFY(isShown() != wasShown);
        action(shop.window, "Undo")->trigger();
        QCOMPARE(isShown(), wasShown);
        QVERIFY(numbers.brings("-80.00,10.00 10.00,60.00"));
        QCOMPARE(isShown(), wasShown);
        QCOMPARE(shop.messages, QStringList{});
    }

    // An undo behind a save cannot take anything out of the file again.
    void undoAfterAWaitingSave() {
        Workshop shop(1);
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("w.hbl")}})), QString());
        takeTool(shop);
        const Numbers numbers{shop};
        turnAndWiden(numbers);
        action(shop.window, "Save")->trigger();
        action(shop.window, "Undo")->trigger();
        QVERIFY(numbers.brings("-20.00,10.00 10.00,60.00"));
        QVERIFY(shop.window.project(0)->title().endsWith(u'*'));
        turnAndWiden(numbers);
        action(shop.window, "Save")->trigger();
        action(shop.window, "Undo")->trigger();
        action(shop.window, "Redo")->trigger();
        for (int i = 0; i < 4; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(numberText(roundedTo(contoursOf(shop, 0)[0].bounds().width(), 1000.0)), str("90"));
        QCOMPARE(shop.messages, QStringList{});

        MainWindow other(hosts());
        other.show();
        QVERIFY(QFile::copy(file("w.hbl"), file("w2.hbl")));
        other.openProject(file("w2.hbl"));
        QVERIFY(shows(other, 0));
        const auto& saved = *other.project(0)->client().view()->sheets[0].layers[0].drawables[0];
        QVERIFY(std::abs(saved.contours[0].bounds().width() - 90) < 1e-6);
    }

    // What cannot follow is left out and that is said, but a save is none of it.
    void savesAfterARefusal() {
        Workshop shop(1);
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("w.hbl")}})), QString());
        takeTool(shop);
        const Numbers numbers{shop};
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", str("v1")}, {"by", QJsonArray{100, 0}}})));
        turnAndWiden(numbers);
        action(shop.window, "Save")->trigger();
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("110.00,10.00 160.00,40.00"));
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY2(shop.messages[0].endsWith(
                     str("Nothing was turned. What was to follow was left out too.")),
                 qPrintable(shop.messages[0]));
        QCOMPARE(shop.window.project(0)->title(), str("w"));
    }

    // Neither is what follows an undo that was refused.
    void ordersAfterARefusedUndo() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.part<QCheckBox>("proportional").setChecked(false);
        numbers.part<QComboBox>("unit").setCurrentIndex(0);
        numbers.enter("byX", "10");
        QVERIFY(numbers.brings("20.00,10.00 70.00,40.00"));
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", str("v1")}, {"by", QJsonArray{100, 0}}})));
        action(shop.window, "Undo")->trigger();
        numbers.enter("width", "90");
        QVERIFY(numbers.brings("120.00,10.00 170.00,40.00"));
        QCOMPARE(shop.messages,
                 QStringList{str("Someone else changed the project meanwhile. Look at it, then try "
                                 "again. What was to follow was left out too.")});
    }

    // The question comes once everything is done, and what is saved then has it all.
    void closesAfterAWaitingOrder() {
        Workshop shop(1);
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("w.hbl")}})), QString());
        takeTool(shop);
        shop.agent.reset(); // or it would be asked about
        QVERIFY(until([&] { return shop.project().others().empty(); }));
        turnAndWiden(Numbers{shop});
        action(shop.window, "Close Project")->trigger();
        QVERIFY(press(question(shop.window), "Save"));
        QVERIFY(until([&] { return shop.window.projectCount() == 0; }));
        shop.window.openProject(file("w.hbl"));
        QVERIFY(shows(shop.window, 0));
        QCOMPARE(frameOf(shop, 0), str("-80.00,10.00 10.00,60.00"));
    }

    // The click is done before what follows it.
    void savesAWaitingClick_data() {
        QTest::addColumn<bool>("isCorner");
        QTest::newRow("scissors") << false;
        QTest::newRow("corners") << true;
    }
    void savesAWaitingClick() {
        QFETCH(const bool, isCorner);
        Workshop shop(1);
        if (!isCorner) {
            line(shop, {30, 0}, {30, 60});
            line(shop, {50, 0}, {50, 60});
        }
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("w.hbl")}})), QString());
        QVERIFY(shop.settles());
        const auto revision = shop.project().view()->revision;
        if (isCorner) {
            action(shop.window, "Dogbones...")->trigger();
            Below{shop}.number().setText(str("3"));
            shop.click({10, 10});
            shop.click({60, 40});
        } else {
            action(shop.window, "Scissors")->trigger();
            shop.click({40, 10});
            shop.click({30, 50});
        }
        action(shop.window, "Save")->trigger();
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(shop.project().view()->revision, revision + 2);
        QCOMPARE(shop.window.project(0)->title(), str("w"));
        QCOMPARE(shop.messages,
                 isCorner ? QStringList(2, str("Corners changed: 1.")) : QStringList{});
    }

    // The question for what is in the file comes once what waits is done.
    void importsAfterAWaitingClick() {
        Workshop shop(1);
        line(shop, {30, 0}, {30, 60});
        line(shop, {50, 0}, {50, 60});
        write("lines.dxf", manyLines(3));
        const auto revision = shop.project().view()->revision;
        action(shop.window, "Scissors")->trigger();
        shop.click({40, 10});
        shop.click({30, 50});
        Import import(shop, file("lines.dxf"));
        QVERIFY(until([&] {
            shop.agent->pump();
            import.dialog = shop.window.findChild<ImportDialog*>();
            return !import.dialog.isNull();
        }));
        // The second click waits for what the first one makes. It is on its way to the host then,
        // and need not be shown yet.
        QVERIFY(shop.project().view()->revision > revision);
        QVERIFY(until([&] { return shop.project().view()->revision == revision + 2; }));
        QVERIFY(import.isShown());
        import.button().click();
        QVERIFY(until([&] { return shop.project().view()->revision == revision + 3; }));
    }

    // Not before that, however long the host takes, and nothing that was asked for before is lost.
    void importsBehindAWaitingClick() {
        Workshop shop(1);
        line(shop, {30, 0}, {30, 60});
        line(shop, {50, 0}, {50, 60});
        write("lines.dxf", manyLines(3));
        const auto revision = shop.project().view()->revision;
        action(shop.window, "Scissors")->trigger();
        const Process host(pidOf(shop.project().path()));
        QVERIFY(host.hold());
        shop.click({40, 10});
        shop.click({30, 50});
        Import import(shop, file("lines.dxf"));
        QTest::qWait(200);
        const bool isEarly = shop.window.findChild<ImportDialog*>() != nullptr;
        QVERIFY(host.goOn());
        QVERIFY(!isEarly);
        QVERIFY(until([&] {
            shop.agent->pump();
            import.dialog = shop.window.findChild<ImportDialog*>();
            return !import.dialog.isNull();
        }));
        QVERIFY(import.isShown());
        // What is in the file was looked at after the second click was done.
        QCOMPARE(shop.project().seen(), revision + 2);
        QVERIFY(import.isDone());
        QVERIFY(until([&] { return shop.project().view()->revision == revision + 3; }));
        QCOMPARE(shop.selected().size(), 3);
        QCOMPARE(shop.messages, QStringList{str("3 object(s) imported.")});
    }

    // Closing goes ahead of what the host has not got yet, so it waits for all of it.
    void closesAfterWaitingEdits() {
        Workshop shop(2);
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("w.hbl")}})), QString());
        takeTool(shop);
        shop.agent.reset(); // or it would be asked about
        QVERIFY(until([&] { return shop.project().others().empty(); }));
        turnAndWiden(Numbers{shop});
        shop.canvas().setFocus();
        shop.key(Qt::Key_Delete);
        action(shop.window, "Close Project")->trigger();
        QVERIFY(press(question(shop.window), "Save"));
        QVERIFY(until([&] { return shop.window.projectCount() == 0; }));
        shop.window.openProject(file("w.hbl"));
        QVERIFY(shows(shop.window, 0));
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
    }

    // Closing right after an edit asks what closing a moment later would ask.
    void closesRightAfterAnEdit_data() {
        QTest::addColumn<QString>("edit");
        QTest::addColumn<QString>("frame"); // or empty if nothing is left
        for (const char* edit : {"number", "key", "command"})
            QTest::newRow(edit) << str(edit)
                                << (edit == std::string_view("number")
                                        ? str("10.00,10.00 80.00,40.00")
                                        : str("11.00,10.00 61.00,40.00"));
        QTest::newRow("delete") << str("delete") << QString();
    }
    void closesRightAfterAnEdit() {
        QFETCH(const QString, edit);
        QFETCH(const QString, frame);
        Workshop shop(1);
        savedOnce(shop);
        const QString path = shop.project().path();
        const ShapeStrip strip{shop};
        shop.click({10, 25});
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        if (edit == u"number") {
            action(shop.window, "Change Shape")->trigger();
            QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        }
        QVERIFY(shop.settles());
        shop.agent.reset(); // or it would be asked about
        QVERIFY(until([&] { return shop.project().others().empty(); }));
        const Process host(pidOf(path));
        QVERIFY(host.hold());
        if (edit == u"number")
            strip.enter("width", "70");
        else if (edit == u"key")
            shop.key(Qt::Key_Right);
        else if (edit == u"delete")
            action(shop.window, "Delete")->trigger();
        else
            shop.project().command(str("transform.move"),
                                   obj({{"objects", str("v1")}, {"by", QJsonArray{1, 0}}}), {});
        action(shop.window, "Close Project")->trigger();
        QTest::qWait(100);
        QVERIFY(host.goOn());
        QMessageBox* box = question(shop.window);
        QVERIFY(box && box->text().contains(str("Save the changes")));
        QVERIFY(press(box, "Save"));
        QVERIFY(until([&] { return shop.window.projectCount() == 0; }));
        shop.window.openProject(path);
        QVERIFY(shows(shop.window, 0));
        QCOMPARE(objectsIn(shop.project()), std::size_t(frame.isEmpty() ? 0 : 1));
        if (!frame.isEmpty())
            QCOMPARE(frameOf(shop, 0), frame);
    }

    // A save is done before the project closes, and then there is nothing to ask.
    void closesRightAfterASave() {
        Workshop shop(1);
        savedOnce(shop);
        const QString path = shop.project().path();
        shop.agent.reset();
        QVERIFY(until([&] { return shop.project().others().empty(); }));
        const Process host(pidOf(path));
        QVERIFY(host.hold());
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Delete")->trigger();
        action(shop.window, "Save")->trigger();
        action(shop.window, "Close Project")->trigger();
        QVERIFY(host.goOn());
        QVERIFY(until([&] { return shop.window.projectCount() == 0; }));
        shop.window.openProject(path);
        QVERIFY(shows(shop.window, 0));
        QCOMPARE(objectsIn(shop.project()), std::size_t(0));
    }

    // It is asked after a while, and not for ever.
    void closesWhileTheHostIsStuck() {
        Workshop shop(1);
        savedOnce(shop);
        shop.agent.reset();
        QVERIFY(until([&] { return shop.project().others().empty(); }));
        const Process host(pidOf(shop.project().path()));
        QVERIFY(host.hold());
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Delete")->trigger();
        action(shop.window, "Close Project")->trigger();
        QMessageBox* box = question(shop.window);
        QVERIFY(box && box->text().contains(str("not finished yet")));
        // It is finished after all, so the usual question takes its place.
        QVERIFY(host.goOn());
        QVERIFY(until([&] {
            const auto boxes = shop.window.findChildren<QMessageBox*>();
            return boxes.size() == 1 && boxes.front()->text().contains(str("Save the changes"));
        }));
        QVERIFY(press(question(shop.window), "Cancel"));
        QVERIFY(until([&] { return objectsIn(shop.project()) == 0; }));
        QCOMPARE(shop.window.projectCount(), 1);
    }

    // What takes long can be waited for, or left.
    void closesDuringALongCommand_data() {
        QTest::addColumn<QString>("answer");
        QTest::newRow("cancel") << str("Cancel");
        QTest::newRow("close") << str("Close Without Waiting");
    }
    void closesDuringALongCommand() {
        QFETCH(const QString, answer);
        makeFile("a.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0));
        auto& c = const_cast<ProjectClient&>(window.project(0)->client());
        QSignalSpy progress(&c, &ProjectClient::progress);
        c.command(str("test.slow"), obj({{"ms", 3000}}), {});
        QVERIFY(until([&] { return !progress.isEmpty(); }));
        action(window, "Close Project")->trigger();
        QMessageBox* box = question(window);
        QVERIFY(box && box->text().contains(str("not finished yet")));
        QVERIFY(press(box, qPrintable(answer)));
        if (answer == u"Cancel") {
            // It goes on as if nobody had asked.
            QVERIFY(until([&] { return objectsIn(c) == std::size_t(2); }));
            QTest::qWait(100);
            QCOMPARE(window.projectCount(), 1);
            QVERIFY(window.project(0)->isReady() && window.findChildren<QMessageBox*>().isEmpty());
            return;
        }
        QVERIFY(until([&] { return window.projectCount() == 0; }));
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0));
        QCOMPARE(objectsIn(window.project(0)->client()), std::size_t(1));
    }

    // What waits is about the picture that the person saw when asking for it.
    void deletesOnlyWhatWasSeen() {
        Workshop shop(1);
        takeTool(shop);
        turnAndWiden(Numbers{shop});
        shop.canvas().setFocus();
        shop.key(Qt::Key_Delete);
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", str("v1")}, {"by", QJsonArray{100, 0}}})));
        for (int i = 0; i < 4; ++i)
            QVERIFY(shop.settles());
        QVERIFY(hasObjects(shop, 1));
        QVERIFY(!shop.messages.isEmpty());
        QVERIFY2(shop.messages.last().contains(str("Nothing was deleted.")),
                 qPrintable(shop.messages.last()));
    }

    // It would be about something else than the person meant.
    void undoAfterARefusal() {
        Workshop shop(1);
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("w.hbl")}})), QString());
        takeTool(shop);
        const Numbers numbers{shop};
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", str("v1")}, {"by", QJsonArray{100, 0}}})));
        turnAndWiden(numbers);
        action(shop.window, "Save")->trigger();
        action(shop.window, "Undo")->trigger();
        for (int i = 0; i < 4; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("110.00,10.00 160.00,40.00"));
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY(shop.messages[0].endsWith(str("What was to follow was left out too.")));
        // Nothing followed the next one.
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", str("v1")}, {"by", QJsonArray{100, 0}}})));
        numbers.enter("angle", "90");
        for (int i = 0; i < 2; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(shop.messages.size(), 2);
        QVERIFY2(shop.messages[1].endsWith(str("Nothing was turned.")),
                 qPrintable(shop.messages[1]));
    }

    // The click never happened then, so the step from before it can still be had again.
    void redoAfterTakingBackAClick() {
        Workshop shop(0);
        line(shop, {10, 100}, {200, 100});
        line(shop, {80, 50}, {80, 150});
        line(shop, {120, 50}, {120, 150});
        action(shop.window, "Scissors")->trigger();
        const double before = lengthOf(shop);
        cutsWhatItShows(shop, {40, 100}, 70);
        action(shop.window, "Undo")->trigger();
        shop.click({120, 140}); // 50 mm, waits for the undo
        action(shop.window, "Undo")->trigger();
        action(shop.window, "Redo")->trigger();
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(lengthOf(shop), before - 70.0);
        QCOMPARE(shop.messages, QStringList{});
    }

    // Another click takes the place of the one before it, but of nothing else.
    void clickAfterAWaitingEdit() {
        Workshop shop(0);
        line(shop, {10, 100}, {200, 100});
        line(shop, {80, 50}, {80, 150});
        line(shop, {120, 50}, {120, 150});
        action(shop.window, "Scissors")->trigger();
        const double before = lengthOf(shop);
        cutsWhatItShows(shop, {40, 100}, 70);
        action(shop.window, "Undo")->trigger();
        shop.click({120, 140}); // 50 mm, waits for the undo
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Rotate a Quarter to the Left")->trigger();
        shop.click({80, 140}); // nothing is there any more after that
        for (int i = 0; i < 4; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(lengthOf(shop), before - 50.0);
        const geom::Bounds first = contoursOf(shop, 0)[0].bounds();
        QVERIFY(first.height() > 189 && first.width() < 1);
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY(shop.messages[0].contains(str("Nothing was cut.")));
    }

    // The rest of the menu has its turn as well, and Undo is about it then.
    void takesBackWhatFollowsAnOrder_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("order") << str("Bring to Front");
        QTest::newRow("layer above") << str("Move to Layer Above");
        QTest::newRow("a layer") << str("Move to Layer");
    }
    void takesBackWhatFollowsAnOrder() {
        QFETCH(const QString, name);
        Workshop shop(2);
        QCOMPARE(run(shop.project(), "layer.add", obj({{"sheet", "s1"}, {"name", "Top"}})),
                 QString());
        QVERIFY(until([&] { return layerIds(shop).size() == 2; }));
        takeTool(shop);
        turnAndWiden(Numbers{shop});
        if (name == u"Move to Layer") {
            auto* menu = shop.window.findChild<QMenu*>(str("toLayer"));
            QVERIFY(menu);
            emit menu->aboutToShow();
            menu->actions()[0]->trigger();
        } else {
            action(shop.window, qPrintable(name))->trigger();
        }
        action(shop.window, "Undo")->trigger();
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(order(shop.project().view()), (QStringList{str("v1 v2"), {}}));
        QCOMPARE(frameOf(shop, 0), str("-80.00,10.00 10.00,60.00"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // What is drawn too. Taken back while it waits, it can be finished in another way.
    void takesBackAWaitingDrawing() {
        Workshop shop(1);
        takeTool(shop);
        turnAndWiden(Numbers{shop});
        action(shop.window, "Rotate a Quarter to the Left")->trigger();
        action(shop.window, "Line")->trigger(); // gives up the width
        shop.click({200, 200});
        shop.click({230, 230});
        shop.key(Qt::Key_Return);
        QVERIFY(!shop.canvas().drawing()->isBegun());
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.canvas().drawing()->isBegun());
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
        QCOMPARE(frameOf(shop, 0), str("-30.00,20.00 20.00,50.00"));
        QVERIFY(shop.canvas().drawing()->isBegun());
        QCOMPARE(shop.messages,
                 QStringList{str("What was still waiting to be done was left out.")});
    }

    // The copies are only selected if nothing else was while they waited.
    void selectsWhileCopiesWait() {
        Workshop shop(0);
        line(shop, {10, 100}, {200, 100});
        line(shop, {80, 50}, {80, 150});
        line(shop, {120, 50}, {120, 150});
        action(shop.window, "Scissors")->trigger();
        shop.click({40, 100});
        shop.click({120, 140}); // waits
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Duplicate")->trigger();
        action(shop.window, "Select None")->trigger();
        QVERIFY(hasObjects(shop, 6));
        for (int i = 0; i < 2; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(shop.selected(), QStringList{});
    }

    // No other view follows that would bring the old name back.
    void showsTheOldNameAfterARefusal() {
        Workshop shop(1);
        const Lists lists{shop};
        const QStringList before = lists.names("layers");
        lists.list("layers").topLevelItem(0)->setText(0, QString(QChar(0xD800)));
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages.size(), 1);
        QCOMPARE(lists.names("layers"), before);
    }

    void exportsWhatWaits() {
        Workshop shop(1);
        takeTool(shop);
        turnAndWiden(Numbers{shop});
        for (const char* name : {"a.svg", "b.svg"}) {
            action(shop.window, "Export Sheet...")->trigger();
            QVERIFY(chooseFile(shop.window, file(name)));
            QVERIFY(until([&] { return shop.messages.size() == 2; }));
            shop.messages.clear();
            QVERIFY(shop.settles());
        }
        QCOMPARE(frameOf(shop, 0), str("-80.00,10.00 10.00,60.00"));
        QCOMPARE(contentOf("a.svg"), contentOf("b.svg"));
    }

    void savesWhatWaitsUnderAName() {
        Workshop shop(1);
        takeTool(shop);
        turnAndWiden(Numbers{shop});
        action(shop.window, "Save As...")->trigger();
        QVERIFY(chooseFile(shop.window, file("w.hbl")));
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("-80.00,10.00 10.00,60.00"));
        QCOMPARE(shop.window.project(0)->title(), str("w"));
    }

    // It is known at once, whatever waits behind the edit.
    void redoAfterAWaitingEditAndASave() {
        Workshop shop(1);
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("w.hbl")}})), QString());
        takeTool(shop);
        turnAndWiden(Numbers{shop});
        action(shop.window, "Save")->trigger();
        action(shop.window, "Redo")->trigger();
        QCOMPARE(shop.messages, QStringList{str("Nothing to redo.")});
    }

    // The project that is opened again may not have what it was about.
    void nothingWaitsAfterReopening() {
        Workshop shop(1);
        takeTool(shop);
        turnAndWiden(Numbers{shop});
        action(shop.window, "Rotate a Quarter to the Left")->trigger();
        ProjectTab* tab = shop.window.project(0);
        QVERIFY(killHost(tab));
        QVERIFY(press(tab, "Reopen"));
        QVERIFY(until([&] { return shows(shop.window, 0); }));
        shop.agent = join(*ProjectPath::readUntitled(shop.project().path()));
        for (int i = 0; i < 2; ++i)
            QVERIFY(shop.settles());
        // Whether the host still did the first turn is chance.
        const QString frame = frameOf(shop, 0);
        QVERIFY2(frame == u"10.00,10.00 60.00,40.00" || frame == u"-20.00,10.00 10.00,60.00",
                 qPrintable(frame));
        QCOMPARE(shop.messages,
                 QStringList{str("What was still waiting to be done was left out. What you did last "
                                 "may be missing. Look at it when the project is open again.")});
    }

    // An export that is refused takes the Undo behind it along, and that takes the size along.
    void ordersAfterARefusedExport() {
        write("a.svg", "mine");
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.part<QCheckBox>("proportional").setChecked(false);
        numbers.part<QComboBox>("unit").setCurrentIndex(0);
        numbers.enter("byX", "10");
        QVERIFY(numbers.brings("20.00,10.00 70.00,40.00"));
        QVERIFY(shop.settles());
        shop.project().command(
            str("project.export"),
            obj({{"sheet", "s1"}, {"file", file("a.svg")}, {"overwrite", false}}),
            [](const auto&) {});
        action(shop.window, "Undo")->trigger();
        numbers.enter("width", "90");
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("20.00,10.00 70.00,40.00"));
    }

    // What was seen when one of them was asked for counts for that one only.
    void editsWhatIsSeenNow() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        turnAndWiden(numbers);
        action(shop.window, "Rotate a Quarter to the Left")->trigger();
        QVERIFY(numbers.brings("-60.00,-10.00 -10.00,80.00"));
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", str("v1")}, {"by", QJsonArray{100, 0}}})));
        QVERIFY(numbers.brings("40.00,-10.00 90.00,80.00"));
        action(shop.window, "Rotate a Quarter to the Left")->trigger();
        QVERIFY(numbers.brings("20.00,10.00 110.00,60.00"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // The place is the one in the picture, but no longer the one there is.
    void movesBackToWhatIsStillShown() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.enter("byX", "10");
        QVERIFY(numbers.brings("20.00,10.00 70.00,40.00"));
        QVERIFY(shop.settles());
        action(shop.window, "Undo")->trigger();
        numbers.enter("toX", "20");
        for (int i = 0; i < 2; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("20.00,10.00 70.00,40.00"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // It is said why nothing happens.
    void saysThatItIsTooFar() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.type("byX", "1000000000");
        QVERIFY(!numbers.can("moveBy"));
        QVERIFY2(numbers.hint().startsWith(str("That is too far away.")),
                 qPrintable(numbers.hint()));
        numbers.type("byX", "-1000000");
        QVERIFY(numbers.can("moveBy"));
        numbers.type("toY", "-1000000001");
        QVERIFY(!numbers.can("moveTo"));
        QTest::keyClick(&numbers.field("toY"), Qt::Key_Return);
        QCOMPARE(shop.messages, QStringList{}); // the strip says it already
        // The other one is not in the picture yet when this one is entered.
        numbers.type("byX", "600000000");
        QTest::keyClick(&numbers.field("byX"), Qt::Key_Return);
        QTest::keyClick(&numbers.field("byX"), Qt::Key_Return);
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QVERIFY(numbers.brings("600000010.00,10.00 600000060.00,40.00"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // From where it is in the picture it would just fit, but not from where the turn puts it.
    void saysThatItIsTooFarByThen() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.enter("angle", "90"); // -20,10 10,60
        numbers.enter("byX", "-1000000000");
        for (int i = 0; i < 2; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("-20.00,10.00 10.00,60.00"));
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY2(shop.messages[0].startsWith(str("That is too far away.")),
                 qPrintable(shop.messages[0]));
    }

    static void settleAll(Workshop& shop) {
        for (int i = 0; i < 5; ++i)
            QVERIFY(shop.settles());
    }
    Workshop& savedOnce(Workshop& shop) const {
        [&] {
            QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("w.hbl")}})),
                     QString());
        }();
        return shop;
    }

    // The Undo was about the order in front of it, so it goes with that.
    void undoBehindAGivenUpOrder_data() {
        QTest::addColumn<bool>("isLeft");
        QTest::newRow("the tool is left") << true;
        QTest::newRow("something else is selected") << false;
    }
    void undoBehindAGivenUpOrder() {
        QFETCH(const bool, isLeft);
        Workshop shop(2);
        savedOnce(shop);
        takeTool(shop);
        const Numbers numbers{shop};
        turnAndWiden(numbers);
        action(shop.window, "Save")->trigger();
        action(shop.window, "Undo")->trigger();
        if (isLeft) {
            QTest::keyClick(&numbers.field("width"), Qt::Key_Escape);
            QCOMPARE(shop.window.project(0)->tool(), Tool{});
        } else {
            shop.click({110, 25});
            QCOMPARE(shop.selected(), QStringList{str("v2")});
        }
        settleAll(shop);
        QCOMPARE(frameOf(shop, 0), str("-20.00,10.00 10.00,60.00"));
        QCOMPARE(shop.messages, QStringList{str("What was still waiting to be done was left out. "
                                                "What was to follow was left out too.")});
    }

    // One that was asked for before the order is about something else, and stays.
    void undoBeforeAGivenUpOrder() {
        Workshop shop(1);
        savedOnce(shop);
        takeTool(shop);
        const Numbers numbers{shop};
        turnAndWiden(numbers);
        action(shop.window, "Save")->trigger();
        action(shop.window, "Undo")->trigger(); // of the width
        numbers.enter("height", "20");
        // As soon as the width shows, when the Undo has just been sent.
        bool isGivenUp = false;
        connect(&shop.project(), &ProjectClient::viewChanged, &shop.canvas(), [&] {
            if (isGivenUp || frameOf(shop, 0) != str("-80.00,10.00 10.00,60.00"))
                return;
            isGivenUp = true;
            QTest::keyClick(&numbers.field("width"), Qt::Key_Escape);
        });
        settleAll(shop);
        QVERIFY(isGivenUp);
        QCOMPARE(frameOf(shop, 0), str("-20.00,10.00 10.00,60.00"));
        QCOMPARE(shop.messages,
                 QStringList{str("What was still waiting to be done was left out.")});
    }

    void savesWithoutAGivenUpOrder() {
        Workshop shop(2);
        savedOnce(shop);
        takeTool(shop);
        turnAndWiden(Numbers{shop});
        action(shop.window, "Save")->trigger();
        shop.click({110, 25});
        settleAll(shop);
        QCOMPARE(shop.window.project(0)->title(), str("w"));
        QCOMPARE(shop.messages,
                 QStringList{str("What was still waiting to be done was left out.")});
    }

    // The same for a click of the scissors or for a corner.
    void undoBehindAGivenUpClick_data() {
        QTest::addColumn<bool>("isCorner");
        QTest::addColumn<QString>("why");
        QTest::newRow("scissors left") << false << str("left");
        QTest::newRow("scissors, another sheet") << false << str("sheet");
        QTest::newRow("corners left") << true << str("left");
        QTest::newRow("corners, another sheet") << true << str("sheet");
    }
    void undoBehindAGivenUpClick() {
        QFETCH(const bool, isCorner);
        QFETCH(const QString, why);
        Workshop shop(1);
        if (!isCorner) {
            line(shop, {30, 0}, {30, 60});
            line(shop, {50, 0}, {50, 60});
        }
        action(shop.window, "Add Sheet")->trigger();
        QVERIFY(until([&] { return shop.canvas().sheet() != str("s1"); }));
        Lists{shop}.choose("sheets", 0);
        savedOnce(shop);
        QVERIFY(shop.settles());
        const auto revision = shop.project().view()->revision;
        if (isCorner) {
            action(shop.window, "Dogbones...")->trigger();
            Below{shop}.number().setText(str("3"));
            shop.click({10, 10});
            shop.click({60, 40});
        } else {
            action(shop.window, "Scissors")->trigger();
            shop.click({40, 10});
            shop.click({30, 50});
        }
        action(shop.window, "Save")->trigger();
        action(shop.window, "Undo")->trigger();
        if (why == str("sheet"))
            Lists{shop}.choose("sheets", 1);
        else if (isCorner)
            QTest::keyClick(&Below{shop}.number(), Qt::Key_Escape);
        else
            shop.key(Qt::Key_Escape);
        settleAll(shop);
        QCOMPARE(shop.project().view()->revision, revision + 1);
        QString said = str("What was still waiting to be done was left out.");
        if (why == str("sheet"))
            said = str("Another sheet is shown by now. ") +
                   (isCorner ? str("The corner was left as it was.") : str("Nothing was cut."));
        // Of the one before it.
        QCOMPARE(shop.messages.removeAll(str("Corners changed: 1.")), isCorner ? 1 : 0);
        QCOMPARE(shop.messages, QStringList{said + str(" What was to follow was left out too.")});
    }

    // Nor does it take back what was before a click that came to nothing.
    void undoBehindAClickOnWhatHasChanged_data() {
        QTest::addColumn<bool>("isCorner");
        QTest::newRow("scissors") << false;
        QTest::newRow("corners") << true;
    }
    void undoBehindAClickOnWhatHasChanged() {
        QFETCH(const bool, isCorner);
        Workshop shop(0);
        line(shop, {10, 100}, {200, 100});
        if (isCorner)
            rectangleAt(shop, {10, 10}, 50, 30);
        else
            line(shop, {120, 50}, {120, 150});
        QVERIFY(hasObjects(shop, 2));
        savedOnce(shop);
        const QString last = shop.project().view()->sheets[0].layers[0].drawables[1]->id;
        QCOMPARE(run(shop.project(), "transform.move",
                     obj({{"objects", last}, {"by", QJsonArray{isCorner ? 50 : -40, 0}}})),
                 QString());
        QVERIFY(shop.settles());
        const geom::Vec2 at = isCorner ? geom::Vec2{60, 40} : geom::Vec2{50, 100};
        action(shop.window, isCorner ? "Round Corners..." : "Scissors")->trigger();
        if (isCorner)
            Below{shop}.number().setText(str("3"));
        shop.go(at);
        action(shop.window, "Undo")->trigger(); // another corner is there then, or more of the line
        shop.click(at);
        action(shop.window, "Save")->trigger();
        action(shop.window, "Undo")->trigger();
        settleAll(shop);
        QCOMPARE(objectsIn(shop.project()), std::size_t(2));
        QCOMPARE(lengthOf(shop), isCorner ? 190.0 + 160.0 : 190.0 + 100.0);
        QCOMPARE(shop.messages, QStringList{str("What was clicked has changed meanwhile. ") +
                                            (isCorner ? str("The corner was left as it was.")
                                                      : str("Nothing was cut.")) +
                                            str(" What was to follow was left out too.")});
    }

    // A click without a number is refused at once and never waits, so what follows is about the
    // corner before it, as when nothing waits.
    void undoAfterACornerWithoutANumber() {
        Workshop shop(1);
        const double whole = lengthOf(shop);
        savedOnce(shop);
        action(shop.window, "Round Corners...")->trigger();
        Below{shop}.number().setText(str("3"));
        const auto revision = shop.project().view()->revision;
        shop.click({10, 10});
        Below{shop}.number().setText(str("x"));
        shop.click({60, 40});
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY2(shop.messages[0].startsWith(str("This needs a number above 0.")),
                 qPrintable(shop.messages[0]));
        shop.messages.clear();
        action(shop.window, "Save")->trigger();
        action(shop.window, "Undo")->trigger();
        settleAll(shop);
        QCOMPARE(shop.project().view()->revision, revision + 2);
        QCOMPARE(lengthOf(shop), whole);
        QCOMPARE(shop.messages, QStringList{str("Corners changed: 1.")});
    }

    // An order that is too far by then is like one that is refused.
    void undoBehindATooFarOrder() {
        Workshop shop(1);
        savedOnce(shop);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.part<QCheckBox>("proportional").setChecked(false);
        numbers.enter("byX", "999999000");
        QVERIFY(shop.settles());
        numbers.enter("angle", "180");
        numbers.enter("byX", "500");
        numbers.enter("byX", "900");
        action(shop.window, "Save")->trigger();
        action(shop.window, "Undo")->trigger();
        numbers.enter("byX", "-900"); // about where it would have been
        settleAll(shop);
        QCOMPARE(frameOf(shop, 0), str("999999460.00,-20.00 999999510.00,10.00"));
        QCOMPARE(shop.messages,
                 QStringList{str("That is too far away. Coordinates reach to 1000000000 mm. What "
                                 "was to follow was left out too.")});
    }

    // An undo of what was deleted, behind an order that had nothing to do.
    void undoOfADeleteBehindAnOrderForNothing_data() {
        QTest::addColumn<QString>("width");
        QTest::addColumn<int>("undos");
        QTest::addColumn<QString>("frame");
        QTest::addColumn<QStringList>("said");
        const QString turned = str("-20.00,10.00 10.00,60.00");
        const QString leftOut = str("Nothing was changed. What was to follow was left out too.");
        QTest::newRow("nothing to do") << str("30") << 1 << turned << QStringList();
        QTest::newRow("something to do")
            << str("90") << 1 << str("-80.00,10.00 10.00,60.00") << QStringList();
        // The second one is about the order.
        QTest::newRow("nothing, twice") << str("30") << 2 << turned << QStringList{leftOut};
        QTest::newRow("something, twice") << str("90") << 2 << turned << QStringList();
    }
    void undoOfADeleteBehindAnOrderForNothing() {
        QFETCH(const QString, width);
        QFETCH(const int, undos);
        QFETCH(const QString, frame);
        QFETCH(const QStringList, said);
        Workshop shop(1);
        savedOnce(shop);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.part<QCheckBox>("proportional").setChecked(false);
        numbers.part<QComboBox>("unit").setCurrentIndex(0);
        numbers.enter("angle", "90");
        numbers.enter("width", qPrintable(width));
        shop.canvas().setFocus();
        shop.key(Qt::Key_Delete);
        action(shop.window, "Save")->trigger();
        for (int i = 0; i < undos; ++i)
            action(shop.window, "Undo")->trigger();
        settleAll(shop);
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
        QCOMPARE(frameOf(shop, 0), frame);
        QCOMPARE(shop.messages, said);
    }
    // And a redo of it is about the deleting too.
    void redoOfADeleteBehindAnOrderForNothing() {
        Workshop shop(1);
        savedOnce(shop);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.part<QCheckBox>("proportional").setChecked(false);
        numbers.part<QComboBox>("unit").setCurrentIndex(0);
        numbers.enter("angle", "90");
        numbers.enter("width", "30");
        shop.canvas().setFocus();
        shop.key(Qt::Key_Delete);
        action(shop.window, "Save")->trigger();
        action(shop.window, "Undo")->trigger();
        action(shop.window, "Redo")->trigger();
        settleAll(shop);
        QCOMPARE(objectsIn(shop.project()), std::size_t(0));
        QCOMPARE(shop.messages, QStringList());
    }

    // A new step takes away what there was to redo, also while all of them wait.
    void redoBehindAnUndoAndANewDelete() {
        Workshop shop(1);
        savedOnce(shop);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.part<QCheckBox>("proportional").setChecked(false);
        numbers.part<QComboBox>("unit").setCurrentIndex(0);
        numbers.enter("angle", "90");
        numbers.enter("width", "30");
        for (int i = 0; i < 2; ++i) {
            action(shop.window, "Delete")->trigger();
            action(shop.window, "Save")->trigger();
            action(shop.window, "Undo")->trigger();
        }
        action(shop.window, "Redo")->trigger();
        // For the first delete, which the second one has taken away.
        action(shop.window, "Redo")->trigger();
        settleAll(shop);
        QCOMPARE(objectsIn(shop.project()), std::size_t(0));
        QCOMPARE(shop.messages, QStringList{str("Nothing was changed. What was to follow was left "
                                                "out too.")});
    }

    // A redo that finds nothing leaves everything as it is, so what was asked for behind it goes
    // on.
    void orderBehindARedoOfNothing() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        action(shop.window, "Redo")->trigger();
        numbers.enter("byX", "100");
        numbers.enter("byX", "20");
        settleAll(shop);
        QCOMPARE(frameOf(shop, 0), str("130.00,10.00 180.00,40.00"));
        QCOMPARE(shop.messages, QStringList{str("Nothing to redo.")});
    }

    // It has that width since the turn, so there is nothing to take back.
    void undoBehindAnOrderForNothing() {
        Workshop shop(1);
        savedOnce(shop);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.part<QCheckBox>("proportional").setChecked(false);
        numbers.part<QComboBox>("unit").setCurrentIndex(0);
        numbers.enter("angle", "90");
        numbers.enter("width", "30");
        action(shop.window, "Save")->trigger();
        action(shop.window, "Undo")->trigger();
        settleAll(shop);
        QCOMPARE(frameOf(shop, 0), str("-20.00,10.00 10.00,60.00"));
        QCOMPARE(shop.messages, QStringList{str("Nothing was changed. What was to follow was left "
                                                "out too.")});
    }

    // Return twice is one order, so one Undo takes it back.
    void returnTwiceThenUndo() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        turnAndWiden(numbers);
        QTest::keyClick(&numbers.field("width"), Qt::Key_Return);
        action(shop.window, "Undo")->trigger();
        settleAll(shop);
        QCOMPARE(frameOf(shop, 0), str("-20.00,10.00 10.00,60.00"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // Undo waits with what the person had seen when they asked for it, however long that takes.
    void undoOfWhatWasNotSeen() {
        Workshop shop(1);
        savedOnce(shop);
        takeTool(shop);
        turnAndWiden(Numbers{shop});
        action(shop.window, "Save")->trigger();
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.isDoneUnseen("sheet.add", obj({{"name", str("Two")}})));
        settleAll(shop);
        QCOMPARE(frameOf(shop, 0), str("-80.00,10.00 10.00,60.00"));
        QCOMPARE(shop.project().view()->sheets.size(), std::size_t(2));
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY2(shop.messages[0].startsWith(str("Someone else changed the project meanwhile.")),
                 qPrintable(shop.messages[0]));
    }

    // Very many are named by selecting them. The person does not see that, and it does not count.
    QStringList allOfVeryMany(Workshop& shop) const {
        [&] {
            write("many.dxf", manyLines(2000));
            QCOMPARE(run(shop.project(), "project.import",
                         obj({{"sheet", str("s1")}, {"file", file("many.dxf")}})),
                     QString());
            QVERIFY(until([&] { return shop.project().view()->sheets[0].layers.size() > 1; }));
            QVERIFY(shop.settles());
            action(shop.window, "Select All")->trigger();
            QVERIFY(shop.settles());
        }();
        return shop.selected();
    }
    void selectionWhileVeryManyWait_data() {
        QTest::addColumn<bool>("isRemoval");
        QTest::newRow("turned") << false;
        QTest::newRow("deleted") << true;
    }
    void selectionWhileVeryManyWait() {
        QFETCH(const bool, isRemoval);
        Workshop shop(0);
        const QStringList all = allOfVeryMany(shop);
        QCOMPARE(all.size(), 2000);
        const QString other = all.front();
        IdSet most(all.begin(), all.end());
        most.remove(other);
        shop.canvas().selectOnly(most);
        action(shop.window, "Transform Tool")->trigger();
        const Numbers numbers{shop};
        numbers.enter("angle", "90");
        numbers.enter("angle", "90");
        // Behind the second turn, which waits.
        if (isRemoval) {
            shop.canvas().setFocus();
            shop.key(Qt::Key_Delete);
        } else {
            action(shop.window, "Rotate a Quarter to the Left")->trigger();
        }
        shop.canvas().selectOnly(IdSet{other});
        settleAll(shop);
        QCOMPARE(shop.selected(), QStringList{other});
        QCOMPARE(shop.known(), QStringList{other});
        QCOMPARE(objectsIn(shop.project()), std::size_t(isRemoval ? 1 : 2000));
        shop.canvas().setFocus();
        shop.key(Qt::Key_Delete);
        settleAll(shop);
        QCOMPARE(objectsIn(shop.project()), std::size_t(isRemoval ? 0 : 1999));
    }

    // An order for what was selected since is carried out behind that.
    void orderBehindVeryManyThatWait() {
        Workshop shop(0);
        const QStringList all = allOfVeryMany(shop);
        action(shop.window, "Transform Tool")->trigger();
        const Numbers numbers{shop};
        numbers.enter("angle", "90");
        numbers.enter("angle", "90");
        action(shop.window, "Rotate a Quarter to the Left")->trigger();
        const auto before = shop.project().view()->revision;
        shop.canvas().selectOnly(IdSet{all.front()}); // gives up the second one
        numbers.enter("byX", "7");
        settleAll(shop);
        QCOMPARE(shop.project().view()->revision, before + 3);
        QCOMPARE(shop.messages,
                 QStringList{str("What was still waiting to be done was left out.")});
    }

    // Of a width that was asked for already and a height that was typed since, the height counts.
    void ticksProportionsBetweenTwoOrders() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        turnAndWiden(numbers);
        numbers.type("height", "25");
        numbers.part<QCheckBox>("proportional").setChecked(true);
        QCOMPARE(numbers.shows("height"), str("25"));
        QVERIFY(numbers.shows("width") != str("90")); // as it no longer counts
        QTest::keyClick(&numbers.field("height"), Qt::Key_Return);
        settleAll(shop);
        QCOMPARE(frameOf(shop, 0), str("-35.00,10.00 10.00,35.00"));
    }

    void sizesNoFurtherThanAllowed() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.part<QCheckBox>("proportional").setChecked(false);
        numbers.part<QComboBox>("unit").setCurrentIndex(0);
        numbers.type("width", "1000000000"); // from 10 on
        QVERIFY(!numbers.can("resize"));
        QCOMPARE(numbers.hint(), str("That is too far away. Coordinates reach to 1000000000 mm."));
        QTest::keyClick(&numbers.field("width"), Qt::Key_Return);
        settleAll(shop);
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 60.00,40.00"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // What is refused takes the Undo and the order behind it along.
    void saysWhatWasDropped() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.part<QCheckBox>("proportional").setChecked(false);
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", str("v1")}, {"by", QJsonArray{100, 0}}})));
        numbers.enter("angle", "90"); // refused
        action(shop.window, "Undo")->trigger();
        numbers.enter("width", "90");
        settleAll(shop);
        QCOMPARE(frameOf(shop, 0), str("110.00,10.00 160.00,40.00"));
        QVERIFY(!shop.messages.isEmpty());
        QVERIFY2(shop.messages.last().endsWith(str("left out too.")),
                 qPrintable(shop.messages.last()));
    }

    void closesTwiceWhileWaiting() {
        Workshop shop(1);
        savedOnce(shop);
        takeTool(shop);
        shop.agent.reset();
        QVERIFY(until([&] { return shop.project().others().empty(); }));
        turnAndWiden(Numbers{shop});
        action(shop.window, "Close Project")->trigger();
        action(shop.window, "Close Project")->trigger();
        action(shop.window, "Undo")->trigger();
        QVERIFY(press(question(shop.window), "Cancel"));
        QTest::qWait(300);
        QCOMPARE(shop.window.projectCount(), 1);
        action(shop.window, "Close Project")->trigger();
        QVERIFY(press(question(shop.window), "Don't Save"));
        QVERIFY(until([&] { return shop.window.projectCount() == 0; }));
    }

    void hostEndsWhileAllWaits() {
        Workshop shop(1);
        savedOnce(shop);
        takeTool(shop);
        ProjectTab* tab = shop.window.project(0);
        turnAndWiden(Numbers{shop});
        action(shop.window, "Save")->trigger();
        action(shop.window, "Undo")->trigger();
        action(shop.window, "Close Project")->trigger();
        QVERIFY(killHost(tab));
        QVERIFY(press(tab, "Reopen"));
        QVERIFY(shows(shop.window, 0));
        QTest::qWait(300);
        QCOMPARE(shop.window.projectCount(), 1);
        action(shop.window, "Close Project")->trigger();
        // Whether there is something to save is chance, as the host may have done the size.
        QVERIFY(until([&] {
            press(shop.window.findChild<QMessageBox*>(), "Don't Save");
            return shop.window.projectCount() == 0;
        }));
    }

    // The group is selected, also if something was selected along that is locked by then.
    void groupsWithALockedOne_data() {
        QTest::addColumn<int>("count");
        QTest::newRow("few") << 100;
        QTest::newRow("very many") << 2000;
    }
    void groupsWithALockedOne() {
        QFETCH(const int, count);
        Workshop shop(1);
        write("many.dxf", manyLines(count));
        QCOMPARE(run(shop.project(), "project.import",
                     obj({{"sheet", str("s1")}, {"file", file("many.dxf")}})),
                 QString());
        QVERIFY(until([&] { return shop.project().view()->sheets[0].layers.size() > 1; }));
        QVERIFY(shop.settles());
        action(shop.window, "Select All")->trigger();
        QVERIFY(shop.settles());
        QCOMPARE(shop.selected().size(), count + 1);
        QCOMPARE(run(shop.project(), "layer.lock", obj({{"id", "l1"}})), QString());
        settleAll(shop);
        QCOMPARE(shop.selected().size(), count + 1);
        action(shop.window, "Group")->trigger();
        settleAll(shop);
        QCOMPARE(objectsIn(shop.project()), std::size_t(2));
        QCOMPARE(shop.selected().size(), 1);
        QVERIFY(shop.selected() != QStringList{str("v1")});
        QCOMPARE(shop.known(), shop.selected());
    }

    // Two that name very many each, with another selection each time.
    void twoOfVeryManyWait() {
        Workshop shop(0);
        const QStringList all = allOfVeryMany(shop);
        action(shop.window, "Transform Tool")->trigger();
        const Numbers numbers{shop};
        const IdSet first(all.begin(), all.begin() + 1500);
        const IdSet second(all.begin() + 500, all.end());
        shop.canvas().selectOnly(first);
        numbers.enter("angle", "90");
        numbers.enter("angle", "90");
        action(shop.window, "Rotate a Quarter to the Left")->trigger();
        shop.canvas().selectOnly(second);
        shop.canvas().setFocus();
        shop.key(Qt::Key_Delete);
        shop.canvas().selectOnly(IdSet{all.front(), all.back()});
        settleAll(shop);
        QCOMPARE(objectsIn(shop.project()), std::size_t(500));
        QCOMPARE(shop.selected(), QStringList{all.front()});
        QCOMPARE(shop.known(), QStringList{all.front()});
        action(shop.window, "Undo")->trigger();
        settleAll(shop);
        QCOMPARE(objectsIn(shop.project()), std::size_t(2000));
        QCOMPARE(shop.selected(), QStringList{all.front()});
    }

    // Whatever is done, it comes out the same if nobody waits for the host in between.
    void sameWithoutWaiting_data() {
        QTest::addColumn<int>("seed");
        for (int seed = 0; seed < 4; ++seed)
            QTest::addRow("%d", seed) << seed;
    }
    void sameWithoutWaiting() {
        QFETCH(const int, seed);
        QStringList ends;
        QStringList done;
        for (const bool isWaiting : {false, true}) {
            unsigned state = 7919U * static_cast<unsigned>(seed) + 13U;
            const auto next = [&state](unsigned n) {
                state = state * 1103515245U + 12345U;
                return static_cast<int>((state >> 16U) % n);
            };
            done.clear();
            Workshop shop(3);
            const QString path = file(qPrintable(str("r%1.hbl").arg(isWaiting)));
            QCOMPARE(
                run(shop.project(), "project.save-as", obj({{"path", path}, {"overwrite", true}})),
                QString());
            shop.canvas().selectOnly({str("v1")});
            action(shop.window, "Transform Tool")->trigger();
            const Numbers numbers{shop};
            numbers.part<QCheckBox>("proportional").setChecked(false);
            numbers.part<QComboBox>("unit").setCurrentIndex(0);
            int undone = 0;
            for (int i = 0; i < 9; ++i) {
                int what = next(9);
                // Refused, it takes along what follows. That is another matter.
                if (what == 6 && undone == 0)
                    what = 2;
                undone = what > 6 ? undone + 1 : what == 6 ? undone - 1 : what == 4 ? undone : 0;
                const int size = 20 + next(50) + i;
                done << str("%1/%2").arg(what).arg(size);
                switch (what) {
                case 0:
                    numbers.enter("angle", "90");
                    break;
                case 1:
                    numbers.enter("width", qPrintable(QString::number(size)));
                    break;
                case 2:
                    numbers.enter("byX", qPrintable(QString::number(size)));
                    break;
                case 3:
                    action(shop.window, "Rotate a Quarter to the Left")->trigger();
                    break;
                case 4:
                    action(shop.window, "Save")->trigger();
                    break;
                case 5:
                    numbers.enter("toY", qPrintable(QString::number(size)));
                    break;
                case 6:
                    action(shop.window, "Redo")->trigger();
                    break;
                default:
                    action(shop.window, "Undo")->trigger();
                    break;
                }
                if (!isWaiting)
                    settleAll(shop);
            }
            settleAll(shop);
            QTest::qWait(300); // many orders one after the other may need more than that
            settleAll(shop);
            QStringList end;
            for (std::size_t i = 0; i < objectsIn(shop.project()); ++i)
                end << frameOf(shop, i);
            // Back again, step by step, so the steps are the same as well.
            for (int i = 0; i < 3; ++i) {
                action(shop.window, "Undo")->trigger();
                settleAll(shop);
                for (std::size_t j = 0; j < objectsIn(shop.project()); ++j)
                    end << frameOf(shop, j);
            }
            ends << end.join(u';') + str(" selected ") + shop.selected().join(u',');
        }
        QVERIFY2(ends[1] == ends[0], qPrintable((done + ends).join(u' ')));
    }

    // The same with steps of the panel in between.
    void historyBehindOwnSteps_data() {
        QTest::addColumn<int>("undos");
        for (int u = 0; u < 5; ++u)
            QTest::addRow("%d", u) << u;
    }
    void historyBehindOwnSteps() {
        QFETCH(const int, undos);
        QStringList ends;
        for (const bool isWaiting : {false, true}) {
            Workshop shop(1);
            const QString path = file(qPrintable(str("h%1.hbl").arg(isWaiting)));
            QCOMPARE(
                run(shop.project(), "project.save-as", obj({{"path", path}, {"overwrite", true}})),
                QString());
            takeTool(shop);
            const Numbers numbers{shop};
            const Lists lists{shop};
            turnAndWiden(numbers);
            lists.list("layers").topLevelItem(0)->setCheckState(4, Qt::Checked);
            action(shop.window, "Add Sheet")->trigger();
            action(shop.window, "Save")->trigger();
            if (!isWaiting)
                settleAll(shop);
            for (int i = 0; i < undos; ++i)
                action(shop.window, "Undo")->trigger();
            if (undos > 0)
                action(shop.window, "Redo")->trigger();
            settleAll(shop);
            const auto& view = *shop.project().view();
            ends << str("%1 %2 %3")
                        .arg(frameOf(shop, 0))
                        .arg(view.sheets.size())
                        .arg(view.sheets[0].layers[0].locked);
        }
        QCOMPARE(ends[1], ends[0]);
    }

    // What another program did meanwhile is not taken back.
    void undoOfAnotherProgramsStepBehindAGivenUpOrder() {
        Workshop shop(0);
        (void)allOfVeryMany(shop);
        savedOnce(shop);
        action(shop.window, "Transform Tool")->trigger();
        const Numbers numbers{shop};
        numbers.enter("angle", "90");
        numbers.enter("byX", "5");
        action(shop.window, "Save")->trigger();
        action(shop.window, "Undo")->trigger();
        QTest::qWait(5);
        QVERIFY(shop.isDoneUnseen("sheet.add", obj({{"name", str("Two")}})));
        settleAll(shop);
        QCOMPARE(shop.project().view()->sheets.size(), std::size_t(2));
    }

    // Return again in a field that was already asked for makes no other step.
    void returnAgainInOtherFields() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.enter("angle", "90"); // -20,10 10,60
        numbers.type("toX", "100");
        numbers.enter("toY", "50");
        QTest::keyClick(&numbers.field("toX"), Qt::Key_Return);
        action(shop.window, "Undo")->trigger();
        settleAll(shop);
        QCOMPARE(frameOf(shop, 0), str("-20.00,10.00 10.00,60.00"));
        numbers.enter("toX", "100");
        QVERIFY(shop.settles());
        QTest::keyClick(&numbers.field("toX"), Qt::Key_Return); // it is there
        settleAll(shop);
        QCOMPARE(frameOf(shop, 0), str("70.00,10.00 100.00,60.00"));
        action(shop.window, "Undo")->trigger();
        settleAll(shop);
        QCOMPARE(frameOf(shop, 0), str("-20.00,10.00 10.00,60.00"));
    }

    // Nothing stays marked once the piece is gone, wherever the pointer went meanwhile.
    void marksNothingThatIsGone_data() {
        QTest::addColumn<bool>("isLeft");
        QTest::addColumn<bool>("isOtherSheet");
        QTest::newRow("the pointer leaves") << true << false;
        QTest::newRow("another sheet") << false << true;
        QTest::newRow("both") << true << true;
    }
    void marksNothingThatIsGone() {
        QFETCH(const bool, isLeft);
        QFETCH(const bool, isOtherSheet);
        Workshop shop(1);
        line(shop, {30, 0}, {30, 60});
        line(shop, {50, 0}, {50, 60});
        action(shop.window, "Add Sheet")->trigger();
        QVERIFY(until([&] { return shop.canvas().sheet() != str("s1"); }));
        Lists{shop}.choose("sheets", 0);
        action(shop.window, "Scissors")->trigger();
        QVERIFY(shop.settles());
        shop.click({40, 10});
        QVERIFY(shop.canvas().piece());
        if (isLeft) {
            QEvent leave(QEvent::Leave);
            QApplication::sendEvent(&shop.canvas(), &leave);
        }
        if (isOtherSheet) {
            Lists{shop}.choose("sheets", 1);
            QVERIFY(shop.canvas().sheet() != str("s1"));
            QVERIFY(!shop.canvas().piece());
        }
        QVERIFY(shop.settles());
        QCOMPARE(contoursOf(shop, 0)[0].length(), 140.0);
        QVERIFY(!shop.canvas().piece());
    }

    // The window's own changes are on their way too, not only its cuts. What is under the mouse
    // is marked as it was before the undo.
    void cutsAfterAnUndo() {
        Workshop shop(0);
        line(shop, {10, 100}, {200, 100});
        line(shop, {80, 50}, {80, 150});
        line(shop, {120, 50}, {120, 150});
        action(shop.window, "Scissors")->trigger();
        cutsWhatItShows(shop, {100, 100}, 40);
        shop.go({40, 100});
        QVERIFY(shop.canvas().piece());
        QCOMPARE(shop.canvas().piece()->length(), 70.0);
        action(shop.window, "Undo")->trigger();
        shop.click({40, 100});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles()); // a click that waited is sent only now
        QCOMPARE(shop.messages, QStringList{});
        QCOMPARE(lengthOf(shop), 390.0 - 70.0);
    }

    // What it was cut by is not seen by the host any more, and the window does not know yet.
    void cutterIsHidden() {
        Workshop shop(0);
        line(shop, {10, 100}, {200, 100});
        line(shop, {80, 50}, {80, 150});
        line(shop, {120, 50}, {120, 150});
        QCOMPARE(run(shop.project(), "layer.add", obj({{"sheet", "s1"}, {"name", "Upper"}})),
                 QString());
        QVERIFY(shop.settles());
        const QString upper = layerIds(shop)[1];
        QCOMPARE(run(shop.project(), "layer.move-objects", obj({{"objects", "v3"}, {"to", upper}})),
                 QString());
        QVERIFY(shop.settles());
        action(shop.window, "Scissors")->trigger();
        shop.go({100, 100});
        QVERIFY(shop.canvas().piece());
        QCOMPARE(shop.canvas().piece()->length(), 40.0);
        QVERIFY(shop.isDoneUnseen("layer.show", obj({{"id", upper}, {"visible", false}})));
        shop.click({100, 100});
        QVERIFY(shop.settles());
        QCOMPARE(lengthOf(shop), 390.0); // not 120 of it, where 40 were marked
        QCOMPARE(shop.messages.size(), 1);
    }

    // A line in front of the one that is marked, which could not be cut before.
    void coverIsUnlocked() {
        Workshop shop(0);
        line(shop, {10, 100}, {200, 100});
        line(shop, {80, 50}, {80, 150});
        QCOMPARE(run(shop.project(), "layer.add", obj({{"sheet", "s1"}, {"name", "Upper"}})),
                 QString());
        QVERIFY(shop.settles());
        const QString upper = layerIds(shop)[1];
        QCOMPARE(
            run(shop.project(), "draw.line",
                obj({{"on", upper}, {"from", QJsonArray{70, 100}}, {"to", QJsonArray{150, 100}}})),
            QString());
        QCOMPARE(run(shop.project(), "layer.lock", obj({{"id", upper}})), QString());
        QVERIFY(shop.settles());
        action(shop.window, "Scissors")->trigger();
        shop.go({120, 100});
        QVERIFY(shop.canvas().piece());
        const double before = lengthOf(shop);
        QVERIFY(shop.isDoneUnseen("layer.lock", obj({{"id", upper}, {"locked", false}})));
        shop.click({120, 100});
        QVERIFY(shop.settles());
        QCOMPARE(lengthOf(shop), before);
        QCOMPARE(shop.messages, QStringList{str("Another program changed this meanwhile: the layer "
                                                "Upper. Nothing was cut.")});
    }

    // A click that waits for the window's own changes cuts what was there to see, or nothing.
    void cutsAfterOwnChanges() {
        Workshop shop(0);
        line(shop, {10, 100}, {200, 100});
        line(shop, {120, 50}, {120, 150});
        QCOMPARE(run(shop.project(), "layer.add", obj({{"sheet", "s1"}, {"name", "Upper"}})),
                 QString());
        QVERIFY(shop.settles());
        const QString upper = layerIds(shop)[1];
        QCOMPARE(
            run(shop.project(), "draw.line",
                obj({{"on", upper}, {"from", QJsonArray{80, 50}}, {"to", QJsonArray{80, 150}}})),
            QString());
        QVERIFY(shop.settles());
        action(shop.window, "Scissors")->trigger();
        const double before = lengthOf(shop);
        const QStringList changed{str("What was clicked has changed meanwhile. Nothing was cut.")};

        // Without the line on the hidden layer 110 mm would go.
        shop.go({100, 100});
        QCOMPARE(shop.canvas().piece()->length(), 40.0);
        const auto show = [&](Qt::CheckState state) {
            Lists{shop}.list("layers").topLevelItem(0)->setCheckState(3, state);
        };
        show(Qt::Unchecked);
        shop.click({100, 100});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(lengthOf(shop), before);
        QCOMPARE(std::exchange(shop.messages, {}), changed);
        QCOMPARE(shop.canvas().piece()->length(), 110.0); // for the next click

        // It does not matter to this one.
        show(Qt::Checked);
        shop.click({120, 60});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{});
        QCOMPARE(lengthOf(shop), before - 50.0);

        // Where nothing was to see at the click, nothing goes. The undo brings the line back.
        action(shop.window, "Undo")->trigger();
        shop.click({120, 60});
        QCOMPARE(std::exchange(shop.messages, {}), QStringList{str("There is no outline here.")});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(lengthOf(shop), before);

        // One that is drawn is on its way too. Its ends go to whole pixels.
        action(shop.window, "Line")->trigger();
        shop.click({30, 50});
        shop.click({30, 150});
        shop.key(Qt::Key_Return);
        action(shop.window, "Scissors")->trigger();
        shop.click({20, 100}); // 70 mm to see, and 20 with the new line
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, changed);
        QVERIFY(std::abs(lengthOf(shop) - (before + 100.0)) < 2.0);
    }

    void cutsAfterARedo() {
        Workshop shop(0);
        line(shop, {10, 100}, {200, 100});
        line(shop, {80, 50}, {80, 150});
        line(shop, {120, 50}, {120, 150});
        action(shop.window, "Scissors")->trigger();
        cutsWhatItShows(shop, {100, 100}, 40);
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.settles());
        // The same piece as before, but now it is a whole object.
        shop.go({40, 100});
        QCOMPARE(shop.canvas().piece()->length(), 70.0);
        action(shop.window, "Redo")->trigger();
        shop.click({40, 100});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{});
        QCOMPARE(lengthOf(shop), 390.0 - 40.0 - 70.0);

        // Nothing comes of this one, so there is no new picture to wait for.
        action(shop.window, "Redo")->trigger();
        shop.click({160, 100});
        QCOMPARE(lengthOf(shop), 280.0);
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{str("Nothing to redo.")});
        QCOMPARE(lengthOf(shop), 280.0 - 80.0);
    }

    // One beside everything takes nothing back from those that wait.
    void clickBesideWhileOneWaits() {
        Workshop shop(0);
        line(shop, {10, 100}, {200, 100});
        line(shop, {80, 50}, {80, 150});
        action(shop.window, "Scissors")->trigger();
        shop.click({40, 100});
        shop.click({80, 60});
        shop.click({300, 300});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{str("There is no outline here.")});
        QCOMPARE(lengthOf(shop), 290.0 - 70.0 - 50.0);
    }

    // All but 10 mm of a rectangle was marked. Without one of the lines all of it would go.
    void cutsNothingLongerInTheSamePlace() {
        Workshop shop(1);
        line(shop, {55, 20}, {80, 20});
        QCOMPARE(run(shop.project(), "layer.add", obj({{"sheet", "s1"}, {"name", "Upper"}})),
                 QString());
        QVERIFY(shop.settles());
        QCOMPARE(run(shop.project(), "draw.line",
                     obj({{"on", layerIds(shop)[1]},
                          {"from", QJsonArray{55, 30}},
                          {"to", QJsonArray{80, 30}}})),
                 QString());
        QVERIFY(shop.settles());
        action(shop.window, "Scissors")->trigger();
        const double before = lengthOf(shop);
        shop.go({10, 25});
        QCOMPARE(shop.canvas().piece()->length(), 150.0);
        Lists{shop}.list("layers").topLevelItem(0)->setCheckState(3, Qt::Unchecked);
        shop.click({10, 25});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages,
                 QStringList{str("What was clicked has changed meanwhile. Nothing was cut.")});
        QCOMPARE(lengthOf(shop), before);
    }

    // The save is refused, and the undo that waits behind it is given up with that. The click
    // waits for the undo. It is carried out then, or the window says that it is not. It must not
    // come later, together with the next one.
    void clickAfterARefusedSave() {
        Workshop shop(0);
        line(shop, {10, 100}, {200, 100});
        line(shop, {80, 50}, {80, 150});
        line(shop, {250, 50}, {250, 150});
        QCOMPARE(run(shop.project(), "project.save-as", obj({{"path", file("cut.hbl")}})),
                 QString());
        QVERIFY(until([&] { return !shop.project().isUntitled(); }));
        QFile f(file("cut.hbl"));
        QVERIFY(f.open(QIODevice::Append) && f.write("x") == 1);
        f.close();
        action(shop.window, "Scissors")->trigger();
        const double before = lengthOf(shop);
        action(shop.window, "Save")->trigger();
        action(shop.window, "Undo")->trigger();
        shop.click({40, 100});
        QVERIFY(press(question(shop.window), "Cancel"));
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        const double after = lengthOf(shop);
        const bool isAnswered = after == before - 70.0 || !shop.messages.isEmpty();
        shop.go({80, 60});
        QCOMPARE(shop.canvas().piece()->length(), 50.0);
        shop.click({80, 60});
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(lengthOf(shop), after - 50.0);
        QVERIFY(isAnswered);
    }

    // To the person a click is what was done last, also while it waits.
    void undoTakesBackAWaitingClick() {
        Workshop shop(0);
        line(shop, {10, 100}, {200, 100});
        line(shop, {80, 50}, {80, 150});
        line(shop, {120, 50}, {120, 150});
        action(shop.window, "Scissors")->trigger();
        const double before = lengthOf(shop);
        shop.click({40, 100});  // 70 mm
        shop.click({120, 140}); // 50 mm, waits
        action(shop.window, "Undo")->trigger();
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(lengthOf(shop), before - 70.0);
    }

    // A click is an edit, so there is nothing to redo after it, also while it waits.
    void redoAfterAWaitingClick() {
        Workshop shop(0);
        line(shop, {10, 100}, {200, 100});
        line(shop, {80, 50}, {80, 150});
        line(shop, {120, 50}, {120, 150});
        action(shop.window, "Scissors")->trigger();
        const double before = lengthOf(shop);
        cutsWhatItShows(shop, {40, 100}, 70);
        action(shop.window, "Undo")->trigger();
        shop.click({120, 140}); // 50 mm, waits for the undo
        action(shop.window, "Redo")->trigger();
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(lengthOf(shop), before - 50.0);
        QCOMPARE(shop.messages, QStringList{str("Nothing to redo.")});
    }

    // The second undo takes back the click that was sent. Both can be clicked again.
    void undoesBothClicks() {
        Workshop shop(0);
        line(shop, {10, 100}, {200, 100});
        line(shop, {80, 50}, {80, 150});
        line(shop, {120, 50}, {120, 150});
        action(shop.window, "Scissors")->trigger();
        const double before = lengthOf(shop);
        shop.click({40, 100});
        shop.click({120, 140}); // waits
        action(shop.window, "Undo")->trigger();
        action(shop.window, "Undo")->trigger();
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(lengthOf(shop), before);
        QCOMPARE(shop.messages, QStringList{});
        shop.click({40, 100});
        shop.click({120, 140});
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(lengthOf(shop), before - 70.0 - 50.0);
    }

    // As with a save that is refused, but here it is an export, because the name exists.
    void clickAfterARefusedExport() {
        write("a.svg", "mine");
        Workshop shop(0);
        line(shop, {10, 100}, {200, 100});
        line(shop, {80, 50}, {80, 150});
        line(shop, {250, 50}, {250, 150});
        const double before = lengthOf(shop);
        action(shop.window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(shop.window, file("a.svg")));
        action(shop.window, "Scissors")->trigger();
        action(shop.window, "Undo")->trigger();
        shop.click({40, 100});
        QVERIFY(press(question(shop.window), "Cancel"));
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(lengthOf(shop), before - 70.0);
    }

    // Nothing of the project that died keeps the reopened one waiting.
    void cutsAfterReopening() {
        Workshop shop(0);
        line(shop, {10, 100}, {200, 100});
        line(shop, {80, 50}, {80, 150});
        action(shop.window, "Scissors")->trigger();
        cutsWhatItShows(shop, {40, 100}, 70);
        ProjectTab* tab = shop.window.project(0);
        QVERIFY(killHost(tab));
        QVERIFY(press(tab, "Reopen"));
        QVERIFY(until([&] { return shows(shop.window, 0); }));
        shop.agent = join(*ProjectPath::readUntitled(shop.project().path()));
        action(shop.window, "Scissors")->trigger();
        cutsWhatItShows(shop, {80, 60}, 50);
    }

    // Tangents, outlines that lie on each other, and an outline that meets another once.
    void cutsWhereOutlinesTouch() {
        Workshop shop(0);
        line(shop, {10, 100}, {200, 100});
        QCOMPARE(run(shop.project(), "draw.circle",
                     obj({{"on", "l1"}, {"centre", QJsonArray{100, 130}}, {"radius", 30}})),
                 QString());
        rectangleAt(shop, {300, 100}, 60, 40);
        rectangleAt(shop, {300, 100}, 30, 40);
        QVERIFY(hasObjects(shop, 4));
        action(shop.window, "Scissors")->trigger();
        cutsWhatItShows(shop, {40, 100}, 90); // up to where the circle touches
        QCOMPARE(frameOf(shop, 0), str("100.00,100.00 200.00,100.00"));
        cutsWhatItShows(shop, {100, 160}, 60 * std::numbers::pi); // it has one meeting only
        QCOMPARE(objectsIn(shop.project()), std::size_t(3));
        cutsWhatItShows(shop, {360, 120}, 100); // the part that the smaller one does not cover
    }

    // Zooming moves the outlines under a mouse that rests.
    void marksWhatIsUnderTheMouse() {
        Workshop shop(1);
        line(shop, {30, 0}, {30, 60});
        line(shop, {50, 0}, {50, 60});
        action(shop.window, "Scissors")->trigger();
        shop.go({40, 10});
        QVERIFY(shop.canvas().piece());
        const QPointF mouse = shop.at({40, 10});
        action(shop.window, "Zoom In")->trigger();
        const geom::Vec2 now = shop.canvas().camera().toSheet(mouse);
        QVERIFY(std::hypot(now.x - 40, now.y - 10) > 5);
        QVERIFY(!shop.canvas().piece());
        const double before = lengthOf(shop);
        QTest::mouseClick(&shop.canvas(), Qt::LeftButton, {}, mouse.toPoint());
        QCOMPARE(shop.messages, QStringList{str("There is no outline here.")});
        shop.messages.clear();
        QVERIFY(shop.settles());
        QCOMPARE(lengthOf(shop), before);
        action(shop.window, "Zoom Out")->trigger();
        QVERIFY(shop.canvas().piece());
        cutsWhatItShows(shop, {40, 10}, 20);
    }

    void hostDiesWithAClickWaiting() {
        Workshop shop(1);
        line(shop, {30, 0}, {30, 60});
        line(shop, {50, 0}, {50, 60});
        action(shop.window, "Scissors")->trigger();
        QVERIFY(shop.settles());
        shop.click({40, 10});
        shop.click({40, 40});
        QVERIFY(killHost(shop.window.project(0)));
        QVERIFY(!cutStrip(shop) && !shop.canvas().isPicking() && !shop.canvas().piece());
    }

    // As cutsWhatItShowsAnywhere, with more kinds of objects, on layers of every kind.
    void cutsOnLayersOfEveryKind() {
        Workshop shop(0);
        for (const char* name : {"Plain", "Locked", "Hidden"})
            QCOMPARE(run(shop.project(), "layer.add", obj({{"sheet", "s1"}, {"name", name}})),
                     QString());
        QVERIFY(shop.settles());
        const QStringList layers = layerIds(shop);
        std::mt19937 random(5);
        std::uniform_real_distribution<double> place(20.0, 380.0);
        const auto point = [&] { return QJsonArray{place(random), place(random)}; };
        for (int i = 0; i < 24; ++i) {
            const QString& on = layers[i % 4];
            QString error;
            if (i % 3 == 0)
                error = run(shop.project(), "draw.line",
                            obj({{"on", on}, {"from", point()}, {"to", point()}}));
            else if (i % 3 == 1)
                error = run(shop.project(), "draw.circle",
                            obj({{"on", on}, {"centre", point()}, {"radius", 50}}));
            else
                error = run(shop.project(), "draw.polyline",
                            obj({{"on", on},
                                 {"points", QJsonArray{point(), point(), point(), point()}},
                                 {"closed", i % 2 == 0}}));
            QCOMPARE(error, QString());
        }
        QVERIFY(hasObjects(shop, 24));
        // Two of one layer as a group, and two as one object.
        QCOMPARE(run(shop.project(), "arrange.group", obj({{"objects", "v1 v5"}})), QString());
        QCOMPARE(run(shop.project(), "boolean.union", obj({{"objects", "v2 v14"}})), QString());
        QCOMPARE(run(shop.project(), "layer.lock", obj({{"id", layers[2]}})), QString());
        QCOMPARE(run(shop.project(), "layer.show", obj({{"id", layers[3]}, {"visible", false}})),
                 QString());
        QVERIFY(shop.settles());
        action(shop.window, "Scissors")->trigger();
        int cuts = 0;
        for (int i = 0; i < 120; ++i) {
            const auto view = shop.project().view();
            const auto& layer = view->sheets[0].layers[random() % 4];
            if (layer.drawables.empty())
                continue;
            const auto& contours = layer.drawables[random() % layer.drawables.size()]->contours;
            const auto& segments = contours[random() % contours.size()].segments();
            const geom::Vec2 at =
                segments[random() % segments.size()].pointAt(place(random) / 400.0);
            if (at.x < 1 || at.y < 1 || at.x > 599 || at.y > 399)
                continue;
            shop.go({590, 390});
            shop.go(at);
            const auto piece = shop.canvas().piece();
            const double before = lengthOf(shop);
            const auto kept = [&] {
                double length = 0.0;
                for (const std::size_t closed : {std::size_t(2), std::size_t(3)})
                    for (const auto& one :
                         shop.project().view()->sheets[0].layers[closed].drawables)
                        for (const geom::Contour& contour : one->contours)
                            length += contour.length();
                return length;
            };
            const double untouched = kept();
            shop.messages.clear();
            shop.click(at);
            QVERIFY(shop.settles());
            QVERIFY2(shop.messages.isEmpty() == piece.has_value(),
                     qPrintable(shop.messages.join(u' ')));
            QVERIFY(std::abs(before - lengthOf(shop) - (piece ? piece->length() : 0.0)) < 1e-6);
            QCOMPARE(kept(), untouched);
            cuts += piece.has_value();
        }
        QVERIFY(cuts > 20);
    }

    // ---- Review of the node tool at e55ff8d

    static void polyline(Workshop& shop, const std::vector<geom::Vec2>& points, bool isClosed) {
        QJsonArray list;
        for (const geom::Vec2 point : points)
            list.append(QJsonArray{point.x, point.y});
        const std::size_t before = objectsIn(shop.project());
        QCOMPARE(run(shop.project(), "draw.polyline",
                     obj({{"on", layerIds(shop)[0]}, {"points", list}, {"closed", isClosed}})),
                 QString());
        QVERIFY(until([&] { return objectsIn(shop.project()) == before + 1; }));
    }
    static void takeNodesAt(Workshop& shop, geom::Vec2 outline) {
        QVERIFY(shop.settles());
        shop.click(outline);
        action(shop.window, "Edit Nodes")->trigger();
        QVERIFY(Nodes{shop}.panel());
        QVERIFY(Nodes{shop}.says("Click a node"));
    }

    // Two lines of an outline cross in their middle. The chosen one gets the node.
    void addsToTheChosenSegmentWhereTwoCross() {
        Workshop shop(0);
        polyline(shop, {{100, 100}, {200, 200}, {200, 100}, {100, 200}}, true);
        takeNodesAt(shop, {100, 150});
        const Nodes nodes{shop};
        shop.click({180, 120}); // on the third
        QVERIFY(nodes.says("1 segment(s)"));
        shop.key(Qt::Key_I);
        QVERIFY(nodes.brings("100,100 200,200 200,100 150,150 100,200"));
    }

    // The outline goes through its own fifth node once more. It is to be cut at the node.
    void cutsAtTheChosenNodeWhereTwoMeet() {
        Workshop shop(0);
        polyline(shop, {{100, 100}, {200, 100}, {200, 200}, {150, 200}, {150, 100}, {150, 50}},
                 false);
        takeNodesAt(shop, {200, 150});
        const Nodes nodes{shop};
        shop.click({150, 100});
        QVERIFY(nodes.says("1 node(s)"));
        shop.key(Qt::Key_C);
        QVERIFY(hasObjects(shop, 2));
        QVERIFY(shop.settles());
        QCOMPARE(Nodes::of(shop.project().view(), 0),
                 str("100,100 200,100 200,200 150,200 150,100"));
        QCOMPARE(Nodes::of(shop.project().view(), 1), str("150,100 150,50"));
    }

    // Nobody else is there. The first place is too far away for the host, and the second is
    // typed before it says so.
    void typesAgainBeforeARefusal() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        nodes.enter("x", "1500000000");
        nodes.enter("x", "600000000");
        QVERIFY(shop.settles() && shop.settles());
        const double x = geom::nodesOf(contoursOf(shop, 0)[0])[2].at.x;
        QVERIFY2(x == 60.0 || x == 6e8, qPrintable(QString::number(x, 'f')));
    }

    // The first edit is still on its way when the change of another program shows, and the
    // second one is made on a picture that has both. The first is refused, and so must be the
    // second: its numbers are of an outline that never was.
    void editOnARefusedOne() {
        Workshop shop(1);
        takeNodes(shop);
        QVERIFY(shop.settles());
        shop.click({10, 40});
        for (int i = 0; i < 300; ++i) // a slow check or the like
            shop.project().command(str("project.info"), {}, [](const auto&) {});
        shop.key(Qt::Key_P); // the start: 10,40 10,10 60,10 60,40
        QVERIFY(Nodes{shop}.shows("10,40 10,10 60,10 60,40"));
        const auto before = shop.project().seen();
        QVERIFY(shop.isDoneUnseen(
            "node.move",
            obj({{"object", "v1"}, {"nodes", QJsonArray{2}}, {"by", QJsonArray{50, 50}}})));
        QVERIFY(until([&] { return shop.project().seen() > before; }));
        QCOMPARE(shop.messages, QStringList{}); // so the first still waits
        shop.click({60, 10});                   // the third in the picture
        shop.key(Qt::Key_D);
        QVERIFY(shop.settles() && shop.settles());
        QCOMPARE(Nodes::of(shop.project().view()), str("10,10 60,10 110,90 10,40"));
    }

    // Both nodes cannot be in one place, so nothing is done, and the numbers have to say so.
    void typedPlaceThatIsNotTaken() {
        Workshop shop(0);
        line(shop, {100, 100}, {200, 100});
        takeNodesAt(shop, {150, 100});
        const Nodes nodes{shop};
        shop.click({200, 100});
        QVERIFY(nodes.isAt("200", "100"));
        nodes.enter("x", "100");
        QVERIFY(shop.settles());
        QVERIFY(nodes.shows("100,100 200,100"));
        QVERIFY(nodes.isAt("200", "100"));
    }

    void typedPlaceFarTooFar() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        for (const char* far : {"1000000000000", "1e300", "-1e12"}) {
            nodes.enter("x", far);
            QVERIFY(shop.settles());
            QVERIFY(nodes.shows("10,10 60,10 60,40 10,40"));
            QVERIFY(nodes.isAt("60", "40"));
        }
    }

    // The object goes while it is asked about, and Undo brings it back.
    void nodesOfOneThatComesBack() {
        Workshop shop(2);
        takeNodes(shop);
        const Nodes nodes{shop};
        QVERIFY(shop.settles());
        QVERIFY(shop.isDoneUnseen("arrange.delete", obj({{"objects", "v1"}})));
        QVERIFY(nodes.says("Click the outline"));
        QVERIFY(doneAt(shop.agent->command("project.undo", {})) > 0);
        QVERIFY(shop.settles());
        shop.click({10, 25});
        QVERIFY(nodes.says("Click a node"));
        // Asked about before it is known that it is gone.
        shop.click({110, 25});
        QVERIFY(shop.isDoneUnseen("arrange.delete", obj({{"objects", "v1"}})));
        shop.click({10, 25});
        QVERIFY(shop.settles());
        QVERIFY(doneAt(shop.agent->command("project.undo", {})) > 0);
        QVERIFY(shop.settles() && shop.settles());
        shop.click({10, 25});
        QVERIFY(shop.settles());
        QVERIFY(nodes.says("Click a node"));
    }

    // While a node is dragged someone else locks its layer, deletes or groups the object, or
    // gives it other nodes.
    void othersDuringADrag() {
        for (int what = 0; what < 5; ++what) {
            Workshop shop(2);
            takeNodes(shop);
            QVERIFY(shop.settles());
            const Nodes nodes{shop};
            shop.press({60, 40});
            shop.go({70, 50});
            shop.go({75, 55});
            const QJsonObject args = what == 0 ? obj({{"id", layerIds(shop)[0]}, {"locked", true}})
                                     : what == 1 ? obj({{"objects", "v1"}})
                                     : what == 2 ? obj({{"objects", "v1 v2"}})
                                     : what == 3
                                         ? obj({{"object", "v1"}, {"nodes", QJsonArray{0}}})
                                         : obj({{"id", layerIds(shop)[0]}, {"visible", false}});
            const char* const names[] = {"layer.lock", "arrange.delete", "arrange.group",
                                         "node.remove", "layer.show"};
            const auto done = shop.agent->command(names[what], args);
            QVERIFY2(!done.contains(str("code")), names[what]);
            QVERIFY(shop.settles());
            const QString theirs = what == 1 ? QString() : Nodes::of(shop.project().view());
            shop.go({80, 60});
            shop.release({80, 60});
            QVERIFY(shop.settles() && shop.settles());
            if (what != 1)
                QCOMPARE(Nodes::of(shop.project().view()), theirs);
            QVERIFY(nodes.shows(Nodes::of(shop.project().view()).toUtf8().constData()));
        }
    }

    // A number is typed for the node that was clicked last, though the click still waits.
    void typesForANodeThatIsNotChosenYet() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        shop.key(Qt::Key_Right);
        QVERIFY(shop.settles());
        action(shop.window, "Undo")->trigger();
        shop.click({10, 40});
        nodes.enter("x", "20");
        QVERIFY(shop.settles() && shop.settles());
        QCOMPARE(Nodes::of(shop.project().view()), str("10,10 60,10 60,40 20,40"));
    }

    void escapeAtEveryMoment() {
        for (int moment = 0; moment < 5; ++moment) {
            Workshop shop(1);
            takeNodes(shop);
            QVERIFY(shop.settles());
            const auto revision = shop.project().seen();
            const auto escape = [&](int at) {
                if (at == moment)
                    shop.key(Qt::Key_Escape);
            };
            shop.press({60, 40});
            escape(0);
            shop.go({62, 42});
            escape(1);
            shop.go({75, 55});
            escape(2);
            shop.go({80, 60});
            escape(3);
            shop.release({80, 60});
            escape(4);
            QVERIFY(shop.settles());
            QCOMPARE(shop.project().seen() - revision, moment == 4 ? 1 : 0);
        }
    }

    // The wheel turns while a node is held.
    void zoomsWhileANodeIsHeld() {
        Workshop shop(1);
        takeNodes(shop);
        QVERIFY(shop.settles());
        const auto turn = [&](geom::Vec2 at) {
            const QPointF place = shop.at(at);
            QWheelEvent wheel(place, shop.canvas().mapToGlobal(place), {}, {0, 240}, Qt::LeftButton,
                              {}, Qt::NoScrollPhase, false);
            QApplication::sendEvent(&shop.canvas(), &wheel);
        };
        const auto revision = shop.project().seen();
        shop.press({60, 40});
        turn({60, 40});
        shop.release({60, 40});
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().seen(), revision);
        shop.press({60, 40});
        shop.go({70, 50});
        shop.go({75, 55});
        turn({75, 55});
        shop.go({80, 60});
        shop.release({80, 60});
        QVERIFY(shop.settles());
        QCOMPARE(shop.project().seen(), revision + 1);
        QVERIFY(isNodeNear(shop, 2, {80, 60}));
    }

    // ---- Review of fccffe2

    // The Undo is meant for the second number. That one never gets to the host, as the first is
    // refused, so there is nothing for it to take back. What was done before has to stay.
    void undoOfWhatWasDroppedAlone() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        nodes.enter("x", "70");
        QVERIFY(nodes.brings("10,10 60,10 70,40 10,40"));
        nodes.enter("x", "1500000000");
        nodes.enter("x", "600000000");
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.settles() && shop.settles());
        QCOMPARE(Nodes::of(shop.project().view()), str("10,10 60,10 70,40 10,40"));
    }

    // The same, and what is there before is the step of another program.
    void undoOfWhatWasDroppedByAnother() {
        Workshop shop(1);
        takeNodes(shop);
        QVERIFY(shop.settles());
        shop.click({10, 40});
        for (int i = 0; i < 300; ++i) // a slow check or the like
            shop.project().command(str("project.info"), {}, [](const auto&) {});
        shop.key(Qt::Key_P);
        const auto before = shop.project().seen();
        QVERIFY(shop.isDoneUnseen(
            "node.move",
            obj({{"object", "v1"}, {"nodes", QJsonArray{2}}, {"by", QJsonArray{50, 50}}})));
        QVERIFY(until([&] { return shop.project().seen() > before; }));
        QCOMPARE(shop.messages, QStringList{});
        shop.click({60, 10});
        shop.key(Qt::Key_D);
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.settles() && shop.settles());
        QCOMPARE(Nodes::of(shop.project().view()), str("10,10 60,10 110,90 10,40"));
    }

    // The second of three edits is refused and takes the third with it. Each undo is still meant
    // for the edit that the person sees as the last, and each redo for the one just undone.
    void historyBehindSeveralDropped() {
        auto c = ready(ProjectPath::untitled(), Mode::New);
        WorkingCopy copy(*c);
        const auto xOf = [&] {
            const auto& drawables = c->view()->sheets[0].layers[0].drawables;
            return drawables.empty() ? 0.0 : drawables[0]->contours[0].segments()[2].start().x;
        };
        const auto move = [&](double by) {
            copy.reshape(
                {{str("v1"), str("node.move"),
                  obj({{"object", "v1"}, {"nodes", QJsonArray{2}}, {"by", QJsonArray{by, 0}}}),
                  copy.view()->sheets[0].layers[0].drawables[0]}},
                {});
        };
        const auto settles = [&] {
            const auto done = std::make_shared<bool>(false);
            c->command(str("project.info"), {}, [done](const auto&) { *done = true; });
            return until([&] { return *done && !copy.isBehind(); });
        };
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QVERIFY(until([&] { return objectsIn(*c) == 1 && copy.view() == c->view(); }));
        const double start = xOf();
        for (int undos = 1; undos <= 4; ++undos)
            for (int redos = 0; redos <= undos; ++redos) {
                move(1);
                QVERIFY(settles());
                QCOMPARE(xOf(), start + 1);
                int refusals = 0;
                const auto watch =
                    connect(&copy, &WorkingCopy::refused, c.get(), [&] { ++refusals; });
                move(10);
                move(1.5e9);
                move(100);
                for (int i = 0; i < undos; ++i)
                    copy.undo([](const auto&) {}, {});
                for (int i = 0; i < redos; ++i)
                    copy.redo([](const auto&) {}, {});
                QVERIFY(settles());
                QCOMPARE(refusals, 1);
                disconnect(watch);
                const int back = undos - redos;
                const double left = back < 3 ? 11 : back < 4 ? 1 : 0;
                QVERIFY2(
                    std::abs(xOf() - start - left) < 1e-9,
                    qPrintable(
                        str("%1 undos, %2 redos: %3").arg(undos).arg(redos).arg(xOf() - start)));
                move(-left);
                if (left != 0)
                    QVERIFY(settles());
                QCOMPARE(xOf(), start);
            }
    }

    // Only what was done at a place of the same object goes with a refused edit.
    void keepsTheOthersBehindARefusedOne() {
        auto c = ready(ProjectPath::untitled(), Mode::New);
        WorkingCopy copy(*c);
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QVERIFY(until([&] { return objectsIn(*c) == 2 && copy.view() == c->view(); }));
        const auto move = [&](const char* id, std::size_t object, double by) {
            copy.reshape({{str(id), str("node.move"),
                           obj({{"object", id},
                                {"nodes", QJsonArray{0, 1, 2, 3}},
                                {"by", QJsonArray{by, 0}}}),
                           copy.view()->sheets[0].layers[0].drawables[object]}},
                         {});
        };
        move("v1", 0, 1.5e9);
        move("v1", 0, 100);
        move("v2", 1, 20);
        copy.move({str("v1")}, {5, 0});
        QVERIFY(until([&] { return isAt(c->view(), "v1", {15, 10}); }));
        QVERIFY(until([&] { return !copy.isBehind(); }));
        QVERIFY(isAt(c->view(), "v1", {15, 10}));
        QVERIFY(isAt(c->view(), "v2", {30, 10}));
    }

    // A cut behind a refused edit is taken out with it, and the tool goes on.
    void cutBehindARefusedOne() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        nodes.enter("x", "1500000000");
        shop.key(Qt::Key_C);
        QVERIFY(shop.settles() && shop.settles());
        QVERIFY(nodes.shows("10,10 60,10 60,40 10,40"));
        QCOMPARE(shop.messages.size(), 1);
        nodes.enter("x", "70");
        QVERIFY(nodes.brings("10,10 60,10 70,40 10,40"));
        QVERIFY(nodes.isAt("70", "40"));
    }

    void makesTheOtherEndTheStart() {
        Workshop shop(0);
        polyline(shop, {{100, 100}, {200, 100}, {200, 200}}, false);
        takeNodesAt(shop, {150, 100});
        const Nodes nodes{shop};
        shop.click({200, 100});
        QVERIFY(nodes.says("1 node(s)"));
        QVERIFY(!nodes.button("start").isEnabled());
        shop.key(Qt::Key_P);
        QVERIFY(shop.settles());
        QVERIFY(nodes.shows("100,100 200,100 200,200"));
        shop.click({200, 200});
        QVERIFY(nodes.button("start").isEnabled());
        nodes.push("start");
        QVERIFY(nodes.shows("200,200 200,100 100,100"));
        QVERIFY(!nodes.button("start").isEnabled());
        QVERIFY(nodes.isAt("200", "200"));
        shop.key(Qt::Key_P); // once more is no second turn
        QVERIFY(nodes.brings("200,200 200,100 100,100"));
        action(shop.window, "Undo")->trigger();
        QVERIFY(nodes.brings("100,100 200,100 200,200"));
        QVERIFY(nodes.isAt("200", "200"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // A number that is refused by the window is said, and the next good one works.
    void typesAfterOneThatIsNotTaken() {
        Workshop shop(0);
        line(shop, {100, 100}, {200, 100});
        takeNodesAt(shop, {150, 100});
        const Nodes nodes{shop};
        shop.click({200, 100});
        nodes.enter("x", "100");
        QVERIFY(nodes.says("The node cannot go there."));
        nodes.enter("x", "200"); // where it is
        QVERIFY(nodes.isAt("200", "100"));
        nodes.enter("x", "250");
        QVERIFY(nodes.brings("100,100 250,100"));
        QVERIFY(nodes.says("1 node(s)"));
        QVERIFY(nodes.isAt("250", "100"));
    }

    // ---- Review of f150df9

    static bool answersAll(ProjectClient& c) {
        const auto done = std::make_shared<bool>(false);
        c.command(str("project.info"), {}, [done](const auto&) { *done = true; });
        return until([&] { return *done && c.view()->revision == c.seen(); });
    }

    // Steps, refused and dropped ones, questions, previews and any undo and redo, all asked for
    // before the first answer. What the person did not take back has to stay, and what they had
    // undone before and did not redo has to stay away.
    void historyAmongAnything_data() {
        QTest::addColumn<bool>("asksInVain");
        QTest::newRow("steps") << false;
        QTest::newRow("questions") << true;
    }
    void historyAmongAnything() {
        QFETCH(const bool, asksInVain);
        auto c = ready(ProjectPath::untitled(), Mode::New);
        std::mt19937 random(20261225);
        const auto pick = [&](int n) { return std::uniform_int_distribution(0, n - 1)(random); };
        const auto nothing = [](const auto&) {};
        const QJsonObject bad =
            obj({{"on", str("l99")}, {"corner", QJsonArray{0, 0}}, {"size", QJsonArray{50, 30}}});
        const auto draw = [&] {
            QString id;
            c->command(str("draw.rectangle"), rectangle(), [&id](const auto& outcome) {
                id = std::get<QJsonObject>(outcome)[str("created")].toArray()[0].toString();
            });
            (void)until([&] { return !id.isEmpty(); });
            return id;
        };
        for (int run = 0; run < 20; ++run) {
            const QStringList before{draw(), draw(), draw()};
            c->undo(nothing);
            QVERIFY(answersAll(*c));
            QVERIFY(!objectIn(c->view(), qPrintable(before[2])));
            // Numbers of steps as the person sees them. 0 to 2 are the three from before.
            std::vector<int> steps{0, 1};
            std::vector<int> undone{2};
            bool isTouched[3] = {};
            int last = 2;
            QString story;
            std::vector<std::int64_t> dropped;
            for (int i = 0; i < 3; ++i) // so that all of it waits
                c->command(str("project.info"), {}, nothing);
            for (int i = 0, n = 2 + pick(8); i < n; ++i) {
                const int what = pick(asksInVain ? 10 : 8);
                if (what < 3) {
                    const bool isGood = what == 0;
                    const auto number =
                        c->command(str("draw.rectangle"), what == 1 ? bad : rectangle(), nothing);
                    if (what == 2 && pick(2) == 0) {
                        // Whoever asks for an undo after this knows that it is gone.
                        c->cancel(number);
                        story += str("dropped-at-once ");
                        continue;
                    }
                    if (what == 2)
                        dropped.push_back(number);
                    story += isGood ? str("step ") : what == 1 ? str("refused ") : str("dropped ");
                    steps.push_back(++last);
                    undone.clear();
                } else if (what < 7) {
                    const bool isUndo = what < 5;
                    std::vector<int>& from = isUndo ? steps : undone;
                    std::vector<int>& to = isUndo ? undone : steps;
                    if (from.empty())
                        continue;
                    if (from.back() < 3)
                        isTouched[from.back()] = true;
                    to.push_back(from.back());
                    from.pop_back();
                    story += isUndo ? str("undo ") : str("redo ");
                    isUndo ? c->undo(nothing) : c->redo(nothing);
                } else if (what == 7) {
                    c->preview(str("draw.rectangle"), rectangle(), nothing);
                    story += str("preview ");
                } else if (what == 8) {
                    c->command(str("query.nodes"), obj({{"object", "v99999"}}), nothing);
                    story += str("refused-query ");
                } else {
                    c->preview(str("draw.rectangle"), bad, nothing);
                    story += str("refused-preview ");
                }
            }
            for (const std::int64_t number : dropped)
                c->cancel(number);
            QVERIFY(answersAll(*c));
            for (int i = 0; i < 3; ++i) {
                const bool isThere = objectIn(c->view(), qPrintable(before[i])) != nullptr;
                QVERIFY2(isTouched[i] || isThere == (i < 2),
                         qPrintable(str("Run %1, step %2 is %3: ")
                                        .arg(run)
                                        .arg(i)
                                        .arg(isThere ? str("back") : str("gone")) +
                                    story));
            }
        }
    }

    // The person redoes something and takes it back again. Before that a question was refused,
    // such as whether a group has nodes. The step before is not touched.
    void redoAndUndoBehindARefusedQuestion() {
        auto c = ready(ProjectPath::untitled(), Mode::New);
        const auto nothing = [](const auto&) {};
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        c->undo(nothing);
        QVERIFY(answersAll(*c));
        QCOMPARE(objectsIn(*c), std::size_t(1));
        c->command(str("query.nodes"), obj({{"object", "v99"}}), nothing);
        c->redo(nothing);
        c->command(str("project.info"), {}, nothing);
        c->undo(nothing);
        QVERIFY(answersAll(*c));
        QCOMPARE(objectsIn(*c), std::size_t(1));
    }

    // Both undos go with the refused step, though the second was meant for one that was made. The
    // redo is meant for that one too, and not for what had been undone long before.
    void redoBehindUndosThatWereDropped() {
        auto c = ready(ProjectPath::untitled(), Mode::New);
        const auto nothing = [](const auto&) {};
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        c->undo(nothing);
        QVERIFY(answersAll(*c));
        QCOMPARE(objectsIn(*c), std::size_t(1));
        c->command(
            str("draw.rectangle"),
            obj({{"on", str("l99")}, {"corner", QJsonArray{0, 0}}, {"size", QJsonArray{50, 30}}}),
            nothing);
        c->undo(nothing);
        c->undo(nothing);
        c->command(str("project.info"), {}, nothing);
        c->redo(nothing);
        QVERIFY(answersAll(*c));
        QCOMPARE(objectsIn(*c), std::size_t(1));
    }

    // The refusal is known and said, and something slow is still on its way. An undo from now on
    // is meant for what is there.
    void undoOnceTheRefusalIsKnown() {
        auto c = ready(ProjectPath::untitled(), Mode::New);
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QVERIFY(answersAll(*c));
        QCOMPARE(objectsIn(*c), std::size_t(1));
        bool isKnown = false;
        int left = 300;
        c->command(
            str("draw.rectangle"),
            obj({{"on", str("l99")}, {"corner", QJsonArray{0, 0}}, {"size", QJsonArray{50, 30}}}),
            [&](const auto&) { isKnown = true; });
        for (int i = 0; i < 300; ++i)
            c->command(str("project.info"), {}, [&](const auto&) { --left; });
        while (!isKnown)
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 10);
        QVERIFY(left > 0);
        c->undo([](const auto&) {});
        QVERIFY(answersAll(*c));
        QCOMPARE(objectsIn(*c), std::size_t(0));
    }

    // The same in the window: the message is there, and then the person presses Undo.
    void undoOnceTheRefusalIsSaid() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        nodes.enter("x", "70");
        QVERIFY(nodes.brings("10,10 60,10 70,40 10,40"));
        nodes.enter("x", "1500000000");
        int left = 300;
        for (int i = 0; i < 300; ++i) // a slow check or the like
            shop.project().command(str("project.info"), {}, [&](const auto&) { --left; });
        while (shop.messages.isEmpty())
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 10);
        QVERIFY(nodes.shows("10,10 60,10 70,40 10,40"));
        QVERIFY(left > 0);
        action(shop.window, "Undo")->trigger();
        QVERIFY(shop.settles() && shop.settles());
        QCOMPARE(Nodes::of(shop.project().view()), str("10,10 60,10 60,40 10,40"));
    }

    // An undo is left out only for a step that is missing: not for a question or a preview that
    // was refused, nor for a refusal of long ago, and not if another step was made since.
    void undoesWhatWasMadeAroundARefusal_data() {
        QTest::addColumn<QString>("refused");
        QTest::addColumn<bool>("isLongAgo");
        QTest::addColumn<bool>("makesOneMore");
        QTest::newRow("question") << str("question") << false << false;
        QTest::newRow("preview") << str("preview") << false << false;
        QTest::newRow("long_ago") << str("step") << true << false;
        QTest::newRow("one_more") << str("step") << false << true;
    }
    void undoesWhatWasMadeAroundARefusal() {
        QFETCH(const QString, refused);
        QFETCH(const bool, isLongAgo);
        QFETCH(const bool, makesOneMore);
        auto c = ready(ProjectPath::untitled(), Mode::New);
        const auto nothing = [](const auto&) {};
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QVERIFY(answersAll(*c));
        const QJsonObject wrong =
            obj({{"on", str("l99")}, {"corner", QJsonArray{0, 0}}, {"size", QJsonArray{50, 30}}});
        bool isRefused = false;
        const auto answer = [&](const auto& outcome) {
            isRefused = std::holds_alternative<proto::RpcError>(outcome);
        };
        if (refused == u"question")
            c->command(str("query.nodes"), obj({{"object", str("v99")}}), answer);
        else if (refused == u"preview")
            c->preview(str("draw.rectangle"), wrong, answer);
        else
            c->command(str("draw.rectangle"), wrong, answer);
        if (isLongAgo)
            QVERIFY(answersAll(*c));
        // Something in between, as an undo directly behind a refusal is always left out.
        c->command(str("project.info"), {}, nothing);
        if (makesOneMore)
            c->command(str("draw.rectangle"), rectangle(), nothing);
        c->undo(nothing);
        QVERIFY(answersAll(*c));
        QVERIFY(isRefused);
        QCOMPARE(objectsIn(*c), std::size_t(makesOneMore ? 1 : 0));
    }

    // Asked for before the refusal was known, the last undo was meant for the refused step, also
    // if it does not stand directly behind it.
    void undoesNothingOlderThanARefusedOne_data() {
        QTest::addColumn<bool>("makesOneMore");
        QTest::newRow("question_between") << false;
        QTest::newRow("step_between") << true;
    }
    void undoesNothingOlderThanARefusedOne() {
        QFETCH(const bool, makesOneMore);
        auto c = ready(ProjectPath::untitled(), Mode::New);
        const auto nothing = [](const auto&) {};
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QVERIFY(answersAll(*c));
        c->command(
            str("draw.rectangle"),
            obj({{"on", str("l99")}, {"corner", QJsonArray{0, 0}}, {"size", QJsonArray{50, 30}}}),
            nothing);
        if (makesOneMore) {
            c->command(str("draw.rectangle"), rectangle(), nothing);
            c->undo(nothing);
        } else {
            c->command(str("project.info"), {}, nothing);
        }
        c->undo(nothing);
        QVERIFY(answersAll(*c));
        QCOMPARE(objectsIn(*c), std::size_t(1));
    }

    // Whoever hears that an undo was dropped may ask for more at once, or for the end.
    void asksForMoreWhenHistoryIsDropped() {
        for (const bool closes : {false, true}) {
            auto c = ready(ProjectPath::untitled(), Mode::New);
            const auto nothing = [](const auto&) {};
            QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
            QVERIFY(answersAll(*c));
            int dropped = 0;
            int answers = 0;
            connect(c.get(), &ProjectClient::historyDropped, c.get(), [&] {
                if (++dropped > 1)
                    return;
                if (closes)
                    return c->stop();
                c->command(str("draw.rectangle"), rectangle(), [&](const auto&) { ++answers; });
                c->undo([&](const auto&) { ++answers; });
                c->redo([&](const auto&) { ++answers; });
            });
            c->command(str("project.info"), {}, nothing);
            const auto number = c->command(str("draw.rectangle"), rectangle(),
                                           [](const auto&) { QFAIL("It was dropped"); });
            c->undo([](const auto&) { QFAIL("It was meant for the dropped one"); });
            c->cancel(number);
            if (closes) {
                QVERIFY(until([&] { return c->state() == State::Ended; }));
                continue;
            }
            QVERIFY(until([&] { return answers == 3; }));
            QVERIFY(answersAll(*c));
            QCOMPARE(dropped, 1);
            QCOMPARE(objectsIn(*c), std::size_t(2));
        }
    }

    // The host is asked to close, and refuses as there are changes. What was dropped meanwhile
    // stays dropped, with its undo.
    void dropsWhileItIsAskedToClose() {
        auto c = ready(ProjectPath::untitled(), Mode::New);
        const auto nothing = [](const auto&) {};
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QVERIFY(answersAll(*c));
        for (int i = 0; i < 20; ++i)
            c->command(str("project.info"), {}, nothing);
        const auto number = c->command(str("draw.rectangle"), rectangle(), nothing);
        c->undo(nothing);
        bool isRefused = false;
        c->close({}, [&](const auto&) { isRefused = true; });
        QVERIFY(c->state() != State::Ready);
        c->cancel(number);
        QVERIFY(until([&] { return isRefused; }));
        QVERIFY(answersAll(*c));
        QCOMPARE(objectsIn(*c), std::size_t(1));
    }

    // ---- Review of a0721c6

    // The same mixture with waits in between, so that some refusals are known when the person
    // goes on, while other things still wait. Whoever knows of all that went wrong gets exactly
    // what they asked for, and nothing is left out.
    void historyOnceItIsKnown() {
        auto c = ready(ProjectPath::untitled(), Mode::New);
        std::mt19937 random(5);
        const auto pick = [&](int n) { return std::uniform_int_distribution(0, n - 1)(random); };
        const auto nothing = [](const auto&) {};
        const QJsonObject bad =
            obj({{"on", str("l99")}, {"corner", QJsonArray{0, 0}}, {"size", QJsonArray{50, 30}}});
        const auto batch = [](const QJsonObject& last) {
            const QString name = str("draw.rectangle");
            return obj({{"steps", QJsonArray{obj({{"name", name}, {"args", rectangle()}}),
                                             obj({{"name", name}, {"args", last}})}}});
        };
        int dropped = 0;
        connect(c.get(), &ProjectClient::historyDropped, c.get(), [&] { ++dropped; });
        int exact = 0;
        for (int run = 0; run < 16; ++run) {
            std::vector<int> steps;
            std::vector<int> undone;
            std::map<int, QStringList> made;
            int last = 0;
            int unknown = 0; // refusals that are still to come
            int refusedHistory = 0;
            bool isBlind = false; // for an undo or redo
            QString story;
            dropped = 0;
            const auto wait = [&] {
                for (int i = 0; i < 5; ++i)
                    c->command(str("project.info"), {}, nothing);
            };
            const auto ask = [&](const QString& name, const QJsonObject& args, bool isStep) {
                const int tag = ++last;
                if (isStep) {
                    steps.push_back(tag);
                    undone.clear();
                }
                return c->command(name, args, [&, tag](const auto& outcome) {
                    if (const auto* result = std::get_if<QJsonObject>(&outcome)) {
                        for (const auto& id : result->value(str("created")).toArray())
                            made[tag] += id.toString();
                        return;
                    }
                    --unknown;
                    std::erase(steps, tag);
                    std::erase(undone, tag);
                });
            };
            wait();
            for (int i = 0, n = 4 + pick(12); i < n; ++i) {
                const int what = pick(14);
                if (what < 3) {
                    story += str("step ");
                    ask(str("draw.rectangle"), rectangle(), true);
                } else if (what == 3) {
                    story += str("batch ");
                    ask(str("project.batch"), batch(rectangle()), true);
                } else if (what < 6) {
                    ++unknown;
                    const int kind = pick(3);
                    story += str("refused%1 ").arg(kind);
                    if (kind == 0)
                        ask(str("draw.rectangle"), bad, true);
                    else if (kind == 1)
                        ask(str("project.batch"), batch(bad), true);
                    else
                        ask(str("query.nodes"), obj({{"object", "v99999"}}), false);
                } else if (what == 6) {
                    story += str("cancelled ");
                    c->cancel(c->command(str("draw.rectangle"), rectangle(), nothing));
                } else if (what < 9) {
                    story += str("known ");
                    wait();
                    QVERIFY(until([&] { return unknown == 0; }));
                } else {
                    const bool isUndo = what < 12;
                    std::vector<int>& from = isUndo ? steps : undone;
                    if (from.empty())
                        continue;
                    story += isUndo ? str("undo ") : str("redo ");
                    isBlind = isBlind || unknown > 0;
                    (isUndo ? undone : steps).push_back(from.back());
                    from.pop_back();
                    const auto reply = [&](const auto& outcome) {
                        refusedHistory += std::holds_alternative<proto::RpcError>(outcome) ? 1 : 0;
                    };
                    isUndo ? c->undo(reply) : c->redo(reply);
                }
            }
            QVERIFY(answersAll(*c));
            const QByteArray what = (str("Run %1: ").arg(run) + story).toUtf8();
            QVERIFY2(isBlind || (dropped == 0 && refusedHistory == 0), what.constData());
            if (isBlind)
                continue;
            ++exact;
            for (const auto& [tag, ids] : made)
                for (const QString& id : ids)
                    QVERIFY2((objectIn(c->view(), qPrintable(id)) != nullptr) ==
                                 (std::ranges::find(steps, tag) != steps.end()),
                             what.constData());
        }
        QVERIFY(exact >= 5);
    }

    // Two refused ones and an older step: the first two undos are meant for the refused ones, and
    // only the third for the older one.
    void undosOfSeveralRefusedOnes_data() {
        QTest::addColumn<int>("undos");
        QTest::addColumn<int>("left");
        QTest::newRow("one") << 1 << 2;
        QTest::newRow("two") << 2 << 2;
        QTest::newRow("three") << 3 << 1;
        QTest::newRow("four") << 4 << 0;
    }
    void undosOfSeveralRefusedOnes() {
        QFETCH(const int, undos);
        QFETCH(const int, left);
        auto c = ready(ProjectPath::untitled(), Mode::New);
        const auto nothing = [](const auto&) {};
        const QJsonObject bad =
            obj({{"on", str("l99")}, {"corner", QJsonArray{0, 0}}, {"size", QJsonArray{50, 30}}});
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QVERIFY(answersAll(*c));
        c->command(str("draw.rectangle"), bad, nothing);
        c->command(str("draw.rectangle"), bad, nothing);
        c->command(str("project.info"), {}, nothing);
        for (int i = 0; i < undos; ++i)
            c->undo(nothing);
        QVERIFY(answersAll(*c));
        QCOMPARE(objectsIn(*c), std::size_t(left));
    }

    // What changes nothing is no step for the host. The undo takes the last one that is, and the
    // redo of what was undone before is still there.
    void historyAroundWhatChangesNothing() {
        auto c = ready(ProjectPath::untitled(), Mode::New);
        const auto nothing = [](const auto&) {};
        const auto still = [&] {
            c->command(
                str("transform.move"), obj({{"objects", str("v1")}, {"by", QJsonArray{0, 0}}}),
                [](const auto& outcome) { QVERIFY(std::holds_alternative<QJsonObject>(outcome)); });
        };
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QVERIFY(answersAll(*c));
        c->command(str("project.info"), {}, nothing);
        still();
        c->undo(nothing);
        still();
        c->redo(nothing);
        c->undo(nothing);
        still();
        QVERIFY(answersAll(*c));
        QCOMPARE(objectsIn(*c), std::size_t(1));
        QCOMPARE(run(*c, "project.redo"), QString());
    }

    // Another program makes a step while something waits here. Whoever knows of the refusal sees
    // that step as the last one, whoever does not still means the refused one.
    void undoWithAStepOfAnother_data() {
        QTest::addColumn<bool>("isKnown");
        QTest::newRow("known") << true;
        QTest::newRow("not_known") << false;
    }
    void undoWithAStepOfAnother() {
        QFETCH(const bool, isKnown);
        makeFile("a.hbl");
        const auto path = ProjectPath::of(file("a.hbl"), ProjectPath::For::Existing).value();
        auto c = ready(path, Mode::Open);
        const auto nothing = [](const auto&) {};
        QCOMPARE(run(*c, "draw.rectangle", rectangle(100)), QString());
        auto agent = join(path);
        QVERIFY(agent);
        QVERIFY(until([&] { return objectsIn(*c) == 2; }));
        const auto refused = [&](bool& isAnswered) {
            c->command(str("draw.rectangle"),
                       obj({{"on", str("l99")},
                            {"corner", QJsonArray{0, 0}},
                            {"size", QJsonArray{50, 30}}}),
                       [&isAnswered](const auto&) { isAnswered = true; });
        };
        int left = 150;
        const auto slow = [&](int n) {
            for (int i = 0; i < n; ++i)
                c->command(str("project.info"), {}, [&](const auto&) { --left; });
        };
        bool isAnswered = false;
        if (isKnown)
            refused(isAnswered);
        slow(150);
        if (!isKnown)
            refused(isAnswered);
        c->command(str("project.info"), {}, nothing);
        const std::int64_t id = agent->sendCommand("draw.rectangle", rectangle(200));
        QVERIFY(until([&] { return objectsIn(*c) == 3 && c->seen() == c->view()->revision; }));
        QVERIFY(!isKnown || until([&] { return isAnswered; }));
        QCOMPARE(isAnswered, isKnown);
        QVERIFY(left > 0);
        c->undo(nothing);
        QVERIFY(answersAll(*c));
        QVERIFY(std::holds_alternative<QJsonObject>(agent->reply(id).outcome));
        QCOMPARE(objectsIn(*c), std::size_t(isKnown ? 2 : 3));
        agent.reset();
        QVERIFY(until([&] { return c->others().empty(); }));
    }

    // One undo more than there are steps is refused by the host. What waits directly behind it is
    // left out, and so is a redo a little further back. Nothing older comes back.
    void redoBehindOneUndoTooMany() {
        auto c = ready(ProjectPath::untitled(), Mode::New);
        const auto nothing = [](const auto&) {};
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        c->undo(nothing);
        QVERIFY(answersAll(*c));
        c->command(str("project.info"), {}, nothing);
        c->undo(nothing);
        c->undo(nothing);
        c->command(str("project.info"), {}, nothing);
        c->redo(nothing);
        QVERIFY(answersAll(*c));
        QCOMPARE(objectsIn(*c), std::size_t(1));
        c->redo(nothing);
        QVERIFY(answersAll(*c));
        QCOMPARE(objectsIn(*c), std::size_t(2));
        // Also directly behind it, in both directions.
        c->command(str("project.info"), {}, nothing);
        for (int i = 0; i < 3; ++i)
            c->undo(nothing);
        c->redo(nothing);
        QVERIFY(answersAll(*c));
        QCOMPARE(objectsIn(*c), std::size_t(1));
        c->command(str("project.info"), {}, nothing);
        for (int i = 0; i < 3; ++i)
            c->redo(nothing);
        c->undo(nothing);
        QVERIFY(answersAll(*c));
        QCOMPARE(objectsIn(*c), std::size_t(1));
    }

    // A refused question is no step, so both undos take back what they were meant for.
    void undoFurtherBehindARefusedQuestion() {
        auto c = ready(ProjectPath::untitled(), Mode::New);
        const auto nothing = [](const auto&) {};
        for (int i = 0; i < 3; ++i)
            QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QVERIFY(answersAll(*c));
        c->command(str("query.nodes"), obj({{"object", "v99"}}), nothing);
        c->undo(nothing);
        c->command(str("project.info"), {}, nothing);
        c->undo(nothing);
        QVERIFY(answersAll(*c));
        QCOMPARE(objectsIn(*c), std::size_t(1));
        // The same with a refused preview, and the undos directly behind it.
        c->preview(str("transform.move"), obj({{"objects", str("v99")}, {"by", QJsonArray{1, 0}}}),
                   nothing);
        c->undo(nothing);
        c->redo(nothing);
        c->redo(nothing);
        QVERIFY(answersAll(*c));
        QCOMPARE(objectsIn(*c), std::size_t(2));
    }

    // Nothing is asked for after it. An undo is meant for the refused step, and behind a new step
    // there was nothing to redo.
    void historyLastBehindARefusedStep_data() {
        QTest::addColumn<bool>("isBatch");
        QTest::addColumn<bool>("isUndo");
        QTest::newRow("draw_undo") << false << true;
        QTest::newRow("draw_redo") << false << false;
        QTest::newRow("batch_undo") << true << true;
        QTest::newRow("batch_redo") << true << false;
    }
    void historyLastBehindARefusedStep() {
        QFETCH(const bool, isBatch);
        QFETCH(const bool, isUndo);
        auto c = ready(ProjectPath::untitled(), Mode::New);
        const auto nothing = [](const auto&) {};
        for (int i = 0; i < 3; ++i)
            QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        c->undo(nothing);
        QVERIFY(answersAll(*c));
        int dropped = 0;
        int answered = 0;
        connect(c.get(), &ProjectClient::historyDropped, c.get(), [&] { ++dropped; });
        const QJsonObject bad =
            obj({{"on", str("l99")}, {"corner", QJsonArray{0, 0}}, {"size", QJsonArray{50, 30}}});
        const QString draw = str("draw.rectangle");
        if (isBatch)
            c->command(str("project.batch"),
                       obj({{"steps", QJsonArray{obj({{"name", draw}, {"args", bad}})}}}), nothing);
        else
            c->command(draw, bad, nothing);
        c->command(str("project.info"), {}, nothing);
        const auto reply = [&](const auto&) { ++answered; };
        isUndo ? c->undo(reply) : c->redo(reply);
        QVERIFY(until([&] { return dropped + answered > 0; }));
        QCOMPARE(dropped, 1);
        QVERIFY(answersAll(*c));
        QCOMPARE(objectsIn(*c), std::size_t(2));
    }

    // The first undo goes with the refused step. The next one is asked for when that is known.
    void undoAgainOnceTheRefusalIsKnown() {
        auto c = ready(ProjectPath::untitled(), Mode::New);
        const auto nothing = [](const auto&) {};
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QVERIFY(answersAll(*c));
        bool isRefused = false;
        int left = 100;
        c->command(
            str("draw.rectangle"),
            obj({{"on", str("l99")}, {"corner", QJsonArray{0, 0}}, {"size", QJsonArray{50, 30}}}),
            [&](const auto&) { isRefused = true; });
        c->undo(nothing);
        for (int i = 0; i < 100; ++i)
            c->command(str("project.info"), {}, [&](const auto&) { --left; });
        QVERIFY(until([&] { return isRefused; }));
        QVERIFY(left > 0);
        c->undo(nothing);
        QVERIFY(answersAll(*c));
        QCOMPARE(objectsIn(*c), std::size_t(1));
    }

    // ---- Review of ad2e3ea

    // Refused questions and previews, undos and redos with nothing to take, and what changes
    // nothing, before the first answer. None of them is in doubt, so all goes as if the person
    // had waited each time.
    void historyWithNothingInDoubt() {
        std::mt19937 random(19);
        const auto pick = [&](int n) { return std::uniform_int_distribution(0, n - 1)(random); };
        const auto nothing = [](const auto&) {};
        for (int run = 0; run < 12; ++run) {
            auto c = ready(ProjectPath::untitled(), Mode::New);
            int dropped = 0;
            connect(c.get(), &ProjectClient::historyDropped, c.get(), [&] { ++dropped; });
            std::vector<int> steps;
            std::vector<int> undone;
            std::map<int, QString> made;
            int last = 0;
            int emptyWanted = 0;
            int emptyGiven = 0;
            QString story;
            c->command(str("project.info"), {}, nothing);
            for (int i = 0, n = 6 + pick(14); i < n; ++i) {
                const int what = pick(12);
                if (what < 3) {
                    story += str("step ");
                    steps.push_back(++last);
                    undone.clear();
                    c->command(str("draw.rectangle"), rectangle(),
                               [&made, tag = last](const auto& outcome) {
                                   made[tag] = std::get<QJsonObject>(outcome)[str("created")]
                                                   .toArray()[0]
                                                   .toString();
                               });
                } else if (what == 3) {
                    story += str("refused-query ");
                    c->command(str("query.nodes"), obj({{"object", "v99999"}}), nothing);
                } else if (what == 4) {
                    story += str("refused-preview ");
                    c->preview(str("transform.move"),
                               obj({{"objects", str("v99999")}, {"by", QJsonArray{1, 0}}}),
                               nothing);
                } else {
                    const bool isUndo = what < 9;
                    story += isUndo ? str("undo ") : str("redo ");
                    std::vector<int>& from = isUndo ? steps : undone;
                    if (from.empty()) {
                        ++emptyWanted;
                    } else {
                        (isUndo ? undone : steps).push_back(from.back());
                        from.pop_back();
                    }
                    const auto reply = [&](const auto& outcome) {
                        const auto* error = std::get_if<proto::RpcError>(&outcome);
                        emptyGiven += error && error->code() == u"no_history" ? 1 : 0;
                    };
                    isUndo ? c->undo(reply) : c->redo(reply);
                }
            }
            QVERIFY(answersAll(*c));
            const QByteArray told = (str("Run %1: ").arg(run) + story).toUtf8();
            QVERIFY2(dropped == 0 && emptyGiven == emptyWanted, told.constData());
            for (const auto& [tag, id] : made)
                QVERIFY2((objectIn(c->view(), qPrintable(id)) != nullptr) ==
                             (std::ranges::find(steps, tag) != steps.end()),
                         told.constData());
        }
    }

    // In the window: the person hears once that there was nothing more, and the redo comes.
    void redoesBehindOneUndoTooMany() {
        Workshop shop(2);
        for (int i = 0; i < 20; ++i)
            shop.project().command(str("project.info"), {}, [](const auto&) {});
        for (int i = 0; i < 3; ++i)
            action(shop.window, "Undo")->trigger();
        action(shop.window, "Redo")->trigger();
        QVERIFY(shop.settles() && shop.settles());
        QCOMPARE(objectsIn(shop.project()), std::size_t(1));
        QCOMPARE(shop.messages, QStringList{str("Nothing to undo.")});
    }

    // An undo that finds nothing says nothing about what another program does meanwhile.
    void undoTooManyBeforeAStepOfAnother() {
        makeFile("a.hbl");
        const auto path = ProjectPath::of(file("a.hbl"), ProjectPath::For::Existing).value();
        auto c = ready(path, Mode::Open);
        auto agent = join(path);
        QVERIFY(agent);
        QVERIFY(until([&] { return c->others().size() == 1; }));
        QStringList codes;
        const auto reply = [&](const auto& outcome) {
            const auto* error = std::get_if<proto::RpcError>(&outcome);
            codes << (error ? error->code() : str("done"));
        };
        c->undo(reply);
        for (int i = 0; i < 50; ++i)
            c->command(str("project.info"), {}, [](const auto&) {});
        c->undo(reply);
        c->undo(reply);
        QVERIFY(until([&] { return !codes.isEmpty(); }));
        const std::size_t before = objectsIn(*c);
        const std::int64_t id = agent->sendCommand("draw.rectangle", rectangle(200));
        QVERIFY(answersAll(*c));
        QVERIFY(std::holds_alternative<QJsonObject>(agent->reply(id).outcome));
        QVERIFY2(codes == QStringList({str("no_history"), str("revision_conflict")}),
                 qPrintable(codes.join(u' ')));
        QCOMPARE(objectsIn(*c), before + 1);
        agent.reset();
        QVERIFY(until([&] { return c->others().empty(); }));
    }

    // The look for mistakes in a drawing changes nothing either, so an undo behind it is not in
    // doubt if it is refused.
    void undoBehindARefusedCheck() {
        auto c = ready(ProjectPath::untitled(), Mode::New);
        const auto nothing = [](const auto&) {};
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QVERIFY(answersAll(*c));
        bool isRefused = false;
        c->command(str("project.check"), obj({{"objects", str("v99")}}), [&](const auto& outcome) {
            isRefused = std::holds_alternative<proto::RpcError>(outcome);
        });
        c->undo(nothing);
        QVERIFY(answersAll(*c));
        QVERIFY(isRefused);
        QCOMPARE(objectsIn(*c), std::size_t(0));
    }

    // The person does not wait for a long check: they press Undo and close the panel.
    void undoWhileACheckIsClosed() {
        QList<std::pair<QByteArray, QLineF>> lines;
        for (int i = 0; i < 3300; ++i) // every box meets every other
            lines.append({"L", QLineF(10, 10 + 0.012 * i, 590, 350 + 0.012 * i)});
        write("long.dxf", dxf(4, lines));
        Workshop shop(0);
        QCOMPARE(run(shop.project(), "project.import",
                     obj({{"sheet", "s1"}, {"file", file("long.dxf")}})),
                 QString());
        QVERIFY(shop.settles());
        QVERIFY(draw(shop.window, 0, 400));
        QVERIFY(shop.settles());
        const std::size_t before = objectsIn(shop.project());
        action(shop.window, "Check Sheet")->trigger();
        QTest::qWait(20); // It is on its way.
        action(shop.window, "Undo")->trigger();
        QVERIFY(press(shop.window.findChild<CheckPanel*>(), "Close"));
        QVERIFY(shop.settles() && shop.settles());
        QCOMPARE(shop.messages, QStringList());
        QCOMPARE(objectsIn(shop.project()), before - 1);
    }

    // Nothing to redo, so what was typed behind it is as clear as before.
    void numbersBehindNothingToRedo() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.part<QComboBox>("unit").setCurrentIndex(0);
        action(shop.window, "Redo")->trigger();
        numbers.enter("byX", "10");
        for (int i = 0; i < 3; ++i)
            QVERIFY(shop.settles());
        QCOMPARE(shop.messages, QStringList{str("Nothing to redo.")});
        QCOMPARE(frameOf(shop, 0), str("20.00,10.00 70.00,40.00"));
    }

    // ---- Review of e45f18e

    // Nothing to redo, and behind it an order, a saving that waits for it, and an undo that waits
    // for both. The undo takes back the order and no more.
    void undoOfNumbersBehindNothingToRedo() {
        Workshop shop(1);
        savedOnce(shop);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.enter("byX", "10");
        QVERIFY(numbers.brings("20.00,10.00 70.00,40.00"));
        action(shop.window, "Redo")->trigger();
        numbers.enter("byX", "20");
        QVERIFY(action(shop.window, "Save")->isEnabled());
        action(shop.window, "Save")->trigger();
        action(shop.window, "Undo")->trigger();
        settleAll(shop);
        QCOMPARE(shop.messages, QStringList{str("Nothing to redo.")});
        QCOMPARE(frameOf(shop, 0), str("20.00,10.00 70.00,40.00"));
        action(shop.window, "Redo")->trigger();
        settleAll(shop);
        QCOMPARE(frameOf(shop, 0), str("40.00,10.00 90.00,40.00"));
        QCOMPARE(shop.messages.size(), 1);
    }

    void nodesBehindNothingToRedo() {
        Workshop shop(1);
        takeNodes(shop);
        shop.click({60, 40});
        action(shop.window, "Redo")->trigger();
        shop.key(Qt::Key_Delete);
        settleAll(shop);
        QCOMPARE(shop.messages, QStringList{str("Nothing to redo.")});
        QCOMPARE(Nodes::of(shop.project().view(), 0), str("10,10 60,10 10,40"));
    }

    // What was left out once is not told again with the next that finds nothing, nor the other
    // way round.
    void leftOutIsToldOnce() {
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.enter("byX", "10");
        QVERIFY(numbers.brings("20.00,10.00 70.00,40.00"));
        const QJsonObject move = obj({{"objects", str("v1")}, {"by", QJsonArray{100, 0}}});
        QVERIFY(shop.isDoneUnseen("transform.move", move));
        action(shop.window, "Undo")->trigger();
        numbers.enter("byX", "10");
        QVERIFY(numbers.brings("120.00,10.00 170.00,40.00"));
        const QString changed = str("Someone else changed the project meanwhile. Look at it, then "
                                    "try again.");
        const QString leftOut = str(" What was to follow was left out too.");
        const QString nothing = str("Nothing to redo.");
        QCOMPARE(std::exchange(shop.messages, {}), QStringList{changed + leftOut});
        action(shop.window, "Redo")->trigger();
        settleAll(shop);
        QCOMPARE(std::exchange(shop.messages, {}), QStringList{nothing});
        QVERIFY(shop.isDoneUnseen("transform.move", move));
        action(shop.window, "Undo")->trigger();
        settleAll(shop);
        QCOMPARE(std::exchange(shop.messages, {}), QStringList{changed});
        // A redo behind an undo that is refused still goes with it.
        QVERIFY(shop.isDoneUnseen("transform.move", move));
        action(shop.window, "Undo")->trigger();
        action(shop.window, "Redo")->trigger();
        numbers.enter("byX", "10");
        settleAll(shop);
        QCOMPARE(shop.messages, QStringList{changed + leftOut});
        QCOMPARE(frameOf(shop, 0), str("320.00,10.00 370.00,40.00"));
    }

    // A project from a file has nothing to undo, but something in it.
    void opened(Workshop& shop, const char* name) const {
        shop.agent.reset();
        // The window asks before it closes a project that others use.
        QVERIFY(until([&] { return shop.project().others().empty(); }));
        const auto closed = QPointer(shop.window.project(0));
        action(shop.window, "Close Project")->trigger();
        QVERIFY(until([&] { return !closed; }));
        shop.window.openProject(file(name));
        QVERIFY(shows(shop.window, 0));
        connect(shop.window.project(0), &ProjectTab::said, &shop.window,
                [&shop](const QString& message) { shop.messages << message; });
        shop.agent = join(ProjectPath::of(file(name), ProjectPath::For::Existing).value());
        QVERIFY(shop.agent);
    }

    // Numbers, undos, redos and savings before anything is answered, often more undos and redos
    // than there are steps. All goes as if the person had waited each time.
    void pressesWithNothingInDoubt() {
        std::mt19937 random(21);
        const auto pick = [&](int n) { return std::uniform_int_distribution(0, n - 1)(random); };
        for (int run = 0; run < 8; ++run) {
            Workshop shop(0);
            // Its own, as the one before is left with changes that are not saved.
            const QByteArray name = QByteArray::number(run) + ".hbl";
            makeFile(name.constData());
            opened(shop, name.constData());
            if (QTest::currentTestFailed())
                return;
            takeTool(shop);
            const Numbers numbers{shop};
            std::vector<int> steps;
            std::vector<int> undone;
            QStringList wanted;
            QString story;
            bool isAfterNumbers = false; // Undo would take them back instead, which is no step.
            for (int i = 0, n = 5 + pick(8); i < n; ++i) {
                const int what = pick(10);
                if (what < 3) {
                    const int by = 1 + pick(9);
                    story += str("%1 ").arg(by);
                    numbers.enter("byX", qPrintable(QString::number(by)));
                    steps.push_back(by);
                    undone.clear();
                    isAfterNumbers = true;
                } else if (what == 3 && action(shop.window, "Save")->isEnabled()) {
                    story += str("save ");
                    action(shop.window, "Save")->trigger();
                    isAfterNumbers = false;
                } else {
                    const bool isUndo = what < 7 && !isAfterNumbers;
                    story += isUndo ? str("undo ") : str("redo ");
                    std::vector<int>& from = isUndo ? steps : undone;
                    if (from.empty()) {
                        wanted << (isUndo ? str("Nothing to undo.") : str("Nothing to redo."));
                    } else {
                        (isUndo ? undone : steps).push_back(from.back());
                        from.pop_back();
                    }
                    action(shop.window, isUndo ? "Undo" : "Redo")->trigger();
                }
            }
            settleAll(shop);
            const int x = std::accumulate(steps.begin(), steps.end(), 10);
            // One that is known at once is told before those that the host is asked about.
            wanted.sort();
            shop.messages.sort();
            const QByteArray told = (str("Run %1: ").arg(run) + story + frameOf(shop, 0) + u' ' +
                                     shop.messages.join(u'|'))
                                        .toUtf8();
            QVERIFY2(frameOf(shop, 0) == str("%1.00,10.00 %2.00,40.00").arg(x).arg(x + 50),
                     told.constData());
            QVERIFY2(shop.messages == wanted, told.constData());
        }
    }

    // What docs/protocol.md says about an undo that waits while something before it is refused:
    // directly behind it, and with a selection in between, as from a click.
    void undoBehindWhatIsRefused_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QJsonObject>("args");
        QTest::addColumn<bool>("isPreview");
        QTest::addColumn<bool>("isBetween");
        QTest::addColumn<bool>("isLeftOut");
        const QJsonObject far = obj({{"objects", str("v99")}, {"by", QJsonArray{1, 0}}});
        for (const bool isBetween : {false, true}) {
            const auto row = [&](const char* what, const char* name, const QJsonObject& args,
                                 bool isLeftOut, bool isPreview = false) {
                QTest::newRow(qPrintable(str(what) + (isBetween ? str("_selection") : QString())))
                    << str(name) << args << isPreview << isBetween << isLeftOut;
            };
            row("step", "transform.move", far, true);
            row("dry_run", "transform.move", far, false, true);
            row("check", "project.check", obj({{"objects", str("v99")}}), false);
            row("query", "query.nodes", obj({{"object", str("v99")}}), false);
            row("nothing", "project.redo", {}, false);
            row("save", "project.save-as", obj({{"path", str("there.hbl")}}), true);
            row("export", "project.export", obj({{"sheet", str("s1")}, {"file", str("a.svg")}}),
                true);
        }
    }
    void undoBehindWhatIsRefused() {
        QFETCH(const QString, name);
        QFETCH(QJsonObject, args);
        QFETCH(const bool, isPreview);
        QFETCH(const bool, isBetween);
        QFETCH(const bool, isLeftOut);
        write("there.hbl", "mine");
        write("a.svg", "mine");
        for (const char* key : {"path", "file"})
            if (args.contains(str(key)))
                args[str(key)] = file(qPrintable(args[str(key)].toString()));
        auto c = ready(ProjectPath::untitled(), Mode::New);
        QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QVERIFY(answersAll(*c));
        const auto nothing = [](const auto&) {};
        QString code;
        const auto refused = [&](const auto& outcome) {
            const auto* error = std::get_if<proto::RpcError>(&outcome);
            code = error ? error->code() : str("done");
        };
        if (name == u"project.redo")
            c->redo(refused);
        else if (isPreview)
            c->preview(name, args, refused);
        else
            c->command(name, args, refused);
        if (isBetween)
            c->command(str("selection.set"), obj({{"ids", QJsonArray{str("v1")}}}), nothing);
        c->undo(nothing);
        QVERIFY(answersAll(*c));
        QVERIFY2(!code.isEmpty() && code != u"done", qPrintable(code));
        QCOMPARE(objectsIn(*c), std::size_t(isLeftOut ? 1 : 0));
    }

    // In the window: Save, a click on an object, and Undo, while the saving is on its way and then
    // refused. The person is asked whether to save, and that is about what they saw then.
    void undoBehindARefusedSaveAndAClick() {
        Workshop shop(2);
        savedOnce(shop);
        QCOMPARE(run(shop.project(), "transform.move",
                     obj({{"objects", str("v1")}, {"by", QJsonArray{0, 100}}})),
                 QString());
        QVERIFY(shop.settles());
        QFile f(file("w.hbl"));
        QVERIFY(f.open(QIODevice::Append) && f.write("x") == 1);
        f.close();
        action(shop.window, "Save")->trigger();
        shop.click({110, 25});
        action(shop.window, "Undo")->trigger();
        QVERIFY(press(question(shop.window), "Cancel"));
        settleAll(shop);
        QCOMPARE(shop.selected(), QStringList{str("v2")});
        QCOMPARE(frameOf(shop, 0), str("10.00,110.00 60.00,140.00"));
    }

    // ---- Review of dd58ed4

    // A saving that is refused, and behind it, before it is answered, s: a selection, d: a new
    // object, p: a preview, u: undo, r: redo. Then there are so many of the objects from before,
    // and new ones.
    void severalBehindARefusedSave_data() {
        QTest::addColumn<QString>("presses");
        QTest::addColumn<int>("old");
        QTest::addColumn<int>("drawn");
        QTest::addColumn<int>("dropped");
        const auto row = [](const char* presses, int old, int drawn, int dropped) {
            QTest::newRow(presses) << str(presses) << old << drawn << dropped;
        };
        row("susu", 3, 0, 2);
        row("sussur", 3, 0, 3);
        row("ssssu", 3, 0, 1);
        row("sr", 3, 0, 1);
        row("sudu", 3, 0, 1); // the last one is about the new object
        row("sud", 3, 1, 1);
        row("du", 3, 0, 0);
        row("duu", 3, 0, 1); // the second would take something from the state to be saved
        row("dusu", 3, 0, 1);
        row("ddsuuu", 3, 0, 1);
        row("dur", 3, 1, 0);
        row("duur", 3, 0, 2); // it would bring back what was to be undone, not the new object
        row("pu", 3, 0, 1);
        row("dpuu", 3, 0, 1);
    }
    void severalBehindARefusedSave() {
        QFETCH(const QString, presses);
        QFETCH(const int, old);
        QFETCH(const int, drawn);
        QFETCH(const int, dropped);
        for (const char* name : {"project.save-as", "project.export"}) {
            write("there.hbl", "mine");
            write("a.svg", "mine");
            auto c = ready(ProjectPath::untitled(), Mode::New);
            for (int i = 0; i < 4; ++i)
                QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
            const auto nothing = [](const auto&) {};
            c->undo(nothing); // so that there is one to redo
            QVERIFY(answersAll(*c));
            QCOMPARE(objectsIn(*c), std::size_t(3));
            bool isRefused = false;
            c->command(str(name),
                       str(name) == u"project.export"
                           ? obj({{"sheet", str("s1")}, {"file", file("a.svg")}})
                           : obj({{"path", file("there.hbl")}}),
                       [&](const auto& outcome) {
                           isRefused = std::holds_alternative<proto::RpcError>(outcome);
                       });
            int asked = 0;
            int answered = 0;
            const auto reply = [&](const auto&) { ++answered; };
            for (const QChar press : presses) {
                if (press == u's') {
                    c->command(str("selection.set"), obj({{"ids", QJsonArray{str("v1")}}}),
                               nothing);
                } else if (press == u'd') {
                    c->command(str("draw.rectangle"), rectangle(200), nothing);
                } else if (press == u'p') {
                    c->preview(str("draw.rectangle"), rectangle(200), nothing);
                } else {
                    ++asked;
                    press == u'u' ? c->undo(reply) : c->redo(reply);
                }
            }
            QVERIFY(answersAll(*c));
            QVERIFY(isRefused);
            const QByteArray told = str("%1: %2 objects, %3 of %4 dropped")
                                        .arg(str(name))
                                        .arg(objectsIn(*c))
                                        .arg(asked - answered)
                                        .arg(asked)
                                        .toUtf8();
            QVERIFY2(objectsIn(*c) == std::size_t(old + drawn), told.constData());
            QVERIFY2(asked - answered == dropped, told.constData());
            // Once all is answered, the next one is about what there is.
            QCOMPARE(run(*c, "project.undo", {}), QString());
            QVERIFY(answersAll(*c));
            QCOMPARE(objectsIn(*c), std::size_t(old + drawn - 1));
        }
    }
    // Behind a refused step only the undo that was about it goes. The next one, after a click, is
    // about the step before, and that is there.
    void clicksBehindARefusedStep() {
        auto c = ready(ProjectPath::untitled(), Mode::New);
        for (int i = 0; i < 3; ++i)
            QCOMPARE(run(*c, "draw.rectangle", rectangle()), QString());
        QVERIFY(answersAll(*c));
        const auto nothing = [](const auto&) {};
        bool isRefused = false;
        c->command(str("transform.move"), obj({{"objects", str("v99")}, {"by", QJsonArray{1, 1}}}),
                   [&](const auto& outcome) {
                       isRefused = std::holds_alternative<proto::RpcError>(outcome);
                   });
        int answered = 0;
        for (int i = 0; i < 2; ++i) {
            c->command(str("selection.set"), obj({{"ids", QJsonArray{str("v1")}}}), nothing);
            c->undo([&](const auto&) { ++answered; });
        }
        QVERIFY(answersAll(*c));
        QVERIFY(isRefused);
        QCOMPARE(answered, 1);
        QCOMPARE(objectsIn(*c), std::size_t(2));
    }

    // ---- Review of 78ca346

    // A refused saving among random drawings, undos, redos, clicks and previews. In front of it all
    // is carried out. Behind it only what is about a step that is newer than it.
    void anythingAroundARefusedSave() {
        write("there.hbl", "mine");
        std::mt19937 random(20261227);
        const auto pick = [&](int n) { return std::uniform_int_distribution(0, n - 1)(random); };
        const auto nothing = [](const auto&) {};
        int dropped = 0;
        for (int run = 0; run < 15; ++run) {
            auto c = ready(ProjectPath::untitled(), Mode::New);
            for (int i = 0; i < 4; ++i)
                QCOMPARE(WindowTest::run(*c, "draw.rectangle", rectangle()), QString());
            c->undo(nothing);
            QVERIFY(answersAll(*c));
            // Numbers of the steps, as the person sees them. What there is differs by what is
            // dropped.
            std::vector<int> made{0, 1, 2};
            std::vector<int> undone{3};
            std::set<int> there{0, 1, 2};
            int last = 3;
            int oldest = 0; // that the saving does not hold
            int answered = 0;
            int expected = 0;
            bool isRefused = false;
            QString story;
            const auto reply = [&](const auto&) { ++answered; };
            const int before = pick(4);
            for (int i = 0, n = before + 2 + pick(7); i < n; ++i) {
                if (i == before) {
                    c->command(str("project.save-as"), obj({{"path", file("there.hbl")}}),
                               [&](const auto& outcome) {
                                   isRefused = std::holds_alternative<proto::RpcError>(outcome);
                               });
                    oldest = last + 1;
                    story += u'S';
                }
                const int what = pick(9);
                if (what < 3) {
                    c->command(str("draw.rectangle"), rectangle(200), nothing);
                    made.push_back(++last);
                    there.insert(last);
                    undone.clear();
                    story += u'd';
                } else if (what < 7) {
                    const bool isUndo = what < 5;
                    std::vector<int>& from = isUndo ? made : undone;
                    if (from.empty())
                        continue;
                    const int step = from.back();
                    from.pop_back();
                    (isUndo ? undone : made).push_back(step);
                    if (step >= oldest) {
                        ++expected;
                        isUndo ? void(there.erase(step)) : void(there.insert(step));
                    } else {
                        ++dropped;
                    }
                    story += isUndo ? u'u' : u'r';
                    isUndo ? c->undo(reply) : c->redo(reply);
                } else if (what == 7) {
                    c->command(str("selection.set"), obj({{"ids", QJsonArray{str("v1")}}}),
                               nothing);
                    story += u's';
                } else {
                    c->preview(str("draw.rectangle"), rectangle(200), nothing);
                    story += u'p';
                }
            }
            QVERIFY(answersAll(*c));
            QVERIFY(isRefused);
            const QByteArray told = str("%1: %2 objects instead of %3, %4 answers instead of %5")
                                        .arg(story)
                                        .arg(objectsIn(*c))
                                        .arg(there.size())
                                        .arg(answered)
                                        .arg(expected)
                                        .toUtf8();
            QVERIFY2(objectsIn(*c) == there.size() && answered == expected, told.constData());
        }
        QVERIFY(dropped > 5);
    }

    // An order, and behind it anything of delete (d), undo (u) and redo (r), each with a save, all
    // before the first answer. Whether the order has something to do must not matter for the rest.
    void historyBehindAnOrder_data() {
        QTest::addColumn<QString>("presses");
        QTest::addColumn<bool>("isThere");
        for (const bool isForNothing : {true, false}) {
            const auto row = [&](const char* presses, bool isThere) {
                QTest::newRow(qPrintable(str(isForNothing ? "nothing " : "something ") +
                                         QString::fromLatin1(presses)))
                    << QString::fromLatin1(presses) << isThere;
            };
            row("du", true);
            row("dur", false);
            row("duu", true);
            row("duur", true); // the order comes back, not the deleting
            row("duurr", false);
            row("duuru", true);
            row("durur", false);
            row("ur", true);
            row("urd", false);
            row("urdu", true);
            row("ud", false);
            row("udu", true);
        }
    }
    void historyBehindAnOrder() {
        QFETCH(const QString, presses);
        QFETCH(const bool, isThere);
        const bool isForNothing = QByteArray(QTest::currentDataTag()).startsWith("nothing");
        Workshop shop(1);
        savedOnce(shop);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.part<QCheckBox>("proportional").setChecked(false);
        numbers.part<QComboBox>("unit").setCurrentIndex(0);
        numbers.enter("angle", "90");
        numbers.enter("width", isForNothing ? "30" : "90");
        shop.canvas().setFocus();
        for (const QChar press : presses) {
            action(shop.window, press == u'd'   ? "Delete"
                                : press == u'u' ? "Undo"
                                                : "Redo")
                ->trigger();
            action(shop.window, "Save")->trigger();
        }
        settleAll(shop);
        settleAll(shop);
        QVERIFY2(objectsIn(shop.project()) == std::size_t(isThere ? 1 : 0),
                 qPrintable(shop.messages.join(u'|')));
        // What was there before the order is never taken back.
        if (isThere)
            QVERIFY2(frameOf(shop, 0) != str("10.00,10.00 60.00,40.00"),
                     qPrintable(frameOf(shop, 0)));
    }

    // A node that another outline touches. The same clicks have to choose the same, however fast
    // they come.
    void clicksANodeThatAnotherTouches_data() {
        QTest::addColumn<bool>("isSlow");
        QTest::newRow("slow") << true;
        QTest::newRow("at once") << false;
    }
    void clicksANodeThatAnotherTouches() {
        QFETCH(const bool, isSlow);
        Workshop shop(1);
        rectangleAt(shop, {100, 100}, 50, 30); // the one whose node is clicked
        rectangleAt(shop, {150, 130}, 50, 30); // in front, and touches it at 150,130
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({125, 100});
        if (isSlow)
            settleAll(shop);
        shop.click({150, 130});
        settleAll(shop);
        QVERIFY(nodes.field("x").isEnabled());
        QVERIFY(nodes.isAt("150", "130"));
        shop.key(Qt::Key_Delete);
        settleAll(shop);
        QCOMPARE(Nodes::of(shop.project().view(), 1), str("100,100 150,100 100,130"));
        QCOMPARE(Nodes::of(shop.project().view(), 2), str("150,130 200,130 200,160 150,160"));
    }

    // The button is up before the answer is there. What comes of it is what a slow drag gives.
    void dragsANodeAndLetsGoAtOnce_data() {
        QTest::addColumn<QPoint>("from");
        QTest::addColumn<QPoint>("to");
        QTest::addColumn<bool>("isSnapping");
        QTest::addColumn<bool>("isMoving");
        QTest::newRow("a node") << QPoint(160, 40) << QPoint(170, 70) << false << true;
        QTest::newRow("a node to one of another")
            << QPoint(160, 40) << QPoint(61, 41) << true << true;
        QTest::newRow("a segment") << QPoint(135, 40) << QPoint(140, 60) << false << true;
        QTest::newRow("a frame") << QPoint(150, 60) << QPoint(170, 30) << false << false;
    }
    void dragsANodeAndLetsGoAtOnce() {
        QFETCH(QPoint, from);
        QFETCH(QPoint, to);
        QFETCH(bool, isSnapping);
        QFETCH(bool, isMoving);
        QStringList made;
        for (const bool isSlow : {true, false}) {
            Workshop shop(2);
            takeNodes(shop);
            shop.canvas().setSnapping(isSnapping);
            shop.click({135, 10});
            if (isSlow)
                settleAll(shop);
            shop.press({double(from.x()), double(from.y())});
            shop.go({(from.x() + to.x()) / 2.0, (from.y() + to.y()) / 2.0});
            shop.go({double(to.x()), double(to.y())});
            shop.release({double(to.x()), double(to.y())});
            settleAll(shop);
            QCOMPARE(Nodes::of(shop.project().view(), 0), str("10,10 60,10 60,40 10,40"));
            // What is chosen now goes too.
            const QString moved = Nodes::of(shop.project().view(), 1);
            shop.canvas().setFocus();
            shop.key(Qt::Key_Delete);
            settleAll(shop);
            made << moved + str(" then ") + Nodes::of(shop.project().view(), 1);
            QCOMPARE(shop.messages, QStringList{});
        }
        QCOMPARE(made[1], made[0]);
        // The frame moves nothing, and all of them choose something.
        const QString whole = str("110,10 160,10 160,40 110,40");
        const QStringList slow = made[0].split(str(" then "));
        QCOMPARE(slow[0] != whole, isMoving);
        QVERIFY2(slow[1] != slow[0], qPrintable(made[0]));
    }

    // The click on the node is followed by anything else before the answer.
    void clicksANodeAtOnceAndThen_data() {
        QTest::addColumn<bool>("isSlow");
        QTest::addColumn<QString>("then");
        QTest::addColumn<QString>("first");
        QTest::addColumn<QString>("second");
        const QString whole1 = str("10,10 60,10 60,40 10,40");
        const QString whole2 = str("110,10 160,10 160,40 110,40");
        const QString cut2 = str("110,10 160,10 110,40");
        for (const bool isSlow : {true, false}) {
            const auto row = [&](const char* name) -> QTestData& {
                return QTest::newRow(qPrintable(str(isSlow ? "slowly: " : "at once: ") + str(name)))
                       << isSlow;
            };
            row("delete, save") << str("ds") << whole1 << cut2;
            row("delete, save, undo") << str("dsu") << whole1 << whole2;
            row("delete, save, undo, redo") << str("dsur") << whole1 << cut2;
            // The undo brings the node back, but does not choose it.
            row("delete twice") << str("dsuds") << whole1 << whole2;
            row("away") << str("1ds") << whole1 << whole2;
        }
    }
    void clicksANodeAtOnceAndThen() {
        QFETCH(const bool, isSlow);
        QFETCH(const QString, then);
        QFETCH(const QString, first);
        QFETCH(const QString, second);
        Workshop shop(2);
        savedOnce(shop);
        takeNodes(shop);
        shop.click({135, 10});
        if (isSlow)
            settleAll(shop);
        shop.click({160, 40});
        for (const QChar press : then) {
            if (press == u'1')
                shop.click({35, 10}); // the first object, none of whose nodes is chosen
            else
                action(shop.window, press == u'd'   ? "Delete"
                                    : press == u's' ? "Save"
                                    : press == u'u' ? "Undo"
                                                    : "Redo")
                    ->trigger();
            if (isSlow)
                settleAll(shop);
        }
        settleAll(shop);
        settleAll(shop);
        QCOMPARE(objectsIn(shop.project()), std::size_t(2));
        QCOMPARE(Nodes::of(shop.project().view(), 0), first);
        QCOMPARE(Nodes::of(shop.project().view(), 1), second);
    }

    // ---- Review of 6ee782e

    // An object is clicked, and before the host has said whether it has nodes, another one, or also
    // a node of that. What is chosen in the end must not depend on how fast the clicks come.
    void clicksOneAfterAnotherAtOnce_data() {
        QTest::addColumn<bool>("isSlow");
        QTest::addColumn<QString>("between");
        QTest::addColumn<bool>("hasNode");
        for (const bool isSlow : {true, false})
            for (const char* between : {"path", "group", "gone"})
                for (const bool hasNode : {false, true})
                    QTest::newRow(qPrintable(str(isSlow ? "slowly, " : "at once, ") + str(between) +
                                             str(hasNode ? ", node" : "")))
                        << isSlow << str(between) << hasNode;
    }
    void clicksOneAfterAnotherAtOnce() {
        QFETCH(const bool, isSlow);
        QFETCH(const QString, between);
        QFETCH(const bool, hasNode);
        Workshop shop(3);
        rectangleAt(shop, {10, 100}, 50, 30);
        savedOnce(shop);
        if (between == u"group")
            QVERIFY(doneAt(shop.agent->command("arrange.group", obj({{"objects", str("v2 v3")}}))) >
                    0);
        QVERIFY(shop.settles());
        takeNodes(shop);
        const auto& all = shop.canvas().view()->sheets[0].layers[0].drawables;
        const doc::Id second = all[1]->id;
        const doc::Id last = all.back()->id;
        if (between == u"gone")
            QVERIFY(shop.isDoneUnseen("arrange.delete", obj({{"objects", second}})));
        const auto click = [&](geom::Vec2 point) {
            shop.click(point);
            if (isSlow)
                settleAll(shop);
        };
        click({135, 10});
        click({35, 100});
        if (hasNode)
            click({60, 130});
        settleAll(shop);
        QVERIFY2(isSelected(shop, {last}), qPrintable(shop.selected().join(u' ')));
        QCOMPARE(Nodes{shop}.field("x").isEnabled(), hasNode);
        if (hasNode)
            QVERIFY(Nodes{shop}.isAt("60", "130"));
    }

    // The same with a delete behind it, before the first answer.
    void clicksOneAfterAnotherAndDeletes() {
        Workshop shop(3);
        savedOnce(shop);
        takeNodes(shop);
        shop.click({135, 10});
        shop.click({235, 10});
        shop.click({260, 40});
        action(shop.window, "Delete")->trigger();
        action(shop.window, "Save")->trigger();
        settleAll(shop);
        settleAll(shop);
        const auto of = [&](std::size_t i) { return Nodes::of(shop.project().view(), i); };
        QCOMPARE(shop.messages.join(u'|'), QString());
        QCOMPARE(objectsIn(shop.project()), std::size_t(3));
        QCOMPARE(of(0), str("10,10 60,10 60,40 10,40"));
        QCOMPARE(of(1), str("110,10 160,10 160,40 110,40"));
        QCOMPARE(of(2), str("210,10 260,10 210,40"));
    }

    // ---- Review of 018e443

    static void drag(Workshop& shop, geom::Vec2 from, geom::Vec2 to,
                     Qt::KeyboardModifiers keys = {}) {
        const auto send = [&](QEvent::Type type, geom::Vec2 point, Qt::MouseButton button,
                              Qt::MouseButtons buttons) {
            const QPointF at = shop.at(point);
            QMouseEvent event(type, at, shop.canvas().mapToGlobal(at), button, buttons, keys);
            QCoreApplication::sendEvent(&shop.canvas(), &event);
        };
        send(QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
        send(QEvent::MouseMove, (from + to) * 0.5, Qt::NoButton, Qt::LeftButton);
        send(QEvent::MouseMove, to, Qt::NoButton, Qt::LeftButton);
        send(QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
    }

    // Any gestures on an object that was just clicked must end as they do when made slowly. In
    // three tests, as all of it takes minutes.
    static void addSteps(bool isSnapping) {
        QTest::addColumn<QString>("steps");
        QTest::addColumn<bool>("isGroup");
        QTest::addColumn<bool>("isSnapping");
        // Left out, as they differ for a click and Delete just the same: Redo behind the Undo of
        // something that still waited, and a click on another object, which gives up what waits.
        for (const char* steps :
             {"BN",   "BNs", "BNu", "BNsu", "BNd", "BNM",  "BNMu", "BNO",  "BNOuu", "BnM",  "Bnd",
              "BnFd", "BF",  "BFd", "BFs",  "BFu", "BFsu", "BFN",  "BFNu", "BNF",   "BNFu", "BFC",
              "Bc",   "Bcu", "BnN", "BEd",  "BEu", "BCN",  "BCNu", "BK",   "BKFu"})
            QTest::newRow(steps) << str(steps) << false << isSnapping;
    }
    void actsOnAnotherAtOnce_data() { addSteps(false); }
    void actsOnAnotherAtOnce() { actsAsWhenSlow(); }
    void actsOnAnotherWhileSnapping_data() { addSteps(true); }
    void actsOnAnotherWhileSnapping() { actsAsWhenSlow(); }
    void withdrawsTheLastOnAnother_data() {
        QTest::addColumn<QString>("steps");
        QTest::addColumn<bool>("isGroup");
        QTest::addColumn<bool>("isSnapping");
        // The last of several drags is withdrawn, and the ones before it still wait. Left out is an
        // Undo right behind a drag and a frame, as that withdraws the frame.
        for (const char* steps :
             {"BNuN",    "BNuF", "BNuFu", "BNuO",  "BNOuO", "BNOuOu", "BNOuOs", "BNOuuN",
              "BNOuuFu", "BNFO", "BNFuN", "BNFOu", "BNsO",  "BNsFu",  "BG",     "BGu",
              "BGN",     "BNG",  "BNGs",  "BNuG",  "BNuGu", "BNGO",   "BNOuG",  "BNOuM"})
            QTest::newRow(steps) << str(steps) << false << false;
        for (const char* steps : {"BF", "BFs", "BFu"})
            QTest::newRow(qPrintable(str("group: ") + str(steps))) << str(steps) << true << false;
    }
    void withdrawsTheLastOnAnother() { actsAsWhenSlow(); }

private:
    // Not a test of its own.
    void actsAsWhenSlow() {
        QFETCH(const QString, steps);
        QFETCH(const bool, isGroup);
        QFETCH(const bool, isSnapping);
        QStringList made;
        for (const bool isSlow : {true, false}) {
            Workshop shop(3);
            QCOMPARE(run(shop.project(), "project.save-as",
                         obj({{"path", file(isSlow ? "slow.hbl" : "quick.hbl")}})),
                     QString());
            if (isGroup)
                QVERIFY(doneAt(shop.agent->command("arrange.group",
                                                   obj({{"objects", str("v2 v3")}}))) > 0);
            QVERIFY(shop.settles());
            takeNodes(shop);
            shop.canvas().setSnapping(isSnapping);
            for (const QChar step : steps) {
                switch (step.toLatin1()) {
                case 'A':
                    shop.click({35, 10});
                    break;
                case 'B':
                    shop.click({135, 10});
                    break;
                case 'C':
                    shop.click({235, 10});
                    break;
                case 'K':
                    shop.click({160, 40});
                    break;
                case 'N':
                    drag(shop, {160, 40}, {170, 70});
                    break;
                case 'O':
                    drag(shop, {170, 70}, {180, 60});
                    break;
                case 'M':
                    drag(shop, {110, 40}, {100, 60});
                    break;
                case 'n':
                    drag(shop, {160, 40}, {170, 70}, Qt::ShiftModifier);
                    break;
                case 'c':
                    drag(shop, {160, 40}, {61, 41}, Qt::ControlModifier);
                    break;
                case 'E':
                    drag(shop, {135, 40}, {140, 60});
                    break; // a segment
                case 'F':
                    drag(shop, {150, 60}, {170, 30});
                    break; // a frame, or a segment that N has put there
                case 'G':
                    drag(shop, {180, 80}, {150, 50});
                    break; // a frame, also behind N
                case 'd':
                    action(shop.window, "Delete")->trigger();
                    break;
                case 's':
                    action(shop.window, "Save")->trigger();
                    break;
                case 'u':
                    action(shop.window, "Undo")->trigger();
                    break;
                case 'r':
                    action(shop.window, "Redo")->trigger();
                    break;
                default:
                    QFAIL("Unknown step");
                }
                if (isSlow)
                    settleAll(shop);
            }
            settleAll(shop);
            settleAll(shop);
            QStringList now;
            for (std::size_t i = 0; i < objectsIn(shop.project()); ++i)
                now << Nodes::of(shop.project().view(), i);
            now << shop.selected().join(u' ') << shop.messages.join(u'/');
            // What is chosen in the end.
            now << (Nodes{shop}.field("x").isEnabled()
                        ? Nodes{shop}.field("x").text() + str(";") + Nodes{shop}.field("y").text()
                        : str("no node"));
            made << now.join(str(" | "));
        }
        QCOMPARE(made[1], made[0]);
    }

private slots:
    // A late drag that was given up, by taking another object or by leaving the tool, must not make
    // an order of the frame that follows: the Undo behind that would be lost.
    void undoesBehindAFrameAfterADragWasGivenUp_data() {
        QTest::addColumn<bool>("isToolLeft");
        QTest::newRow("another object") << false;
        QTest::newRow("tool left") << true;
    }
    void undoesBehindAFrameAfterADragWasGivenUp() {
        QFETCH(const bool, isToolLeft);
        Workshop shop(3);
        QVERIFY(shop.settles());
        takeNodes(shop);
        shop.click({135, 10});
        drag(shop, {160, 40}, {170, 70});
        if (isToolLeft) {
            shop.key(Qt::Key_Escape);
            takeNodes(shop);
        }
        shop.click({235, 10});
        drag(shop, {250, 60}, {270, 30}); // a frame
        action(shop.window, "Undo")->trigger();
        settleAll(shop);
        settleAll(shop);
        QCOMPARE(shop.messages,
                 QStringList{str("What was still waiting to be done was left out.")});
        QCOMPARE(objectsIn(shop.project()), std::size_t(2)); // the last one was drawn last
        QCOMPARE(Nodes::of(shop.project().view(), 1), str("110,10 160,10 160,40 110,40"));
    }

    // The first side is clicked where a move has put it that is refused then, as the layer has been
    // locked. Another side of the object is there now, and nobody has clicked that.
    void sideOfAMoveThatIsRefused() {
        Workshop shop(0);
        rectangleAt(shop, {100, 100}, 10, 60);
        const QString id = shop.canvas().view()->sheets[0].layers[0].drawables[0]->id;
        shop.click({105, 100});
        QVERIFY(isSelected(shop, {id}));
        action(shop.window, "T-Bones...")->trigger();
        Below{shop}.number().setText(str("1"));
        QVERIFY(shop.settles());
        const QString layer = layerIds(shop)[0];
        QVERIFY(shop.isDoneUnseen("layer.lock", obj({{"id", layer}, {"locked", true}})));
        shop.key(Qt::Key_Right, Qt::ShiftModifier);
        const double by =
            shop.canvas().view()->sheets[0].layers[0].drawables[0]->contours[0].bounds().min.x -
            100.0;
        shop.click({100 + by, 130}); // the left side, where the right one was
        QCOMPARE(shop.canvas().marks().sides.size(), std::size_t(1));
        settleAll(shop);
        QVERIFY2(shop.messages.contains(
                     str("The side that was clicked first has changed. Click it again.")),
                 qPrintable(shop.messages.join(u'|')));
        QVERIFY(shop.isDoneUnseen("layer.lock", obj({{"id", layer}, {"locked", false}})));
        settleAll(shop);
        shop.messages.clear();
        shop.click({105, 100}); // the lower side, now the first one
        settleAll(shop);
        QCOMPARE(segmentsOf(shop, 0), std::size_t(4));
        QCOMPARE(shop.messages, QStringList{});
    }

    // A corner that waits goes by the number it was clicked with. What is wrong with the number is
    // said at the next click.
    void cornersKeepTheNumberTheyWereClickedWith() {
        Workshop shop(1);
        savedOnce(shop);
        action(shop.window, "Round Corners...")->trigger();
        Below{shop}.number().setText(str("3"));
        shop.click({10, 10});
        shop.click({60, 40});
        Below{shop}.number().setText(str("x"));
        settleAll(shop);
        QCOMPARE(shop.messages.count(str("Corners changed: 1.")), 2);
        QCOMPARE(segmentsOf(shop, 0), std::size_t(6));
        const double corner = 6.0 - 1.5 * std::numbers::pi; // what one with 3 takes away
        QVERIFY(std::abs(lengthOf(shop) - (160.0 - 2 * corner)) < 1e-9);
        shop.messages.clear();
        shop.click({60, 10});
        settleAll(shop);
        QCOMPARE(shop.messages, QStringList{str("This needs a number above 0.")});
        QCOMPARE(segmentsOf(shop, 0), std::size_t(6));
    }

    // Outlines of one curve and one line, clicked in both orders. The corner has two ends of
    // sides, and the bone sticks out of the one that was clicked first.
    void tBonesOfOneCorner_data() {
        QTest::addColumn<bool>("isLineToo");
        QTest::addColumn<bool>("isOtherWay");
        QTest::newRow("loop") << false << false;
        QTest::newRow("loop, other way") << false << true;
        QTest::newRow("drop") << true << false;
        QTest::newRow("drop, other way") << true << true;
    }
    void tBonesOfOneCorner() {
        QFETCH(const bool, isLineToo);
        QFETCH(const bool, isOtherWay);
        Workshop shop(0);
        // A drop with its tip at 100,100, open to the right. With the line it is longer below.
        const QJsonArray points = isLineToo
                                      ? QJsonArray{QJsonArray{160, 100}, QJsonArray{260, 100},
                                                   QJsonArray{100, 260}, QJsonArray{100, 100}}
                                      : QJsonArray{QJsonArray{100, 100}, QJsonArray{260, 100},
                                                   QJsonArray{100, 260}, QJsonArray{100, 100}};
        QCOMPARE(run(shop.project(), "draw.curve",
                     obj({{"on", layerIds(shop)[0]}, {"points", points}, {"closed", true}})),
                 QString());
        QVERIFY(until([&] { return objectsIn(shop.project()) == 1; }));
        QVERIFY(shop.settles());
        const geom::Contour before = contoursOf(shop, 0)[0];
        const geom::Segment& curve = before.segments()[0];
        const geom::Vec2 low = isLineToo ? geom::Vec2{120, 100} : curve.pointAt(0.1);
        const geom::Vec2 high = curve.pointAt(0.9);
        action(shop.window, "T-Bones...")->trigger();
        Below{shop}.number().setText(str("3"));
        shop.click(isOtherWay ? high : low);
        QCOMPARE(shop.canvas().marks().sides.size(), std::size_t(1));
        shop.click(isOtherWay ? low : high);
        settleAll(shop);
        QCOMPARE(shop.messages, QStringList{str("Corners changed: 1.")});
        const geom::Bounds box = contoursOf(shop, 0)[0].bounds();
        // The lower side runs along x, the upper one along y.
        if (isOtherWay) {
            QVERIFY(box.min.x < 98.0);
            QVERIFY(box.min.y > 99.0);
        } else {
            QVERIFY(box.min.y < 98.0);
            QVERIFY(box.min.x > 99.0);
        }
    }

    // ---- Closing with something unfinished

    // Whether the project is alone with this window, with nothing unsaved, and its host stopped.
    static bool isHeld(Workshop& shop, std::optional<Process>& host) {
        if (!shop.settles())
            return false;
        shop.agent.reset(); // or it would be asked about
        if (!until([&] { return shop.project().others().empty(); }))
            return false;
        host.emplace(pidOf(shop.project().path()));
        return host->hold();
    }

    // What could not be written is not passed over because the project closes next.
    void closesRightAfterARefusedFile_data() {
        QTest::addColumn<QString>("entry");
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("says");
        QTest::newRow("save as, exists") << str("Save As...") << str("b.hbl") << str("b.hbl");
        QTest::newRow("save as, no folder")
            << str("Save As...") << str("none/b.hbl") << str("was not saved");
        QTest::newRow("export, exists") << str("Export Sheet...") << str("b.svg") << str("b.svg");
        QTest::newRow("export, no folder")
            << str("Export Sheet...") << str("none/b.svg") << str("was not exported");
    }
    void closesRightAfterARefusedFile() {
        QFETCH(const QString, entry);
        QFETCH(const QString, name);
        QFETCH(const QString, says);
        write("b.hbl", "mine");
        write("b.svg", "mine");
        Workshop shop(1);
        savedOnce(shop);
        std::optional<Process> host;
        QVERIFY(isHeld(shop, host));
        action(shop.window, qPrintable(entry))->trigger();
        QVERIFY(chooseFile(shop.window, file(qPrintable(name))));
        action(shop.window, "Close Project")->trigger();
        QVERIFY(host->goOn());
        QTest::qWait(1500);
        QCOMPARE(shop.window.projectCount(), 1);
        const QMessageBox* box = question(shop.window);
        QVERIFY(box);
        QVERIFY2(box->text().contains(says), qPrintable(box->text()));
    }

    // A question about a save is still there after the second that closing waits.
    void aQuestionOutlastsThePatience() {
        makeFile("a.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0) && draw(window, 0));
        write("a.hbl", "of somebody else");
        auto& c = const_cast<ProjectClient&>(window.project(0)->client());
        action(window, "Save")->trigger();
        c.command(str("test.slow"), obj({{"ms", 4000}}), {});
        action(window, "Close Project")->trigger();
        QMessageBox* box = question(window);
        QVERIFY(box);
        QVERIFY2(box->text().contains(str("changed by another program")), qPrintable(box->text()));
        QTest::qWait(1500);
        box = question(window);
        QVERIFY(box);
        QVERIFY2(box->text().contains(str("changed by another program")), qPrintable(box->text()));
    }

    // Somebody gave the export up, not closing. So the project stays, and nothing is asked.
    void aCancelledExportKeepsItOpen() {
        makeFile("a.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0));
        auto& c = const_cast<ProjectClient&>(window.project(0)->client());
        c.command(str("test.slow"), obj({{"ms", 500}}), {});
        action(window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(window, file("given-up.svg")));
        action(window, "Close Project")->trigger();
        QTest::qWait(2000);
        QCOMPARE(window.projectCount(), 1);
        QCOMPARE(c.state(), ProjectClient::State::Ready);
        for (const QMessageBox* box : window.findChildren<QMessageBox*>())
            QVERIFY2(!box->text().contains(str("before closing")), qPrintable(box->text()));
        QVERIFY(!QFile::exists(file("given-up.svg")));
        // Closing can be asked for again.
        qDeleteAll(window.findChildren<QMessageBox*>());
        action(window, "Close Project")->trigger();
        QVERIFY(press(question(window), "Don't Save"));
        QVERIFY(until([&] { return window.projectCount() == 0; }));
    }

    // The answer about the save is on its way when closing is asked for after all. Then that one
    // counts, and no question of closing takes its place.
    void aRefusedSaveCrossesTheClose() {
        makeFile("a.hbl");
        write("b.hbl", "mine");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0));
        auto& c = const_cast<ProjectClient&>(window.project(0)->client());
        c.command(str("test.slow"), obj({{"ms", 1600}}), {});
        action(window, "Save As...")->trigger();
        QVERIFY(chooseFile(window, file("b.hbl")));
        action(window, "Close Project")->trigger();
        QMessageBox* box = question(window);
        QVERIFY(box && box->text().contains(str("not finished yet")));
        QThread::msleep(1500); // the window does not hear the answer
        QVERIFY(press(box, "Close Without Waiting"));
        QCOMPARE(c.state(), ProjectClient::State::Closing);
        QTest::qWait(1000);
        const auto boxes = window.findChildren<QMessageBox*>();
        QCOMPARE(boxes.size(), 1);
        QVERIFY2(boxes.front()->text().contains(str("b.hbl")), qPrintable(boxes.front()->text()));
        QCOMPARE(window.projectCount(), 1);
        QVERIFY(press(boxes.front(), "Cancel"));
        QTest::qWait(100);
        QCOMPARE(window.projectCount(), 1);
        action(window, "Close Project")->trigger();
        QVERIFY(press(question(window), "Don't Save"));
        QVERIFY(until([&] { return window.projectCount() == 0; }));
    }

    // What says that a file was not written comes in place of the question about closing.
    void theQuestionGoesWithARefusedFile() {
        makeFile("a.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0));
        auto& c = const_cast<ProjectClient&>(window.project(0)->client());
        c.command(str("test.slow"), obj({{"ms", 2000}}), {});
        action(window, "Save As...")->trigger();
        QVERIFY(chooseFile(window, file("none/c.hbl")));
        action(window, "Close Project")->trigger();
        const QMessageBox* box = question(window);
        QVERIFY(box && box->text().contains(str("not finished yet")));
        QTest::qWait(2000);
        const auto boxes = window.findChildren<QMessageBox*>();
        QCOMPARE(boxes.size(), 1);
        QVERIFY2(boxes.front()->text().contains(str("was not saved")),
                 qPrintable(boxes.front()->text()));
        QCOMPARE(window.projectCount(), 1);
    }

    // Nor does the dialog that asks where to save before closing outlast it. What is chosen there
    // would close the project after all.
    void theFileDialogGoesWithARefusedExport() {
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.newProject({600, 400});
        QVERIFY(shows(window, 0) && draw(window, 0));
        auto& c = const_cast<ProjectClient&>(window.project(0)->client());
        c.command(str("test.slow"), obj({{"ms", 3000}}), {});
        action(window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(window, file("none/c.svg")));
        action(window, "Close Project")->trigger();
        QVERIFY(press(question(window), "Close Without Waiting"));
        QVERIFY(press(question(window), "Save"));
        QVERIFY(until([&] { return window.findChild<QFileDialog*>(); }));
        QVERIFY(until([&] {
            const QMessageBox* box = question(window);
            return box && box->text().contains(str("was not exported"));
        }));
        QVERIFY(until([&] { return !window.findChild<QFileDialog*>(); }));
        QCOMPARE(window.projectCount(), 1);
    }

    // The answers about an export and about closing are both on their way. The first one keeps the
    // project open, so the second one asks nothing.
    void aRefusedExportCrossesTheClose() {
        makeFile("a.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0) && draw(window, 0));
        auto& c = const_cast<ProjectClient&>(window.project(0)->client());
        action(window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(window, file("none/slow.svg")));
        action(window, "Close Project")->trigger();
        QMessageBox* box = question(window);
        QVERIFY(box && box->text().contains(str("not finished yet")));
        QThread::msleep(1500); // the window does not hear the answer
        QVERIFY(press(box, "Close Without Waiting"));
        QCOMPARE(c.state(), ProjectClient::State::Closing);
        QVERIFY(until([&] { return c.state() == ProjectClient::State::Ready; }));
        QTest::qWait(300);
        const auto boxes = window.findChildren<QMessageBox*>();
        QCOMPARE(boxes.size(), 1);
        QVERIFY2(boxes.front()->text().contains(str("was not exported")),
                 qPrintable(boxes.front()->text()));
        QCOMPARE(window.projectCount(), 1);
    }

    // The save that closing asked for comes after an export that was refused. It is done, but the
    // project stays open.
    void aSaveOfClosingAfterARefusedExport() {
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.newProject({600, 400});
        QVERIFY(shows(window, 0) && draw(window, 0));
        auto& c = const_cast<ProjectClient&>(window.project(0)->client());
        c.command(str("test.slow"), obj({{"ms", 3000}}), {});
        action(window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(window, file("none/c.svg")));
        action(window, "Close Project")->trigger();
        QVERIFY(press(question(window), "Close Without Waiting"));
        QVERIFY(press(question(window), "Save"));
        QVERIFY(chooseFile(window, file("n.hbl")));
        QVERIFY(!QFile::exists(file("n.hbl")));
        QVERIFY(until([&] { return QFile::exists(file("n.hbl")); }));
        QTest::qWait(500);
        QCOMPARE(window.projectCount(), 1);
        QCOMPARE(c.state(), ProjectClient::State::Ready);
    }

    // The question about what is unfinished makes room for one about a save, and then closing can
    // still be asked for.
    void aRefusedSaveDuringTheQuestion() {
        makeFile("a.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0) && draw(window, 0));
        write("a.hbl", "of somebody else");
        auto& c = const_cast<ProjectClient&>(window.project(0)->client());
        c.command(str("test.slow"), obj({{"ms", 2000}}), {});
        action(window, "Save")->trigger();
        c.command(str("test.slow"), obj({{"ms", 60000}}), {});
        action(window, "Close Project")->trigger();
        QMessageBox* box = question(window);
        QVERIFY(box && box->text().contains(str("not finished yet")));
        QVERIFY(until([&] {
            const auto boxes = window.findChildren<QMessageBox*>();
            return boxes.size() == 1 &&
                   boxes.front()->text().contains(str("changed by another program"));
        }));
        QVERIFY(press(question(window), "Cancel"));
        QTest::qWait(100);
        // The long one goes on, and the person closes again.
        action(window, "Close Project")->trigger();
        QTest::qWait(1500);
        const auto boxes = window.findChildren<QMessageBox*>();
        QCOMPARE(boxes.size(), 1);
        QVERIFY(boxes.front()->text().contains(str("not finished yet")));
        QVERIFY(press(boxes.front(), "Close Without Waiting"));
        QVERIFY(press(question(window), "Don't Save"));
        QVERIFY(until([&] { return window.projectCount() == 0; }));
    }

    // Whatever ends the project takes the question and the clock with it.
    void theProjectEndsDuringTheQuestion_data() {
        QTest::addColumn<int>("after");
        for (const int after : {0, 900, 1500})
            QTest::addRow("%d ms", after) << after;
    }
    void theProjectEndsDuringTheQuestion() {
        QFETCH(const int, after);
        makeFile("a.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0));
        auto& c = const_cast<ProjectClient&>(window.project(0)->client());
        QSignalSpy progress(&c, &ProjectClient::progress);
        c.command(str("test.slow"), obj({{"ms", 60000}}), {});
        QVERIFY(until([&] { return !progress.isEmpty(); }));
        const Process host(pidOf(c.path()));
        action(window, "Close Project")->trigger();
        QTest::qWait(after);
        QCOMPARE(window.findChildren<QMessageBox*>().size(), after > 1000 ? 1 : 0);
        QCOMPARE(window.projectCount(), 1);
        QVERIFY(host.kill());
        ProjectTab* tab = window.project(0);
        QVERIFY(until([&] {
            return tab->findChild<QLabel*>(str("message"))->text() ==
                   str("This project stopped working.");
        }));
        QTest::qWait(1500);
        QVERIFY(window.findChildren<QMessageBox*>().isEmpty());
        QVERIFY(press(window.project(0), "Reopen"));
        QVERIFY(shows(window, 0));
        QTest::qWait(1500);
        QVERIFY(window.findChildren<QMessageBox*>().isEmpty());
        QCOMPARE(window.projectCount(), 1);
        QCOMPARE(objectsIn(window.project(0)->client()), std::size_t(1));
        action(window, "Close Project")->trigger();
        QVERIFY(until([&] { return window.projectCount() == 0; }));
    }

    // The clock is only about what is unfinished, not about the next question.
    void theNextQuestionStays() {
        Workshop shop(1);
        savedOnce(shop);
        std::optional<Process> host;
        QVERIFY(isHeld(shop, host));
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Delete")->trigger();
        action(shop.window, "Close Project")->trigger();
        QTest::qWait(300);
        QVERIFY(host->goOn());
        QMessageBox* box = question(shop.window);
        QVERIFY(box && box->text().contains(str("Save the changes")));
        QTest::qWait(1500);
        const auto boxes = shop.window.findChildren<QMessageBox*>();
        QCOMPARE(boxes.size(), 1);
        QVERIFY(boxes.front()->text().contains(str("Save the changes")));
    }

    // All the kinds of change that go to the host, and those that change nothing.
    void closesRightAfterOtherChanges_data() {
        QTest::addColumn<QString>("change");
        QTest::addColumn<bool>("isAsked");
        for (const char* change : {"drag", "undo", "redo", "import", "several"})
            QTest::newRow(change) << str(change) << true;
        QTest::newRow("refused") << str("refused") << false;
        QTest::newRow("check") << str("check") << false;
        QTest::newRow("preview") << str("preview") << false;
    }
    void closesRightAfterOtherChanges() {
        QFETCH(const QString, change);
        QFETCH(const bool, isAsked);
        Workshop shop(2);
        if (change == u"redo") {
            action(shop.window, "Undo")->trigger();
            QVERIFY(until([&] { return objectsIn(shop.project()) == 1; }));
        }
        savedOnce(shop);
        std::optional<Process> host;
        QVERIFY(isHeld(shop, host));
        if (change == u"drag") {
            shop.press({10, 25});
            shop.go({30, 25});
            shop.go({40, 25});
            shop.release({40, 25});
        } else if (change == u"undo") {
            action(shop.window, "Undo")->trigger();
        } else if (change == u"redo") {
            action(shop.window, "Redo")->trigger();
        } else if (change == u"import") {
            write("one.svg", "<svg xmlns='http://www.w3.org/2000/svg' width='9mm' height='9mm' "
                             "viewBox='0 0 9 9'><path d='M1 1L8 8'/></svg>");
            shop.project().command(str("project.import"),
                                   obj({{"sheet", "s1"}, {"file", file("one.svg")}}), {});
        } else if (change == u"several") {
            shop.click({10, 25});
            for (int i = 0; i < 5; ++i)
                shop.key(Qt::Key_Right);
            action(shop.window, "Delete")->trigger();
            action(shop.window, "Undo")->trigger();
        } else if (change == u"refused") {
            shop.project().command(str("transform.move"),
                                   obj({{"objects", str("v99")}, {"by", QJsonArray{1, 0}}}), {});
        } else if (change == u"check") {
            action(shop.window, "Check Sheet")->trigger();
        } else {
            shop.project().preview(str("transform.move"),
                                   obj({{"objects", str("v1")}, {"by", QJsonArray{1, 0}}}), {});
        }
        action(shop.window, "Close Project")->trigger();
        QTest::qWait(100);
        QVERIFY(host->goOn());
        if (isAsked) {
            QMessageBox* box = question(shop.window);
            QVERIFY(box);
            QVERIFY2(box->text().contains(str("Save the changes")), qPrintable(box->text()));
            QVERIFY(press(box, "Cancel"));
            QTest::qWait(100);
            QCOMPARE(shop.window.projectCount(), 1);
            QVERIFY(shop.window.project(0)->isReady());
        } else {
            QVERIFY(until([&] { return shop.window.projectCount() == 0; }));
        }
    }

    // A question that takes long, and one that nobody answers, does not hold up closing.
    void previewsDoNotHoldUp() {
        makeFile("a.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0));
        auto& c = const_cast<ProjectClient&>(window.project(0)->client());
        QSignalSpy progress(&c, &ProjectClient::progress);
        c.preview(str("test.slow"), obj({{"ms", 60000}}), {});
        c.command(str("project.info"), {}, {});
        QVERIFY(until([&] { return !progress.isEmpty(); }));
        action(window, "Close Project")->trigger();
        QVERIFY(QTest::qWaitFor([&] { return window.projectCount() == 0; }, 900));
    }

    // What is asked for while closing waits is still done if the person stays.
    void worksOnAfterCancel() {
        Workshop shop(1);
        savedOnce(shop);
        shop.click({10, 25});
        std::optional<Process> host;
        QVERIFY(isHeld(shop, host));
        shop.key(Qt::Key_Right);
        action(shop.window, "Close Project")->trigger();
        QMessageBox* box = question(shop.window);
        QVERIFY(box && box->text().contains(str("not finished yet")));
        QCOMPARE(box->defaultButton(), box->button(QMessageBox::Cancel));
        QVERIFY(press(box, "Cancel"));
        shop.key(Qt::Key_Right);
        QTest::qWait(1500);
        QVERIFY(shop.window.findChildren<QMessageBox*>().isEmpty());
        QVERIFY(host->goOn());
        QVERIFY(until([&] { return frameOf(shop, 0) == u"12.00,10.00 62.00,40.00"; }));
        QCOMPARE(shop.window.projectCount(), 1);
        action(shop.window, "Close Project")->trigger();
        QVERIFY(press(question(shop.window), "Don't Save"));
        QVERIFY(until([&] { return shop.window.projectCount() == 0; }));
    }

    // Closing goes on at once if what it waited for is not wanted any more.
    void closesOnceTheLastIsCancelled() {
        Workshop shop(1);
        savedOnce(shop);
        shop.agent.reset(); // or it would be asked about
        QVERIFY(until([&] { return shop.project().others().empty(); }));
        auto& c = const_cast<ProjectClient&>(shop.project());
        const Process host(pidOf(shop.project().path()));
        QVERIFY(host.hold());
        c.command(str("query.list"), {}, {});
        const std::int64_t last =
            c.command(str("arrange.delete"), obj({{"objects", str("v1")}}), {});
        action(shop.window, "Close Project")->trigger();
        c.cancel(last);
        QTest::qWait(1500);
        const bool isAsking = !shop.window.findChildren<QMessageBox*>().isEmpty();
        QVERIFY(host.goOn());
        QVERIFY(!isAsking);
        QVERIFY(until([&] { return shop.window.projectCount() == 0; }));
    }

    // A save that is refused while the question of closing about it is open.
    void aRefusedSaveDuringTheLastQuestion() {
        makeFile("a.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0) && draw(window, 0));
        write("a.hbl", "of somebody else");
        auto& c = const_cast<ProjectClient&>(window.project(0)->client());
        c.command(str("test.slow"), obj({{"ms", 3000}}), {});
        action(window, "Save")->trigger();
        action(window, "Close Project")->trigger();
        QVERIFY(press(question(window), "Close Without Waiting"));
        QVERIFY(until([&] {
            const auto* box = question(window);
            return box && box->text().contains(str("changed by another program"));
        }));
        QVERIFY(press(question(window), "Cancel"));
        QTest::qWait(100);
        action(window, "Close Project")->trigger();
        QVERIFY(press(question(window), "Don't Save"));
        QVERIFY(until([&] { return window.projectCount() == 0; }));
    }

    // Closing does not wait for it, but does not stop it either: what has ended by the time of
    // Save is on the sheet, and is saved with the rest.
    void savesWhatHasEndedMeanwhile() {
        makeFile("a.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0) && draw(window, 0));
        auto& c = const_cast<ProjectClient&>(window.project(0)->client());
        c.command(str("test.slow"), obj({{"ms", 3000}}), {});
        action(window, "Close Project")->trigger();
        QVERIFY(press(question(window), "Close Without Waiting"));
        QTest::qWait(100);
        QMessageBox* box = question(window);
        QVERIFY(box && box->text().contains(str("Save the changes")));
        QTest::qWait(3000);
        QVERIFY(press(question(window), "Save"));
        QVERIFY(until([&] { return window.projectCount() == 0; }));
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0));
        QCOMPARE(objectsIn(window.project(0)->client()), std::size_t(3));
    }

    // The window with several projects, the first one busy.
    void leavesABusyWindow() {
        makeFile("a.hbl");
        makeFile("b.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        window.openProject(file("b.hbl"));
        QVERIFY(shows(window, 0) && shows(window, 1));
        auto& c = const_cast<ProjectClient&>(window.project(1)->client());
        c.command(str("test.slow"), obj({{"ms", 60000}}), {});
        window.close();
        window.close();
        QMessageBox* box = question(window);
        QVERIFY(box && box->text().contains(str("Close b without waiting for it?")));
        QVERIFY(press(box, "Cancel"));
        QTest::qWait(1500);
        QCOMPARE(window.projectCount(), 2);
        QVERIFY(window.isVisible() && window.findChildren<QMessageBox*>().isEmpty());
        window.close();
        QVERIFY(press(question(window), "Close Without Waiting"));
        QVERIFY(until([&] { return window.projectCount() == 0 && !window.isVisible(); }));
    }

    // The strip shows what was clicked while closing waited, once the person stays.
    void theStripGoesOnAfterCancel() {
        Workshop shop(1);
        QCOMPARE(run(shop.project(), "draw.rectangle",
                     obj({{"on", layerIds(shop)[0]},
                          {"corner", QJsonArray{110, 10}},
                          {"size", QJsonArray{60, 30}}})),
                 QString());
        QVERIFY(until([&] { return objectsIn(shop.project()) == 2; }));
        savedOnce(shop);
        const ShapeStrip strip{shop};
        shop.click({10, 25});
        action(shop.window, "Change Shape")->trigger();
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        const Process host(pidOf(shop.project().path()));
        QVERIFY(host.hold());
        action(shop.window, "Save")->trigger();
        action(shop.window, "Close Project")->trigger();
        shop.click({110, 25});
        QVERIFY(press(question(shop.window), "Cancel"));
        QVERIFY(host.goOn());
        QVERIFY(strip.becomes("Rectangle width 60 height 30 radius 0"));
    }

    // ---- Review of M5-32

    // What was typed and taken back is as if it had never been typed, for the mouse too.
    void undoneNumbersAreTheMousesAgain_data() {
        QTest::addColumn<QString>("tool");
        QTest::addColumn<int>("clicks");
        QTest::addColumn<QPointF>("first");
        QTest::addColumn<int>("field");
        QTest::addColumn<QString>("what");
        const auto rows = [](const char* tool, int clicks, QPointF first, const char* way,
                             const QStringList& fields) {
            for (qsizetype i = 0; i < fields.size(); ++i)
                for (const char* what : {"42", "-", ""})
                    QTest::addRow("%s, %d clicks, %s, %s '%s'", tool, clicks, way,
                                  qPrintable(fields[i]), what)
                        << str(tool) << clicks << first << int(i) << str(what);
        };
        const QPointF low(200, 100);
        const QPointF high(400, 300);
        const QStringList sized{str("x"), str("y"), str("width"), str("height")};
        for (const int clicks : {0, 1}) {
            rows("Rectangle", clicks, low, "up", sized + QStringList{str("radius")});
            rows("Rectangle", clicks, high, "down", sized);
            rows("Ellipse", clicks, high, "down", sized);
            rows("Circle", clicks, low, "up", {str("x"), str("y"), str("diameter")});
            rows("Polygon", clicks, low, "up",
                 {str("x"), str("y"), str("radius"), str("vertices"), str("angle")});
            rows("Star", clicks, low, "up",
                 {str("x"), str("y"), str("radius"), str("inner"), str("tips"), str("angle")});
        }
        const QStringList arc{str("x"), str("y"), str("end-x"), str("end-y"), str("radius")};
        for (const int clicks : {0, 1, 2})
            rows("Arc", clicks, low, "up", arc);
        rows("Text", 0, low, "up",
             {str("x"), str("y"), str("size"), str("letter-spacing"), str("line-spacing")});
        for (const char* tool : {"Line", "Curve"}) {
            rows(tool, 0, low, "up", {str("x"), str("y")});
            rows(tool, 1, low, "up", {str("x"), str("y"), str("length"), str("angle")});
        }
    }
    void undoneNumbersAreTheMousesAgain() {
        QFETCH(QString, tool);
        QFETCH(int, clicks);
        QFETCH(QPointF, first);
        QFETCH(int, field);
        QFETCH(QString, what);
        QSettings().remove(str("draw"));
        Workshop shop(0);
        shop.canvas().setSnapping(false);
        const Strip strip{shop};
        const geom::Vec2 from{first.x(), first.y()};
        const auto numbers = [&](bool isTyped) {
            action(shop.window, "Select")->trigger();
            action(shop.window, qPrintable(tool))->trigger();
            shop.go({150, 150});
            if (clicks > 0)
                shop.click(from);
            if (clicks > 1)
                shop.click({330, 120});
            shop.go({300, 210});
            std::vector<double> all = shop.canvas().drawing()->numbers();
            if (isTyped) {
                NumberLine& line = *strip.panel()->findChildren<NumberLine*>().at(field);
                line.setFocus();
                line.selectAll();
                if (what.isEmpty())
                    QTest::keyClick(&line, Qt::Key_Delete);
                else
                    QTest::keyClicks(&line, what);
                for (int i = 0; i < 5 && line.isUndoAvailable(); ++i)
                    QTest::keyClick(&line, Qt::Key_Z, Qt::ControlModifier);
            }
            // The end of an arc that was typed is chosen, as with a click.
            const bool isEnd = tool == u"Arc" && clicks == 2 && (field == 2 || field == 3);
            const auto add = [&] {
                const std::vector<double>& now = shop.canvas().drawing()->numbers();
                all.insert(all.end(), now.begin(), now.end());
                all.push_back(!isEnd && shop.canvas().drawing()->isAnyTyped());
                // What the field says is what counts.
                const auto shown = strip.panel()->findChildren<NumberLine*>().at(field)->text();
                all.push_back(shell::readNumber(shown).value_or(-1.0));
            };
            add();
            shop.go({320, 190});
            add();
            shop.go({250, 240});
            add();
            return all;
        };
        const std::vector<double> wanted = numbers(false);
        const std::vector<double> is = numbers(true);
        QCOMPARE(is.size(), wanted.size());
        const std::size_t n = shop.canvas().drawing()->numbers().size();
        for (std::size_t i = 0; i < is.size(); ++i)
            if (std::abs(is[i] - wanted[i]) > 1e-9)
                QFAIL(qPrintable(str("step %1, number %2: %3 instead of %4")
                                     .arg(i < n ? 0 : (i - n) / (n + 2) + 1)
                                     .arg(i < n ? i : (i - n) % (n + 2))
                                     .arg(is[i], 0, 'g', 12)
                                     .arg(wanted[i], 0, 'g', 12)));
    }

    // Half of the end of an arc was typed, and the other half begun and taken back. The end is not
    // chosen by that.
    void undoneHalfOfTheEndOfAnArc() {
        Workshop shop(0);
        shop.canvas().setSnapping(false);
        action(shop.window, "Arc")->trigger();
        const Strip strip{shop};
        shop.click({200, 100});
        shop.go({300, 150});
        strip.type(str("end-x 280"));
        QLineEdit& y = strip.number("end-y");
        y.setFocus();
        y.selectAll();
        QTest::keyClicks(&y, str("-"));
        while (y.isUndoAvailable())
            y.undo();
        shop.go({300, 180});
        const auto& numbers = shop.canvas().drawing()->numbers();
        QCOMPARE(numbers[2], 280.0);
        QVERIFY2(std::abs(numbers[3] - 180.0) < 1.0,
                 qPrintable(str("the end is at %1").arg(numbers[3])));
    }

    // A corner that was clicked exactly on something stays there.
    void undoneNumberLeavesASnappedCorner() {
        Workshop shop(0);
        const double third = 100.0 + 1.0 / 3.0;
        line(shop, {third, third}, {20, 20});
        action(shop.window, "Rectangle")->trigger();
        const Strip strip{shop};
        shop.click({third, third});
        QCOMPARE(shop.canvas().drawing()->numbers()[0], third);
        shop.go({200, 200});
        strip.type(str("x 7"));
        QTest::keyClick(&strip.number("x"), Qt::Key_Z, Qt::ControlModifier);
        shop.go({210, 210});
        QCOMPARE(shop.canvas().drawing()->numbers()[0], third);
    }

    // The end of an arc too, if it was chosen on something.
    void undoneNumberLeavesASnappedEnd() {
        Workshop shop(0);
        const double third = 100.0 + 1.0 / 3.0;
        line(shop, {third, third}, {20, 20});
        action(shop.window, "Arc")->trigger();
        const Strip strip{shop};
        shop.click({200, 100});
        shop.click({third, third});
        QCOMPARE(shop.canvas().drawing()->numbers()[2], third);
        shop.go({150, 150});
        strip.type(str("end-x 7"));
        QTest::keyClick(&strip.number("end-x"), Qt::Key_Z, Qt::ControlModifier);
        shop.go({150, 160});
        QCOMPARE(shop.canvas().drawing()->numbers()[2], third);
        QVERIFY(!shop.canvas().drawing()->isAnyTyped());
        // The same with a number that is none.
        strip.type(str("end-y -"));
        QTest::keyClick(&strip.number("end-y"), Qt::Key_Z, Qt::ControlModifier);
        shop.go({150, 150});
        QCOMPARE(shop.canvas().drawing()->numbers()[3], third);
        QVERIFY(shop.canvas().drawing()->isEndSet());
    }

    // An end that was typed before the click goes to where the click was.
    void undoneEndFromBeforeTheClick() {
        Workshop shop(0);
        shop.canvas().setSnapping(false);
        action(shop.window, "Arc")->trigger();
        const Strip strip{shop};
        const auto& numbers = shop.canvas().drawing()->numbers();
        shop.click({200, 100});
        strip.type(str("end-x 50"));
        shop.click({100, 150});
        QVERIFY(shop.canvas().drawing()->isEndSet());
        QCOMPARE(numbers[2], 50.0);
        QLineEdit& x = strip.number("end-x");
        QVERIFY(x.isUndoAvailable());
        while (x.isUndoAvailable())
            x.undo();
        shop.go({180, 180});
        QVERIFY(std::abs(numbers[2] - 100.0) < 1.0);
        QVERIFY(std::abs(numbers[3] - 150.0) < 1.0);
        QVERIFY(shop.canvas().drawing()->isEndSet());

        // The next arc has nothing of this one: both ends typed, so there is no click to go back
        // to.
        QTest::keyClick(&shop.canvas(), Qt::Key_Escape);
        shop.click({200, 100});
        strip.type(str("end-x 60"));
        strip.type(str("end-y 70"));
        QVERIFY(shop.canvas().drawing()->isEndSet());
        strip.type(str("end-x 65"));
        QCOMPARE(numbers[2], 65.0);
        QTest::keyClick(&strip.number("end-x"), Qt::Key_Z, Qt::ControlModifier);
        QVERIFY2(std::abs(numbers[2] - 100.0) > 10.0, qPrintable(QString::number(numbers[2])));
    }

    // The place of the click counts as long as this end is there, and no longer.
    void undoneEndsGoToTheirOwnClick() {
        Workshop shop(0);
        shop.canvas().setSnapping(false);
        action(shop.window, "Arc")->trigger();
        const Strip strip{shop};
        const auto& numbers = shop.canvas().drawing()->numbers();
        const auto undo = [&](const char* name) {
            QLineEdit& line = strip.number(name);
            line.setFocus();
            for (int i = 0; i < 9 && line.isUndoAvailable(); ++i)
                QTest::keyClick(&line, Qt::Key_Z, Qt::ControlModifier);
        };
        shop.click({200, 100});
        shop.click({100, 150});
        const std::vector<double> clicked = numbers;
        // Typed after the click, both of them, and another zoom when they are taken back.
        strip.type(str("end-x 50 end-y 60"));
        QCOMPARE(numbers[2], 50.0);
        QCOMPARE(numbers[3], 60.0);
        action(shop.window, "Zoom In")->trigger();
        shop.go({180, 180});
        undo("end-x");
        QCOMPARE(numbers[2], clicked[2]);
        QCOMPARE(numbers[3], 60.0);
        undo("end-y");
        QCOMPARE(numbers[3], clicked[3]);
        QVERIFY(!shop.canvas().drawing()->isAnyTyped());
        action(shop.window, "Zoom Out")->trigger();

        // Backspace gives the end back, and the next click is another place.
        shop.key(Qt::Key_Backspace);
        QVERIFY(!shop.canvas().drawing()->isEndSet());
        shop.go({120, 170});
        strip.type(str("end-y 55"));
        undo("end-y");
        QVERIFY(!shop.canvas().drawing()->isEndSet());
        shop.go({130, 160});
        QVERIFY(std::abs(numbers[3] - 160.0) < 1.0);
        shop.click({130, 160});
        const std::vector<double> second = numbers;
        QVERIFY(second[2] != clicked[2] && second[3] != clicked[3]);
        strip.type(str("end-x 7"));
        shop.go({180, 180});
        undo("end-x");
        QCOMPARE(numbers[2], second[2]);

        // So is the one of the next arc.
        shop.go({180, 180});
        shop.key(Qt::Key_Return);
        QVERIFY(hasObjects(shop, 1));
        QVERIFY(shop.settles());
        shop.click({200, 100});
        shop.click({90, 140});
        const std::vector<double> next = numbers;
        QVERIFY(next[2] != second[2]);
        strip.type(str("end-x -"));
        shop.go({170, 180});
        undo("end-x");
        QCOMPARE(numbers[2], next[2]);
        QVERIFY(shop.canvas().drawing()->isEndSet());
    }

    // What is no number holds the click up: the next one is the place.
    void noNumberAtTheClickOfTheEnd() {
        Workshop shop(0);
        shop.canvas().setSnapping(false);
        action(shop.window, "Arc")->trigger();
        const Strip strip{shop};
        const auto& numbers = shop.canvas().drawing()->numbers();
        shop.click({200, 100});
        strip.type(str("end-x -"));
        shop.click({100, 150});
        QVERIFY(!shop.canvas().drawing()->isEndSet());
        QLineEdit& x = strip.number("end-x");
        x.setFocus();
        for (int i = 0; i < 9 && x.isUndoAvailable(); ++i)
            QTest::keyClick(&x, Qt::Key_Z, Qt::ControlModifier);
        shop.go({80, 130});
        QVERIFY(!shop.canvas().drawing()->isEndSet());
        QVERIFY(std::abs(numbers[2] - 80.0) < 1.0);
    }

    // The end typed elsewhere, but clicked on the start: taken back there is no arc, but a way out.
    void undoneEndOnTheStart() {
        Workshop shop(0);
        shop.canvas().setSnapping(false);
        action(shop.window, "Arc")->trigger();
        const Strip strip{shop};
        const auto& numbers = shop.canvas().drawing()->numbers();
        shop.click({200, 100});
        strip.type(str("end-x 50"));
        shop.click({200, 100});
        QVERIFY(shop.canvas().drawing()->isEndSet());
        QLineEdit& x = strip.number("end-x");
        x.setFocus();
        for (int i = 0; i < 9 && x.isUndoAvailable(); ++i)
            QTest::keyClick(&x, Qt::Key_Z, Qt::ControlModifier);
        shop.go({180, 180});
        QCOMPARE(numbers[2], numbers[0]);
        QVERIFY(!shop.canvas().drawing()->call());
        shop.key(Qt::Key_Return);
        shop.click({180, 180});
        QVERIFY(shop.settles());
        QVERIFY(hasObjects(shop, 0));
        shop.key(Qt::Key_Backspace);
        QVERIFY(!shop.canvas().drawing()->isEndSet());
        shop.click({100, 150});
        shop.click({180, 180});
        QVERIFY(hasObjects(shop, 1));
        QVERIFY(shop.settles());
    }

    // A refused arc comes back with its numbers, and its fields know of nothing before that.
    // Undo there gives back what the field said.
    void undoneNumberOfARefusedArc_data() {
        QTest::addColumn<QString>("field");
        QTest::addColumn<int>("index");
        QTest::addColumn<bool>("isTyped");
        for (const bool isTyped : {false, true}) {
            QTest::addRow("start, %s", isTyped ? "typed" : "clicked") << str("x") << 0 << isTyped;
            QTest::addRow("end, %s", isTyped ? "typed" : "clicked") << str("end-x") << 2 << isTyped;
        }
    }
    void undoneNumberOfARefusedArc() {
        QFETCH(QString, field);
        QFETCH(int, index);
        QFETCH(bool, isTyped);
        Workshop shop(2);
        shop.canvas().setSnapping(false);
        action(shop.window, "Arc")->trigger();
        const Strip strip{shop};
        const auto& numbers = shop.canvas().drawing()->numbers();
        QVERIFY(shop.settles());
        shop.go({150, 150});
        if (isTyped && index == 0)
            strip.type(str("x 50"));
        shop.click({60, 40});
        if (isTyped && index == 2)
            strip.type(str("end-x 120"));
        shop.click({110, 40});
        shop.go({85, 65});
        // The window learns of it only by the refusal.
        QVERIFY(shop.isDoneUnseen("layer.lock", obj({{"id", "l1"}})));
        shop.click({85, 65});
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QVERIFY(shop.canvas().drawing()->isEndSet());
        shop.go({85, 70});
        const double before = numbers[std::size_t(index)];
        if (isTyped)
            QCOMPARE(before, index == 0 ? 50.0 : 120.0);
        QLineEdit& line = strip.number(field.toLatin1());
        const QString shown = line.text();
        strip.type(field + str(" 7"));
        QCOMPARE(numbers[std::size_t(index)], 7.0);
        for (int i = 0; i < 9 && line.isUndoAvailable(); ++i)
            QTest::keyClick(&line, Qt::Key_Z, Qt::ControlModifier);
        shop.go({85, 65});
        QCOMPARE(line.text(), shown);
        QCOMPARE(numbers[std::size_t(index)], before);
    }

    // Refused twice, with one end on something and one number typed for the other one. What is
    // taken back is each time what came back, and nothing is rounded on the way.
    void undoneNumbersOfAnArcRefusedTwice() {
        Workshop shop(2);
        const double third = 100.0 + 1.0 / 3.0;
        line(shop, {third, third}, {20, 20});
        QVERIFY(hasObjects(shop, 3));
        action(shop.window, "Arc")->trigger();
        const Strip strip{shop};
        const auto& numbers = shop.canvas().drawing()->numbers();
        const auto lock = [&](bool isLocked) {
            return isLocked ? shop.isDoneUnseen("layer.lock", obj({{"id", "l1"}}))
                            : doneAt(shop.agent->command(
                                  "layer.lock", obj({{"id", "l1"}, {"locked", false}}))) > 0;
        };
        const auto comesBack = [&] {
            const bool is = until([&] { return !shop.messages.isEmpty(); });
            shop.messages.clear();
            return is && shop.canvas().drawing()->isEndSet();
        };
        const auto undone = [&](const char* name) {
            QLineEdit& line = strip.number(name);
            strip.type(str(name) + str(" 7"));
            for (int i = 0; i < 9 && line.isUndoAvailable(); ++i)
                QTest::keyClick(&line, Qt::Key_Z, Qt::ControlModifier);
            shop.go({150, 150});
            shop.go({150, 160});
        };
        QVERIFY(shop.settles());
        shop.click({third, third});
        strip.type(str("end-y 70"));
        shop.click({200, 100});
        std::vector<double> wanted = numbers;
        QCOMPARE(wanted[0], third);
        QCOMPARE(wanted[1], third);
        QCOMPARE(wanted[3], 70.0);
        shop.go({150, 160});
        QVERIFY(lock(true));
        shop.key(Qt::Key_Return);
        QVERIFY(comesBack());
        for (int round = 0; round < 2; ++round) {
            const char* names[] = {"x", "y", "end-x", "end-y"};
            for (std::size_t i = 0; i < 4; ++i) {
                undone(names[i]);
                for (std::size_t k = 0; k < 4; ++k)
                    QVERIFY2(numbers[k] == wanted[k],
                             qPrintable(str("round %1, %2 undone, number %3: %4 instead of %5")
                                            .arg(round)
                                            .arg(str(names[i]))
                                            .arg(k)
                                            .arg(numbers[k], 0, 'g', 15)
                                            .arg(wanted[k], 0, 'g', 15)));
            }
            if (round > 0)
                break;
            // Another number that is not taken back is what comes back the second time.
            strip.type(str("end-x 210 y 90"));
            wanted[2] = 210.0;
            wanted[1] = 90.0;
            QVERIFY(lock(false));
            QVERIFY(shop.settles());
            QVERIFY(until([&] { return strip.button("finish").isEnabled(); }));
            shop.messages.clear();
            QVERIFY(lock(true));
            shop.key(Qt::Key_Return);
            QVERIFY(comesBack());
        }
        // Backspace gives the end back, and the next one has its own place.
        shop.key(Qt::Key_Backspace);
        QVERIFY(!shop.canvas().drawing()->isEndSet());
        shop.canvas().setSnapping(false);
        shop.click({170, 60});
        // Locked, so only the numbers of it count.
        QVERIFY(lock(false));
        QVERIFY(shop.settles());
        if (!shop.canvas().drawing()->isEndSet())
            shop.click({170, 60});
        const double end = numbers[2];
        QVERIFY(std::abs(end - 170.0) < 1.0);
        undone("end-x");
        QCOMPARE(numbers[2], end);
        QCOMPARE(numbers[0], third);
        QCOMPARE(numbers[1], 90.0);
        shop.key(Qt::Key_Return);
        QVERIFY(hasObjects(shop, 4));
    }

    // The radius that came back is what its field knows, as with the places.
    void undoneRadiusOfARefusedArc() {
        Workshop shop(2);
        shop.canvas().setSnapping(false);
        action(shop.window, "Arc")->trigger();
        const Strip strip{shop};
        const auto& numbers = shop.canvas().drawing()->numbers();
        QVERIFY(shop.settles());
        shop.click({60, 40});
        shop.click({110, 40});
        shop.go({85, 65});
        strip.type(str("radius 40"));
        QVERIFY(shop.isDoneUnseen("layer.lock", obj({{"id", "l1"}})));
        strip.enter("radius");
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QVERIFY(shop.canvas().drawing()->isEndSet());
        QCOMPARE(numbers[4], 40.0);
        QLineEdit& line = strip.number("radius");
        QVERIFY(!line.isUndoAvailable());
        strip.type(str("radius 70"));
        for (int i = 0; i < 9 && line.isUndoAvailable(); ++i)
            QTest::keyClick(&line, Qt::Key_Z, Qt::ControlModifier);
        shop.go({85, 60});
        QCOMPARE(line.text(), str("40"));
        QCOMPARE(numbers[4], 40.0);
    }

    // X was typed for the text that is refused, and another one for the next text meanwhile. When
    // that is taken back, X is the mouse's or the one that was sent, but nothing that nobody typed.
    void numberTypedWhileATextWasOnItsWay() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        shop.canvas().setSnapping(false);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        const QString lacking = str("Long words ") + QChar(0xE123);
        shop.go({250, 150});
        writing.strip.type(str("x 50"));
        // Last, or the window may know before the click that a letter is missing and ask nobody.
        writing.text().setPlainText(lacking);
        shop.click({300, 200});
        QCOMPARE(writing.text().toPlainText(), QString());
        shop.go({350, 250}); // and the field shows where the mouse is
        writing.strip.type(str("x 60"));
        QCOMPARE(shop.messages, QStringList{});
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QCOMPARE(writing.text().toPlainText(), lacking);
        const Drawing& drawing = *shop.canvas().drawing();
        QCOMPARE(drawing.numbers()[0], 60.0);
        QLineEdit& line = writing.strip.number("x");
        line.setFocus();
        for (int i = 0; i < 9 && line.isUndoAvailable(); ++i)
            QTest::keyClick(&line, Qt::Key_Z, Qt::ControlModifier);
        shop.go({200, 120});
        if (drawing.isTyped(0))
            QCOMPARE(drawing.numbers()[0], 50.0);
        else
            QVERIFY(std::abs(drawing.numbers()[0] - 200.0) < 1.0);
    }

    // What else can happen to X between sending the text and its refusal.
    void numbersWhileATextWasOnItsWay_data() {
        QTest::addColumn<QStringList>("typed");
        QTest::addColumn<bool>("isUndoneBefore");
        QTest::addColumn<bool>("isOf50"); // or else the mouse's, once all is undone
        QTest::newRow("undone before the refusal") << QStringList{str("60")} << true << true;
        QTest::newRow("no number") << QStringList{str("-")} << false << false;
        QTest::newRow("the same number") << QStringList{str("50")} << false << false;
        QTest::newRow("two after each other")
            << QStringList{str("60"), str("70")} << false << false;
        QTest::newRow("nothing") << QStringList{} << false << true;
    }
    void numbersWhileATextWasOnItsWay() {
        QFETCH(QStringList, typed);
        QFETCH(bool, isUndoneBefore);
        QFETCH(bool, isOf50);
        QSettings().remove(str("draw"));
        Workshop shop(0);
        shop.canvas().setSnapping(false);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        const QString lacking = str("Long words ") + QChar(0xE123);
        shop.go({250, 150});
        writing.strip.type(str("x 50"));
        // Last, or the window may know before the click that a letter is missing and ask nobody.
        writing.text().setPlainText(lacking);
        shop.click({300, 200});
        shop.go({350, 250});
        QLineEdit& line = writing.strip.number("x");
        const auto undo = [&] {
            line.setFocus();
            for (int i = 0; i < 20 && line.isUndoAvailable(); ++i)
                QTest::keyClick(&line, Qt::Key_Z, Qt::ControlModifier);
        };
        for (const QString& number : typed) {
            line.setFocus();
            line.selectAll();
            QTest::keyClicks(&line, number);
        }
        if (isUndoneBefore)
            undo();
        QCOMPARE(shop.messages, QStringList{});
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QCOMPARE(writing.text().toPlainText(), lacking);
        const Drawing& drawing = *shop.canvas().drawing();
        QVERIFY(drawing.isTyped(0));
        QCOMPARE(line.text(), typed.isEmpty() || isUndoneBefore ? str("50") : typed.back());
        if (isOf50) {
            line.selectAll();
            QTest::keyClicks(&line, str("7"));
            QCOMPARE(drawing.numbers()[0], 7.0);
        }
        undo();
        shop.go({200, 120});
        QCOMPARE(drawing.isTyped(0), isOf50);
        if (isOf50)
            QCOMPARE(drawing.numbers()[0], 50.0);
        else
            QVERIFY(std::abs(drawing.numbers()[0] - 200.0) < 1.0);
        QCOMPARE(readNumber(line.text()), std::optional(drawing.numbers()[0]));
    }

    // A number typed over before the click. Then Undo, Undo once more, Redo and Undo.
    void undoneAcrossAClickAfterARefusal() {
        Workshop shop(2);
        shop.canvas().setSnapping(false);
        action(shop.window, "Arc")->trigger();
        const Strip strip{shop};
        QVERIFY(shop.settles());
        strip.type(str("x 50 y 60 end-x 120 end-y 60 radius 40"));
        QVERIFY(shop.isDoneUnseen("layer.lock", obj({{"id", "l1"}})));
        strip.enter("radius");
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QVERIFY(doneAt(shop.agent->command("layer.lock", obj({{"id", "l1"}, {"locked", false}}))) >
                0);
        QVERIFY(shop.settles());
        const Drawing& drawing = *shop.canvas().drawing();
        for (const char* name : {"x", "end-x", "radius"}) {
            QLineEdit& line = strip.number(name);
            const QString sent = line.text();
            const std::vector<double> before = drawing.numbers();
            strip.type(str(name) + str(" 45"));
            QVERIFY(drawing.numbers() != before);
            if (!drawing.isBegun())
                shop.click({150, 150});
            QVERIFY(drawing.isBegun());
            QVERIFY(line.isUndoAvailable());
            line.setFocus();
            for (int round = 0; round < 3; ++round) {
                for (int i = 0; i < 9 && line.isUndoAvailable(); ++i)
                    QTest::keyClick(&line, Qt::Key_Z, Qt::ControlModifier);
                QCOMPARE(line.text(), sent);
                QCOMPARE(drawing.numbers(), before);
                QVERIFY(drawing.isEndSet());
                for (int i = 0; i < 9 && line.isRedoAvailable(); ++i)
                    QTest::keyClick(&line, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
                QCOMPARE(line.text(), str("45"));
                QVERIFY(drawing.numbers() != before);
            }
            for (int i = 0; i < 9 && line.isUndoAvailable(); ++i)
                QTest::keyClick(&line, Qt::Key_Z, Qt::ControlModifier);
            QCOMPARE(drawing.numbers(), before);
        }
        // There is nothing left to undo in the field, so the end is taken back, as after any click.
        QLineEdit& line = strip.number("x");
        line.setFocus();
        QVERIFY(!line.isUndoAvailable());
        QTest::keyClick(&line, Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(drawing.isBegun());
        QVERIFY(!drawing.isEndSet());
        QVERIFY(!drawing.isTyped(2) && !drawing.isTyped(3) && !drawing.isTyped(4));
        QVERIFY(drawing.isTyped(0));
        QCOMPARE(line.text(), str("50"));
        // The end is the mouse's from here on, also if a number of it is undone.
        QLineEdit& end = strip.number("end-x");
        strip.type(str("end-x 45"));
        for (int i = 0; i < 9 && end.isUndoAvailable(); ++i)
            QTest::keyClick(&end, Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(!drawing.isTyped(2));
        shop.go({170, 130});
        QVERIFY(std::abs(drawing.numbers()[2] - 170.0) < 1.0);
        // And once more: nothing is left of it.
        line.setFocus();
        QTest::keyClick(&line, Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(!drawing.isBegun());
        QVERIFY(!drawing.isAnyTyped());
    }

    // An arc by numbers is refused, and then begun with a click.
    void undoneStartOfAnArcByNumbers() {
        Workshop shop(2);
        shop.canvas().setSnapping(false);
        action(shop.window, "Arc")->trigger();
        const Strip strip{shop};
        QVERIFY(shop.settles());
        strip.type(str("x 50 y 60 end-x 120 end-y 60 radius 40"));
        QVERIFY(shop.isDoneUnseen("layer.lock", obj({{"id", "l1"}})));
        strip.enter("radius");
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QVERIFY(doneAt(shop.agent->command("layer.lock", obj({{"id", "l1"}, {"locked", false}}))) >
                0);
        QVERIFY(shop.settles());
        const auto& numbers = shop.canvas().drawing()->numbers();
        QCOMPARE(numbers[0], 50.0);
        shop.click({150, 150});
        QVERIFY(shop.canvas().drawing()->isBegun());
        QCOMPARE(numbers[0], 50.0);
        QLineEdit& line = strip.number("x");
        QCOMPARE(line.text(), str("50"));
        strip.type(str("x 7"));
        for (int i = 0; i < 9 && line.isUndoAvailable(); ++i)
            QTest::keyClick(&line, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(line.text(), str("50"));
        QCOMPARE(numbers[0], 50.0);
    }

    // A corner that was typed before the click, and taken back after it.
    void undoneNumberFromBeforeTheClick() {
        for (const char* tool : {"Rectangle", "Ellipse", "Arc"}) {
            Workshop shop(0);
            shop.canvas().setSnapping(false);
            action(shop.window, tool)->trigger();
            const Strip strip{shop};
            shop.go({150, 100});
            strip.type(str("x 50"));
            shop.click({200, 100});
            shop.go({300, 200});
            const auto& numbers = shop.canvas().drawing()->numbers();
            QCOMPARE(numbers[0], 50.0);
            QLineEdit& x = strip.number("x");
            QVERIFY(x.isUndoAvailable());
            while (x.isUndoAvailable())
                x.undo();
            QVERIFY2(std::abs(numbers[0] - 200.0) < 1.0, tool);
            QVERIFY(!shop.canvas().drawing()->isAnyTyped());
        }
    }

    // What is typed stays letter by letter as it is while the mouse moves.
    void typedNumbersKeepTheirLetters() {
        Workshop shop(0);
        action(shop.window, "Rectangle")->trigger();
        const Strip strip{shop};
        shop.click({200, 100});
        QLineEdit& width = strip.number("width");
        for (const char* typedNow :
             {"5,", "5.", "05", "+5", "5,00", " 5", "-", "0", "1e", "5.12345678"}) {
            width.setFocus();
            width.selectAll();
            QTest::keyClicks(&width, str(typedNow));
            const QString text = width.text();
            const int at = width.cursorPosition();
            shop.go({300, 200});
            shop.go({310, 190});
            QCOMPARE(width.text(), text);
            QCOMPARE(width.cursorPosition(), at);
            QVERIFY(width.isUndoAvailable());
        }
    }

    // Undo, and then Redo in the field.
    void redoneNumberHoldsAgain() {
        Workshop shop(0);
        shop.canvas().setSnapping(false);
        action(shop.window, "Rectangle")->trigger();
        const Strip strip{shop};
        shop.click({200, 100});
        shop.go({300, 200});
        strip.type(str("width 42"));
        QLineEdit& width = strip.number("width");
        while (width.isUndoAvailable())
            width.undo();
        QVERIFY(!shop.canvas().drawing()->isAnyTyped());
        while (width.isRedoAvailable())
            width.redo();
        QCOMPARE(width.text(), str("42"));
        shop.go({350, 200});
        QCOMPARE(shop.canvas().drawing()->numbers()[2], 42.0);
    }

    // As many steps as presses, in their order, between other orders, and back again.
    void manyNudgesBehindAnUndo() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        shop.key(Qt::Key_Right);
        QVERIFY(shop.settles());
        const std::int64_t before = shop.project().view()->revision;
        action(shop.window, "Undo")->trigger();
        for (int i = 0; i < 5; ++i)
            shop.key(Qt::Key_Up);
        shop.key(Qt::Key_R);
        shop.key(Qt::Key_Left, Qt::AltModifier);
        QVERIFY(nodes.brings("10,10 10,40 59.9,45 60,10"));
        QCOMPARE(shop.project().view()->revision, before + 8);
        for (int i = 0; i < 3; ++i)
            action(shop.window, "Undo")->trigger();
        QVERIFY(nodes.brings("10,10 60,10 60,44 10,40"));
        action(shop.window, "Redo")->trigger();
        shop.key(Qt::Key_Down, Qt::ShiftModifier);
        QVERIFY(nodes.brings("10,10 60,10 60,35 10,40"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // An Undo takes the last press that waits, not more.
    void undoOfAWaitingNudge() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        shop.key(Qt::Key_Right);
        QVERIFY(shop.settles());
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_Up);
        shop.key(Qt::Key_Up);
        action(shop.window, "Undo")->trigger();
        QVERIFY(nodes.brings("10,10 60,10 60,41 10,40"));
        QCOMPARE(shop.messages, QStringList{});
    }

    void nudgeBehindARefusedUndo() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        shop.key(Qt::Key_Right);
        QVERIFY(shop.settles());
        QVERIFY(shop.isDoneUnseen("transform.move",
                                  obj({{"objects", str("v1")}, {"by", QJsonArray{0, 100}}})));
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_Up);
        QVERIFY(until([&] {
            shop.agent->pump();
            return !shop.messages.isEmpty();
        }));
        QVERIFY(shop.settles() && shop.settles());
        QCOMPARE(Nodes::of(shop.project().view(), 0), str("10,110 60,110 61,140 10,140"));
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY(shop.messages[0].endsWith(str("What was to follow was left out too.")));
        shop.key(Qt::Key_Up);
        QVERIFY(nodes.brings("10,110 60,110 61,141 10,140"));
    }

    // Nothing to undo is no reason to leave the press out.
    void nudgeBehindAnUndoOfNothing() {
        Workshop shop(1);
        action(shop.window, "Undo")->trigger();
        QVERIFY(hasObjects(shop, 0));
        action(shop.window, "Redo")->trigger();
        QVERIFY(hasObjects(shop, 1));
        QVERIFY(shop.settles());
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        QVERIFY(shop.settles());
        action(shop.window, "Redo")->trigger();
        shop.key(Qt::Key_Up);
        QVERIFY(nodes.brings("10,10 60,10 60,41 10,40"));
        QCOMPARE(shop.messages, QStringList{str("Nothing to redo.")});
    }

    // The node goes with the Undo, so there is nothing to move, and the next press is not lost.
    void nudgeOfANodeThatAnUndoTakesAway() {
        Workshop shop(1);
        takeNodes(shop);
        shop.go({35, 10});
        shop.key(Qt::Key_I);
        QVERIFY(shop.settles());
        QCOMPARE(Nodes::of(shop.canvas().view()).count(u' '), 4);
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_Up);
        QVERIFY(shop.settles() && shop.settles());
        QCOMPARE(Nodes::of(shop.canvas().view()), str("10,10 60,10 60,40 10,40"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // An arrow that waits, and the mouse does something else meanwhile.
    void nudgeThatWaitsAndAClick() {
        Workshop shop(1);
        takeNodes(shop);
        const Nodes nodes{shop};
        shop.click({60, 40});
        shop.key(Qt::Key_Right);
        QVERIFY(shop.settles());
        action(shop.window, "Undo")->trigger();
        shop.key(Qt::Key_Up);
        shop.click({10, 40});
        shop.key(Qt::Key_Up);
        shop.press({60, 10});
        shop.key(Qt::Key_Left); // the mouse has them
        QVERIFY(nodes.brings("10,10 60,10 60,41 10,41"));
        shop.release({60, 10});
        shop.key(Qt::Key_Right);
        QVERIFY(nodes.brings("10,10 61,10 60,41 10,41"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // The place that was typed for a text comes back as well, and is what the fields say.
    void refusedTextShowsItsTypedPlace() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        const QString lacking = str("Long words ") + QChar(0xE123);
        shop.go({250, 150});
        writing.strip.type(str("x 50 y 60"));
        // Last, or the window may know before the click that a letter is missing and ask nobody.
        writing.text().setPlainText(lacking);
        writing.strip.enter("y");
        QCOMPARE(writing.text().toPlainText(), QString());
        shop.go({300, 200});
        writing.strip.type(str("size 80"));
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QCOMPARE(writing.text().toPlainText(), lacking);
        const auto& numbers = shop.canvas().drawing()->numbers();
        QCOMPARE(numbers[2], 80.0);
        QCOMPARE(writing.strip.number("x").text(), numberText(roundedTo(numbers[0], 1000.0)));
        QCOMPARE(writing.strip.number("y").text(), numberText(roundedTo(numbers[1], 1000.0)));
    }

    // All digits of it, but not in a field where the person is typing something else by now.
    void refusedTextAndItsPlaceTypedAgain() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        const QString lacking = str("Long words ") + QChar(0xE123);
        shop.go({250, 150});
        writing.strip.type(str("x 50.12345 y 60.12345"));
        // Last, or the window may know before the click that a letter is missing and ask nobody.
        writing.text().setPlainText(lacking);
        writing.strip.enter("y");
        shop.go({300, 200});
        writing.strip.type(str("y 7"));
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QCOMPARE(writing.text().toPlainText(), lacking);
        const auto& numbers = shop.canvas().drawing()->numbers();
        QCOMPARE(numbers[0], 50.12345);
        QCOMPARE(readNumber(writing.strip.number("x").text()), std::optional(50.12345));
        QCOMPARE(numbers[1], 7.0);
        QLineEdit& y = writing.strip.number("y");
        QCOMPARE(y.text(), str("7"));
        QVERIFY(y.hasFocus());
        QTest::keyClicks(&y, str("5"));
        QCOMPARE(numbers[1], 75.0);
        // The next drag of the mouse leaves the typed place alone.
        shop.go({310, 210});
        QCOMPARE(shop.canvas().drawing()->numbers()[0], 50.12345);
    }

    // The preview was quicker than the click. Nobody is asked then, and nothing may get lost: the
    // text, its numbers and the reason stay, and once the letter is gone the same click draws it.
    void missingLetterKnownBeforeTheClick() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        shop.canvas().setSnapping(false);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        const QString lacking = str("Long words ") + QChar(0xE123);
        shop.go({250, 150});
        writing.strip.type(str("x 50"));
        writing.text().setPlainText(lacking);
        QVERIFY(until([&] { return writing.strip.hint().contains(str("Choose a font")); }));
        const auto isAllThere = [&] {
            const Drawing* drawing = shop.canvas().drawing();
            return drawing && writing.text().toPlainText() == lacking &&
                   drawing->lettering().text == lacking && drawing->isTyped(0) &&
                   drawing->numbers()[0] == 50.0 && writing.strip.number("x").text() == str("50") &&
                   writing.strip.hint().contains(str("Choose a font"));
        };
        shop.click({300, 200});
        QVERIFY(isAllThere());
        QVERIFY(writing.text().hasFocus());
        writing.strip.enter("x");
        QVERIFY(isAllThere());
        QVERIFY(shop.settles());
        QVERIFY(isAllThere());
        QCOMPARE(shop.messages, QStringList{});
        QCOMPARE(objectsIn(shop.project()), std::size_t(0));
        // Nor does it get lost with the tool.
        action(shop.window, "Select")->trigger();
        action(shop.window, "Text")->trigger();
        QCOMPARE(writing.text().toPlainText(), lacking);
        writing.text().setPlainText(str("Long words"));
        shop.click({300, 200});
        QVERIFY(hasObjects(shop, 1));
        QCOMPARE(writing.shape(0)[str("text")].toString(), str("Long words"));
        QCOMPARE(writing.text().toPlainText(), QString());
    }

    // Half a number is no reason either, and it can be typed to its end.
    void refusedTextAndHalfANumber() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        const QString lacking = str("Long words ") + QChar(0xE123);
        writing.text().setPlainText(lacking);
        shop.click({300, 200});
        QLineEdit& spacing = writing.strip.number("letter-spacing");
        spacing.setFocus();
        spacing.selectAll();
        QTest::keyClicks(&spacing, str("-"));
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QCOMPARE(writing.text().toPlainText(), lacking);
        QCOMPARE(spacing.text(), str("-"));
        QVERIFY(spacing.hasFocus());
        QTest::keyClicks(&spacing, str("5"));
        QCOMPARE(shop.canvas().drawing()->numbers()[3], -5.0);
    }

    // It is no use to another tool, and does not bring its own one back.
    void refusedTextAfterTheToolWasLeft() {
        QSettings().remove(str("draw"));
        Workshop shop(0);
        action(shop.window, "Text")->trigger();
        const Writing writing{shop};
        const QString lacking = str("Long words ") + QChar(0xE123);
        writing.text().setPlainText(lacking);
        shop.click({300, 200});
        action(shop.window, "Rectangle")->trigger();
        writing.strip.type(str("width 80"));
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QCOMPARE(shop.canvas().drawing()->numbers()[2], 80.0);
        QVERIFY(shop.canvas().drawing()->lettering().text.isEmpty());
        shop.messages.clear();
        action(shop.window, "Text")->trigger();
        writing.text().setPlainText(lacking);
        shop.click({300, 200});
        action(shop.window, "Select")->trigger();
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QVERIFY(!shop.canvas().drawing());
    }

    // The letters of what a tool shows work beside those of the bar.
    void lettersOfTheStrips() {
        Workshop shop(3);
        const auto letterOf = [](QString title) {
            title.remove(str("&&"));
            const qsizetype at = title.indexOf(u'&');
            return at < 0 ? QChar() : title[at + 1].toLower();
        };
        QString bar;
        for (const QAction* each : shop.window.menuBar()->actions())
            bar += letterOf(each->text());
        QList<QAction*> tools;
        for (const char* menu : {"&Draw", "&Transform", "&Shape", "&Path"})
            for (const QAction* each : shop.window.menuBar()->actions())
                if (each->text() == str(menu))
                    tools += each->menu()->actions();
        QStringList bad;
        int seenAtAll = 0;
        for (QAction* tool : tools) {
            if (tool->isSeparator() || tool->menu())
                continue;
            // Those that do something at once would change what the others are for.
            const bool isDrawTool = tool->isCheckable();
            if (!isDrawTool && !tool->text().endsWith(str("...")))
                continue;
            shop.key(Qt::Key_A, Qt::ControlModifier);
            if (!tool->isEnabled())
                continue;
            tool->trigger();
            QString seen;
            for (const QWidget* each : shop.window.project(0)->findChildren<QWidget*>()) {
                if (!each->isVisible() || each->window() != &shop.window)
                    continue;
                QString words;
                if (const auto* button = qobject_cast<const QAbstractButton*>(each))
                    words = button->text();
                else if (const auto* label = qobject_cast<const QLabel*>(each);
                         label && label->buddy())
                    words = label->text();
                const QChar letter = letterOf(words);
                if (letter.isNull())
                    continue;
                ++seenAtAll;
                if (bar.contains(letter) || seen.contains(letter))
                    bad << tool->text() + str(": ") + words;
                seen += letter;
            }
        }
        QVERIFY(seenAtAll >= 4); // copies in a circle, subtract, two of the doubled
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(str("; "))));
    }

    // Both ways that the hint names help, each where it is the right one.
    void adviceOfTheScissorsHelps_data() {
        QTest::addColumn<QString>("made");
        QTest::addColumn<QString>("advised");
        QTest::newRow("group") << str("Group") << str("Ungroup");
        QTest::newRow("object of two outlines") << str("Union") << str("Break Apart into Outlines");
    }
    void adviceOfTheScissorsHelps() {
        QFETCH(QString, made);
        QFETCH(QString, advised);
        Workshop shop(3);
        line(shop, {260, 20}, {290, 20}); // touches v3
        QVERIFY(shop.settles());
        if (made == u"Group")
            QCOMPARE(run(shop.project(), "arrange.group", obj({{"objects", "v2 v3"}})), QString());
        else
            QCOMPARE(run(shop.project(), "boolean.union", obj({{"objects", "v2 v3"}})), QString());
        QVERIFY(hasObjects(shop, 3));
        const double before = lengthOf(shop);
        action(shop.window, "Scissors")->trigger();
        shop.go({210, 25});
        QVERIFY2(cutHint(shop).contains(str("Ungroup the object, or break it apart")),
                 qPrintable(cutHint(shop)));
        shop.click({210, 25});
        QVERIFY(shop.settles());
        QCOMPARE(lengthOf(shop), before);
        action(shop.window, "Select")->trigger();
        shop.click({210, 25});
        QVERIFY(shop.settles());
        action(shop.window, qPrintable(advised))->trigger();
        QVERIFY(hasObjects(shop, 4));
        QVERIFY(shop.settles());
        action(shop.window, "Scissors")->trigger();
        shop.click({210, 25});
        QVERIFY(hasObjects(shop, 3));
        QCOMPARE(lengthOf(shop), before - 160.0);
    }

    // What a pull leaves of the numbers that were typed before it is the same whether it waits.
    void typedBeforeAPull_data() {
        QTest::addColumn<bool>("isWaiting");
        QTest::addColumn<QByteArray>("field");
        QTest::addColumn<bool>("isTurn");
        for (const bool isWaiting : {false, true})
            for (const bool isTurn : {false, true})
                for (const char* field : {"toX", "toY", "width", "height"})
                    QTest::addRow("%s, %s %s", field, isTurn ? "turn" : "size",
                                  isWaiting ? "waits" : "at once")
                        << isWaiting << QByteArray(field) << isTurn;
    }
    void typedBeforeAPull() {
        QFETCH(const bool, isWaiting);
        QFETCH(const QByteArray, field);
        QFETCH(const bool, isTurn);
        QSettings().remove(str("transformTool"));
        Workshop shop(2);
        QCOMPARE(run(shop.project(), "transform.move",
                     obj({{"objects", str("v2")}, {"by", QJsonArray{0.0, 90.0}}})),
                 QString());
        QVERIFY(shop.settles());
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.anchor(Anchor::Centre);
        numbers.type("angle", "12");
        numbers.type("byX", "7");
        numbers.type(field.constData(), "77");
        if (isWaiting)
            action(shop.window, "Undo")->trigger();
        const std::int64_t revision = shop.project().view()->revision;
        Pulling{shop, isTurn ? kTurn : kRight}.drag({110, 25},
                                                    Qt::ShiftModifier | Qt::ControlModifier);
        QCOMPARE(shop.project().view()->revision, revision);
        QVERIFY(until([&] { return shop.project().view()->revision > revision; }));
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        const geom::Bounds box = boxesOf(shop.project().view())[0];
        QVERIFY(qAbs(box.width() - 50.0) > 1.0);
        QCOMPARE(numbers.shows("angle"), str("12"));
        QCOMPARE(numbers.shows("byX"), str("7"));
        QCOMPARE(numbers.shows("width"), Numbers::shown(box.width()));
        QCOMPARE(numbers.shows("height"), Numbers::shown(box.height()));
        QVERIFY(numbers.isAt(*shop.canvas().reference()));
    }

    // Typed after the pull was asked for and before its turn, it is about what comes of it.
    void typedWhileAPullWaits() {
        QSettings().remove(str("transformTool"));
        Workshop shop(2);
        QCOMPARE(run(shop.project(), "transform.move",
                     obj({{"objects", str("v2")}, {"by", QJsonArray{0.0, 90.0}}})),
                 QString());
        QVERIFY(shop.settles());
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.part<QCheckBox>("proportional").setChecked(false);
        numbers.type("width", "77");
        action(shop.window, "Undo")->trigger();
        const std::int64_t revision = shop.project().view()->revision;
        Pulling{shop, kRight}.drag({110, 25}, Qt::ControlModifier);
        numbers.type("width", "66");
        QCOMPARE(shop.project().view()->revision, revision);
        QVERIFY(numbers.brings("10.00,10.00 110.00,40.00"));
        QCOMPARE(numbers.shows("width"), str("66"));
        QTest::keyClick(&numbers.field("width"), Qt::Key_Return);
        QVERIFY(until([&] {
            shop.agent->pump();
            return qAbs(boxesOf(shop.project().view())[0].width() - 66.0) < 1e-6;
        }));
        QCOMPARE(shop.messages, QStringList{});
    }

    // The pull is given up when its turn comes. The numbers are those of the object.
    void typedBeforeAPullThatIsGivenUp() {
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.enter("angle", "90");
        numbers.type("width", "77");
        Pulling{shop, kRight}.drag({110, 25}, Qt::ShiftModifier | Qt::ControlModifier);
        QVERIFY(numbers.brings("-20.00,10.00 10.00,60.00"));
        QCOMPARE(shop.messages.size(), 1);
        QCOMPARE(numbers.shows("width"), str("30"));
    }

    // Held, but not moved: no pull, so the number stays.
    void typedBeforeAPullToNowhere() {
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.type("width", "77");
        Pulling pulling{shop, kRight};
        pulling.take(Qt::ControlModifier);
        pulling.go({100, 25}, Qt::ControlModifier);
        pulling.go({60, 25}, Qt::ControlModifier);
        pulling.release(Qt::ControlModifier);
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 60.00,40.00"));
        QCOMPARE(numbers.shows("width"), str("77"));
    }

    // The numbers after a turn are those of all that was turned, in mm and in percent.
    void typedBeforeATurnOfSeveral_data() {
        QTest::addColumn<int>("objects");
        QTest::addColumn<bool>("isGroup");
        QTest::addColumn<bool>("isPercent");
        QTest::addColumn<bool>("isWaiting");
        for (const bool isWaiting : {false, true}) {
            const char* when = isWaiting ? "waits" : "at once";
            QTest::addRow("one, percent, %s", when) << 1 << false << true << isWaiting;
            QTest::addRow("two, %s", when) << 2 << false << false << isWaiting;
            QTest::addRow("two, percent, %s", when) << 2 << false << true << isWaiting;
            QTest::addRow("a group, %s", when) << 2 << true << false << isWaiting;
        }
    }
    void typedBeforeATurnOfSeveral() {
        QFETCH(const int, objects);
        QFETCH(const bool, isGroup);
        QFETCH(const bool, isPercent);
        QFETCH(const bool, isWaiting);
        QSettings().remove(str("transformTool"));
        Workshop shop(objects);
        if (isGroup)
            QCOMPARE(run(shop.project(), "arrange.group", obj({{"objects", str("v1 v2")}})),
                     QString());
        QVERIFY(shop.settles());
        action(shop.window, "Select All")->trigger();
        action(shop.window, "Transform Tool")->trigger();
        const Numbers numbers{shop};
        numbers.part<QComboBox>("unit").setCurrentIndex(isPercent ? 1 : 0);
        numbers.part<QCheckBox>("proportional").setChecked(false);
        numbers.anchor(Anchor::Centre);
        const std::int64_t revision = shop.project().view()->revision;
        if (isWaiting)
            numbers.press("mirrorSides"); // about the middle, so the frame stays
        numbers.type("toX", "77");
        numbers.type("toY", "78");
        numbers.type("width", "79");
        numbers.type("height", "80");
        Pulling{shop, kTurn}.drag({30, 300}, Qt::ShiftModifier | Qt::ControlModifier);
        QCOMPARE(shop.project().view()->revision, revision);
        const int steps = isWaiting ? 2 : 1;
        QVERIFY(until([&] { return shop.project().view()->revision == revision + steps; }));
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        geom::Bounds box;
        for (const geom::Bounds& each : boxesOf(shop.project().view()))
            box.include(each);
        QCOMPARE(numbers.shows("width"), isPercent ? str("100") : Numbers::shown(box.width()));
        QCOMPARE(numbers.shows("height"), isPercent ? str("100") : Numbers::shown(box.height()));
        QVERIFY(numbers.isAt(*shop.canvas().reference()));
        QCOMPARE(shop.messages, QStringList{});
    }

    // Turned there and back is not turned, so what was typed stays.
    void typedBeforeATurnToNowhere() {
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.type("toX", "33");
        numbers.type("width", "77");
        Pulling pulling{shop, kTurn};
        const auto both = Qt::ShiftModifier | Qt::ControlModifier;
        pulling.take(both);
        pulling.go({20, 90}, both);
        QCOMPARE(numbers.shows("width"), str("50"));
        QCOMPARE(numbers.shows("toX"), str("10"));
        pulling.go({60, 40}, both);
        pulling.release(both);
        QVERIFY(shop.settles());
        QCOMPARE(frameOf(shop, 0), str("10.00,10.00 60.00,40.00"));
        QCOMPARE(numbers.shows("width"), str("77"));
        QCOMPARE(numbers.shows("toX"), str("33"));
        QTest::keyClick(&numbers.field("width"), Qt::Key_Return);
        QVERIFY(until([&] {
            shop.agent->pump();
            return qAbs(boxesOf(shop.project().view())[0].width() - 77.0) < 1e-6;
        }));
    }

    // A size that was entered is no typed one: it still comes, and the turn is given up for it.
    void enteredBeforeATurn() {
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.part<QCheckBox>("proportional").setChecked(false);
        numbers.enter("width", "100");
        Pulling{shop, kTurn}.drag({20, 90}, Qt::ShiftModifier | Qt::ControlModifier);
        QVERIFY(numbers.brings("10.00,10.00 110.00,40.00"));
        QCOMPARE(numbers.shows("width"), str("100"));
        QCOMPARE(numbers.shows("height"), str("30"));
        QCOMPARE(shop.messages.size(), 1);
    }

    // The height that goes along with a typed width goes with it while the handle is held.
    void bothSizesWhileTurning() {
        QSettings().remove(str("transformTool"));
        Workshop shop(1);
        takeTool(shop);
        const Numbers numbers{shop};
        numbers.type("width", "100");
        QCOMPARE(numbers.shows("height"), str("60"));
        Pulling pulling{shop, kTurn};
        pulling.take(Qt::ControlModifier);
        pulling.go({20, 90}, Qt::ControlModifier);
        const QString width = numbers.shows("width");
        const QString height = numbers.shows("height");
        shop.key(Qt::Key_Escape);
        pulling.release();
        QCOMPARE(numbers.shows("width"), str("100"));
        QCOMPARE(numbers.shows("height"), str("60"));
        QCOMPARE(width, str("50"));
        QCOMPARE(height, str("30"));
    }

    // The strip shows what was clicked while closing waited, also if a refused save ends that.
    void theStripGoesOnAfterARefusedSave() {
        Workshop shop(1);
        QCOMPARE(run(shop.project(), "draw.rectangle",
                     obj({{"on", layerIds(shop)[0]},
                          {"corner", QJsonArray{110, 10}},
                          {"size", QJsonArray{60, 30}}})),
                 QString());
        QVERIFY(until([&] { return objectsIn(shop.project()) == 2; }));
        savedOnce(shop);
        const ShapeStrip strip{shop};
        shop.click({10, 25});
        action(shop.window, "Change Shape")->trigger();
        QVERIFY(strip.becomes("Rectangle width 50 height 30 radius 0"));
        write("b.hbl", "mine");
        const Process host(pidOf(shop.project().path()));
        QVERIFY(host.hold());
        action(shop.window, "Save As...")->trigger();
        const bool isChosen = chooseFile(shop.window, file("b.hbl"));
        action(shop.window, "Close Project")->trigger();
        shop.click({110, 25});
        QVERIFY(host.goOn());
        QVERIFY(isChosen);
        QVERIFY(question(shop.window));
        QVERIFY(strip.becomes("Rectangle width 60 height 30 radius 0"));
        QCOMPARE(shop.window.projectCount(), 1);
    }

    // The host cancels what closing did not wait for. That is no refusal that keeps a project.
    void leavesPastWhatClosingCancels_data() {
        QTest::addColumn<QString>("entry");
        QTest::newRow("save") << str("Save");
        QTest::newRow("save as") << str("Save As...");
        QTest::newRow("export") << str("Export Sheet...");
    }
    void leavesPastWhatClosingCancels() {
        QFETCH(const QString, entry);
        makeFile("a.hbl");
        makeFile("b.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        window.openProject(file("b.hbl"));
        QVERIFY(shows(window, 0) && shows(window, 1));
        const auto agent = join(ProjectPath::of(file("b.hbl"), ProjectPath::For::Existing).value());
        QVERIFY(agent);
        agent->sendCommand("test.slow", obj({{"ms", 60000}}));
        QVERIFY(until([&] {
            agent->pump();
            const auto others = window.project(1)->client().others();
            return others.size() == 1 && !others.front().command.isEmpty();
        }));
        // It waits in the host, behind what the agent does.
        action(window, qPrintable(entry))->trigger();
        if (entry != u"Save")
            QVERIFY(chooseFile(window, file(entry == u"Export Sheet..." ? "c.svg" : "c.hbl")));
        window.close();
        QVERIFY(press(question(window), "Close Without Waiting"));
        QVERIFY(until([&] {
            const auto* box = question(window);
            return box && box->text().contains(str("Close it for them too?"));
        }));
        QVERIFY(press(question(window), "Close"));
        QVERIFY(until([&] {
            agent->pump();
            return window.projectCount() < 2;
        }));
        QVERIFY(until([&] { return window.projectCount() == 0 && !window.isVisible(); }));
    }

    // Closing is asked for again before the host has answered the first time. What is not saved
    // is asked about all the same.
    void closesAgainBeforeTheAnswer() {
        makeFile("a.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0) && draw(window, 0));
        ProjectTab* tab = window.project(0);
        auto& c = const_cast<ProjectClient&>(tab->client());
        action(window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(window, file("none/slow.svg")));
        action(window, "Close Project")->trigger();
        QMessageBox* box = question(window);
        QVERIFY(box && box->text().contains(str("not finished yet")));
        int refused = 0;
        connect(tab, &ProjectTab::closeRefused, tab, [&] {
            if (++refused > 1)
                return;
            QCOMPARE(c.state(), ProjectClient::State::Closing);
            tab->close();
        });
        QThread::msleep(1500); // the window does not hear the answer
        QVERIFY(press(box, "Close Without Waiting"));
        const auto asks = [&] {
            for (const QMessageBox* each : window.findChildren<QMessageBox*>())
                if (each->text().contains(str("Save the changes")))
                    return true;
            return false;
        };
        QVERIFY(until(asks));
        QCOMPARE(refused, 1);
        QTest::qWait(300);
        QCOMPARE(window.projectCount(), 1);
        for (QMessageBox* each : window.findChildren<QMessageBox*>())
            if (each->text().contains(str("Save the changes")))
                QVERIFY(press(each, "Save"));
        QVERIFY(until([&] { return window.projectCount() == 0; }));
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0));
        QCOMPARE(objectsIn(window.project(0)->client()), std::size_t(2));
    }

    // An agent is attached, and the question names it. The refused export takes its place, and
    // the next time the question comes again.
    void aRefusedExportWhileOthersAreNamed() {
        makeFile("a.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0));
        const auto agent = join(ProjectPath::of(file("a.hbl"), ProjectPath::For::Existing).value());
        QVERIFY(agent);
        auto& c = const_cast<ProjectClient&>(window.project(0)->client());
        QVERIFY(until([&] { return c.others().size() == 1; }));
        c.command(str("test.slow"), obj({{"ms", 3000}}), {});
        action(window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(window, file("none/c.svg")));
        action(window, "Close Project")->trigger();
        QVERIFY(press(question(window), "Close Without Waiting"));
        QVERIFY(until([&] {
            const auto* box = question(window);
            return box && box->text().contains(str("Other programs"));
        }));
        QVERIFY(until([&] {
            const auto* box = question(window);
            return box && box->text().contains(str("was not exported"));
        }));
        QCOMPARE(window.findChildren<QMessageBox*>().size(), 1);
        QVERIFY(press(question(window), "OK"));
        QTest::qWait(300);
        QCOMPARE(window.projectCount(), 1);
        QCOMPARE(c.state(), ProjectClient::State::Ready);
        action(window, "Close Project")->trigger();
        QVERIFY(until([&] {
            const auto* box = question(window);
            return box && box->text().contains(str("Other programs"));
        }));
        QVERIFY(press(question(window), "Don't Save"));
        QVERIFY(until([&] {
            agent->pump();
            return window.projectCount() == 0;
        }));
    }

    // The host dies while the person chooses where to save before closing.
    void crashesBehindTheFileDialogOfClosing() {
        MainWindow window(hosts());
        window.show();
        window.newProject({600, 400});
        QVERIFY(shows(window, 0) && draw(window, 0));
        window.close();
        QVERIFY(press(question(window), "Save"));
        QVERIFY(until([&] { return window.findChild<QFileDialog*>(); }));
        QVERIFY(killHost(window.project(0)));
        if (window.findChild<QFileDialog*>())
            QVERIFY(chooseFile(window, file("n.hbl")));
        QTest::qWait(500);
        QCOMPARE(window.projectCount(), 1);
        QVERIFY(press(window.project(0), "Reopen"));
        QVERIFY(shows(window, 0));
        QCOMPARE(objectsIn(window.project(0)->client()), std::size_t(1));
        qDeleteAll(window.findChildren<QMessageBox*>());
        action(window, "Close Project")->trigger();
        QVERIFY(press(question(window), "Don't Save"));
        QVERIFY(until([&] { return window.projectCount() == 0; }));
    }

    // The host is asked about a line that the mouse is over, and is busy. Nobody waits for that.
    void pointingIsNothingToWaitFor() {
        QSettings().remove(str("draw"));
        makeFile("a.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.resize(1200, 800);
        window.show();
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0) && draw(window, 0));
        auto& c = const_cast<ProjectClient&>(window.project(0)->client());
        const auto agent = join(ProjectPath::of(file("a.hbl"), ProjectPath::For::Existing).value());
        QVERIFY(agent);
        action(window, "Text")->trigger();
        auto* place = window.findChild<QComboBox*>(str("place"));
        QVERIFY(place);
        place->setCurrentIndex(1);
        emit place->activated(1);
        agent->sendCommand("test.slow", obj({{"ms", 8000}}));
        QVERIFY(until([&] {
            agent->pump();
            return !c.others().empty() && !c.others().front().command.isEmpty();
        }));
        Canvas& canvas = window.project(0)->canvas();
        QTest::mouseMove(&canvas, canvas.camera().toCanvas({30, 200}).toPoint());
        QTest::mouseMove(&canvas, canvas.camera().toCanvas({30, 10}).toPoint());
        QVERIFY(canvas.drawing() && canvas.drawing()->line());
        action(window, "Close Project")->trigger();
        QMessageBox* box = question(window);
        QVERIFY(box);
        QVERIFY2(box->text().contains(str("Other programs")), qPrintable(box->text()));
    }

    // A file of another project than the shown one exists already, and the window asks. Quitting
    // does not go on past that question.
    void staysWithAQuestionOfAnotherProject_data() {
        QTest::addColumn<QString>("entry");
        QTest::newRow("save as") << str("Save As...");
        QTest::newRow("export") << str("Export Sheet...");
    }
    void staysWithAQuestionOfAnotherProject() {
        QFETCH(const QString, entry);
        makeFile("a.hbl");
        makeFile("b.hbl");
        const bool isExport = entry == u"Export Sheet...";
        const char* name = isExport ? "c.svg" : "c.hbl";
        write(name, "mine");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        window.openProject(file("b.hbl"));
        QVERIFY(shows(window, 0) && shows(window, 1));
        window.findChild<QTabWidget*>()->setCurrentIndex(1);
        auto& a = const_cast<ProjectClient&>(window.project(0)->client());
        auto& b = const_cast<ProjectClient&>(window.project(1)->client());
        const Process host(pidOf(b.path()));
        QVERIFY(host.hold());
        action(window, qPrintable(entry))->trigger();
        QVERIFY(chooseFile(window, file(name)));
        window.findChild<QTabWidget*>()->setCurrentIndex(0);
        action(window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(window, file("slow.svg")));
        QVERIFY(a.isOccupied());
        window.close();
        QTest::qWait(300);
        QVERIFY(host.goOn());
        const auto isAsked = [&] {
            for (const QMessageBox* box : window.findChildren<QMessageBox*>())
                if (box->text().contains(str("There is a file named")))
                    return true;
            return false;
        };
        QVERIFY(until(isAsked));
        QVERIFY(until([&] { return window.projectCount() < 2; }));
        QTest::qWait(1000);
        QVERIFY(window.projectCount() == 1 && isAsked());

        // Quitting again takes the rest.
        QVERIFY(press(question(window), "Cancel"));
        QVERIFY(until([&] { return !isAsked(); }));
        QCOMPARE(window.projectCount(), 1);
        window.close();
        QVERIFY(until([&] { return window.projectCount() == 0 && !window.isVisible(); }));
    }

    // Three projects, and the shown one asks about its changes. The save or the export of
    // another one is refused meanwhile. Each question gets its own answer, and only what the
    // person agreed to closes.
    void quittingEndsWithARefusalElsewhere_data() {
        QTest::addColumn<QString>("entry");
        QTest::addColumn<QString>("answer");
        for (const char* answer : {"Save", "Don't Save", "Cancel"}) {
            QTest::addRow("save as, %s", answer) << str("Save As...") << str(answer);
            QTest::addRow("export, %s", answer) << str("Export Sheet...") << str(answer);
        }
    }
    void quittingEndsWithARefusalElsewhere() {
        QFETCH(const QString, entry);
        QFETCH(const QString, answer);
        for (const char* name : {"a.hbl", "b.hbl", "c.hbl"})
            makeFile(name);
        MainWindow window(hosts());
        window.show();
        for (const char* name : {"c.hbl", "b.hbl", "a.hbl"})
            window.openProject(file(name));
        QVERIFY(shows(window, 0) && shows(window, 1) && shows(window, 2));
        QVERIFY(draw(window, 1, 200) && draw(window, 2, 200));
        const Process host(pidOf(window.project(1)->client().path()));
        window.findChild<QTabWidget*>()->setCurrentIndex(1);
        QVERIFY(host.hold());
        action(window, qPrintable(entry))->trigger();
        QVERIFY(chooseFile(window, file(entry == u"Save As..." ? "none/x.hbl" : "none/x.svg")));
        window.findChild<QTabWidget*>()->setCurrentIndex(2);
        window.close();
        const auto boxWith = [&](const char* words) {
            QMessageBox* found = nullptr;
            for (QMessageBox* box : window.findChildren<QMessageBox*>())
                if (box->text().contains(str(words)))
                    found = box;
            return found;
        };
        QVERIFY(until([&] { return boxWith("Save the changes to a"); }));
        QVERIFY(host.goOn());
        QVERIFY(until([&] { return boxWith("was not "); }));
        QVERIFY(boxWith("Save the changes to a")); // that one is still to be answered
        QVERIFY(press(boxWith("Save the changes to a"), qPrintable(answer)));
        const int left = answer == u"Cancel" ? 3 : 2;
        QVERIFY(until([&] { return window.projectCount() == left; }));
        QTest::qWait(500);
        QCOMPARE(window.projectCount(), left);
        QVERIFY(window.isVisible());
        QVERIFY(press(boxWith("was not "), "OK"));
        QVERIFY(until([&] { return window.findChildren<QMessageBox*>().isEmpty(); }));

        // Quitting again asks about what is not saved, one after the other.
        window.close();
        if (answer == u"Cancel") {
            QVERIFY(until([&] { return boxWith("Save the changes to a"); }));
            QVERIFY(press(boxWith("Save the changes to a"), "Don't Save"));
        }
        QVERIFY(until([&] { return boxWith("Save the changes to b"); }));
        QVERIFY(press(boxWith("Save the changes to b"), "Save"));
        QVERIFY(until([&] { return window.projectCount() == 0 && !window.isVisible(); }));
        MainWindow again(hosts());
        again.openProject(file("a.hbl"));
        again.openProject(file("b.hbl"));
        QVERIFY(shows(again, 0) && shows(again, 1));
        QCOMPARE(objectsIn(again.project(0)->client()), std::size_t(answer == u"Save" ? 2 : 1));
        QCOMPARE(objectsIn(again.project(1)->client()), std::size_t(2));
    }

    // While quitting waits for the shown project, the other one is closed by its cross, or its
    // host dies. Both still end as they do without quitting.
    void quittingWhileAnotherGoesItself_data() {
        QTest::addColumn<QString>("what");
        for (const char* what : {"cross", "cross and refused", "host dies", "own host dies"})
            QTest::newRow(what) << str(what);
    }
    void quittingWhileAnotherGoesItself() {
        QFETCH(const QString, what);
        makeFile("a.hbl");
        makeFile("b.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        window.openProject(file("b.hbl"));
        QVERIFY(shows(window, 0) && shows(window, 1));
        auto* tabs = window.findChild<QTabWidget*>();
        const QPointer<ProjectTab> a = window.project(0);
        const QPointer<ProjectTab> b = window.project(1);
        const Process hostA(pidOf(a->client().path()));
        const Process hostB(pidOf(b->client().path()));
        const bool isRefused = what != u"cross" && what != u"host dies";
        QVERIFY(hostB.hold());
        action(window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(window, file(isRefused ? "none/b.svg" : "b.svg")));
        tabs->setCurrentIndex(0);
        action(window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(window, file("slow.svg")));
        window.close();
        if (what.startsWith(u"cross"))
            emit tabs->tabCloseRequested(1);
        QTest::qWait(200);
        if (what == u"own host dies")
            QVERIFY(hostA.kill());
        QVERIFY(what == u"host dies" ? hostB.kill() : hostB.goOn());
        if (!isRefused) {
            QVERIFY(until([&] { return window.projectCount() == 0 && !window.isVisible(); }));
            return;
        }
        QVERIFY(until([&] {
            const auto boxes = window.findChildren<QMessageBox*>();
            return std::ranges::any_of(boxes, [](const QMessageBox* box) {
                return box->text().contains(str("was not exported"));
            });
        }));
        QTest::qWait(2500);
        QVERIFY(b && window.isVisible());
        QCOMPARE(b->client().state(), ProjectClient::State::Ready);
        QCOMPARE(window.findChildren<QMessageBox*>().size(), 1);
        QVERIFY(press(question(window), "OK"));
        QTest::qWait(100);
        QVERIFY(b);
        window.close();
        QVERIFY(until([&] { return window.projectCount() == 0 && !window.isVisible(); }));
    }

    // Quitting is asked for twice, the second time behind the back of the question.
    void quitsAgainPastTheQuestion() {
        makeFile("a.hbl");
        makeFile("b.hbl");
        write("c.svg", "mine");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        window.openProject(file("b.hbl"));
        QVERIFY(shows(window, 0) && shows(window, 1));
        const Process host(pidOf(window.project(1)->client().path()));
        QVERIFY(host.hold());
        action(window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(window, file("c.svg")));
        window.findChild<QTabWidget*>()->setCurrentIndex(0);
        action(window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(window, file("slow.svg")));
        window.close();
        window.close(); // twice quickly is once
        QTest::qWait(200);
        QVERIFY(host.goOn());
        QMessageBox* box = question(window);
        QVERIFY(box && box->text().contains(str("There is a file named")));
        // Nobody can do this with the mouse: the question is modal.
        QCOMPARE(box->windowModality(), Qt::WindowModal);
        QVERIFY(until([&] { return window.projectCount() < 2; }));
        QTest::qWait(500);
        QCOMPARE(window.projectCount(), 1);
        QVERIFY(press(question(window), "Overwrite"));
        window.close();
        QVERIFY(until([&] { return window.projectCount() == 0 && !window.isVisible(); }));
        QVERIFY(contentOf("c.svg") != QByteArray("mine"));
    }

    // The shown project does not get ready. The question whether to close it without waiting
    // stays when another one is refused something, and it is about the shown one only.
    void quittingWithoutWaitingEndsToo_data() {
        QTest::addColumn<QString>("answer");
        QTest::newRow("closed") << str("Close Without Waiting");
        QTest::newRow("cancelled") << str("Cancel");
    }
    void quittingWithoutWaitingEndsToo() {
        QFETCH(const QString, answer);
        makeFile("a.hbl");
        makeFile("b.hbl");
        MainWindow window(hosts());
        window.show();
        window.openProject(file("a.hbl"));
        window.openProject(file("b.hbl"));
        QVERIFY(shows(window, 0) && shows(window, 1));
        const Process hostA(pidOf(window.project(0)->client().path()));
        const Process hostB(pidOf(window.project(1)->client().path()));
        for (const int i : {1, 0}) {
            window.findChild<QTabWidget*>()->setCurrentIndex(i);
            QVERIFY((i == 1 ? hostB : hostA).hold());
            action(window, "Export Sheet...")->trigger();
            QVERIFY(chooseFile(window, file(i == 1 ? "none/b.svg" : "a.svg")));
        }
        window.close();
        const auto boxWith = [&](const char* words) {
            QMessageBox* found = nullptr;
            for (QMessageBox* box : window.findChildren<QMessageBox*>())
                if (box->text().contains(str(words)))
                    found = box;
            return found;
        };
        QVERIFY(until([&] { return boxWith("Close a"); }));
        QVERIFY(hostB.goOn());
        QVERIFY(until([&] { return boxWith("b.svg was not exported"); }));
        QVERIFY(boxWith("Close a"));
        QVERIFY(press(boxWith("Close a"), qPrintable(answer)));
        QVERIFY(hostA.goOn());
        const int left = answer == u"Cancel" ? 2 : 1;
        QVERIFY(until([&] { return window.projectCount() == left; }));
        QTest::qWait(1500);
        QCOMPARE(window.projectCount(), left);
        QVERIFY(window.isVisible());
        QVERIFY(press(boxWith("b.svg was not exported"), "OK"));
        window.close();
        QVERIFY(until([&] { return window.projectCount() == 0 && !window.isVisible(); }));
    }

    // An export that succeeds says what is not exactly as in the project.
    void staysWithTheNotesOfAnotherProject() {
        makeFile("a.hbl");
        makeFile("b.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        window.openProject(file("b.hbl"));
        QVERIFY(shows(window, 0) && shows(window, 1));
        auto* tabs = window.findChild<QTabWidget*>();
        tabs->setCurrentIndex(1);
        auto& b = const_cast<ProjectClient&>(window.project(1)->client());
        QCOMPARE(run(b, "draw.curve",
                     obj({{"on", str("l1")},
                          {"points", QJsonArray{QJsonArray{0, 100}, QJsonArray{30, 150},
                                                QJsonArray{60, 50}, QJsonArray{90, 100}}}})),
                 QString());
        QCOMPARE(run(b, "project.save", {{str("path"), b.path()}, {str("overwrite"), false}}),
                 QString());
        const Process host(pidOf(b.path()));
        QVERIFY(host.hold());
        action(window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(window, file("b.dxf")));
        tabs->setCurrentIndex(0);
        action(window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(window, file("slow.svg")));
        window.close();
        QTest::qWait(100);
        QVERIFY(host.goOn());
        QMessageBox* box = question(window);
        QVERIFY(box && box->text().contains(str("Not exactly as in the project")));
        QVERIFY(until([&] { return window.projectCount() < 2; }));
        QTest::qWait(500);
        QCOMPARE(window.projectCount(), 1);
    }

    // Or if it is the project itself that is being closed.
    void staysWithItsOwnNotes() {
        makeFile("a.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0));
        auto& a = const_cast<ProjectClient&>(window.project(0)->client());
        QCOMPARE(run(a, "draw.curve",
                     obj({{"on", str("l1")},
                          {"points", QJsonArray{QJsonArray{0, 100}, QJsonArray{30, 150},
                                                QJsonArray{60, 50}, QJsonArray{90, 100}}}})),
                 QString());
        QCOMPARE(run(a, "project.save", {{str("path"), a.path()}, {str("overwrite"), false}}),
                 QString());
        action(window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(window, file("slow.dxf")));
        action(window, "Close Project")->trigger();
        // The question whether to wait comes first, and goes away by itself.
        QMessageBox* box = nullptr;
        QVERIFY(until([&] {
            box = question(window);
            return box && box->text().contains(str("Not exactly as in the project"));
        }));
        QTest::qWait(500);
        QCOMPARE(window.projectCount(), 1);
        box->accept();
        action(window, "Close Project")->trigger();
        QVERIFY(until([&] { return window.projectCount() == 0; }));
    }

    // A curve is an arc in a DXF file, and the export says so.
    static bool drawCurve(MainWindow& window, int index, bool isSaved) {
        auto& c = const_cast<ProjectClient&>(window.project(index)->client());
        return run(c, "draw.curve",
                   obj({{"on", str("l1")},
                        {"points", QJsonArray{QJsonArray{0, 100}, QJsonArray{30, 150},
                                              QJsonArray{60, 50}, QJsonArray{90, 100}}}}))
                   .isEmpty() &&
               (!isSaved ||
                run(c, "project.save", {{str("path"), c.path()}, {str("overwrite"), false}})
                    .isEmpty());
    }
    static QList<QMessageBox*> boxesWith(const MainWindow& window, const char* words) {
        QList<QMessageBox*> found;
        for (QMessageBox* box : window.findChildren<QMessageBox*>())
            if (box->isVisible() && box->text().contains(str(words)))
                found << box;
        return found;
    }

    // Both projects have notes, the one that is closing and the one still to come.
    void staysWithTheNotesOfTwoProjects() {
        makeFile("a.hbl");
        makeFile("b.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        window.openProject(file("b.hbl"));
        QVERIFY(shows(window, 0) && shows(window, 1));
        QVERIFY(drawCurve(window, 0, true) && drawCurve(window, 1, true));
        for (const int i : {1, 0}) {
            window.findChild<QTabWidget*>()->setCurrentIndex(i);
            action(window, "Export Sheet...")->trigger();
            QVERIFY(chooseFile(window, file(i == 1 ? "slow-b.dxf" : "slow-a.dxf")));
        }
        window.close();
        QVERIFY(until([&] { return boxesWith(window, "Not exactly").size() == 2; }));
        QTest::qWait(1500); // no question about waiting comes after it
        QCOMPARE(window.projectCount(), 2);
        QCOMPARE(window.findChildren<QMessageBox*>().size(), 2);
        for (QMessageBox* box : boxesWith(window, "Not exactly"))
            QVERIFY(press(box, "OK"));
        QTest::qWait(300);
        QCOMPARE(window.projectCount(), 2);
        window.close();
        QVERIFY(until([&] { return window.projectCount() == 0 && !window.isVisible(); }));
        QVERIFY(contentOf("slow-a.dxf").contains("ENTITIES"));
        QVERIFY(contentOf("slow-b.dxf").contains("ENTITIES"));
    }

    // The person does not wait, and is asked about the changes when the notes come. Nothing
    // closes unasked, and closing again asks again.
    void notesWhileAskedAboutChanges() {
        makeFile("a.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0) && drawCurve(window, 0, false));
        action(window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(window, file("slow.dxf")));
        window.close();
        QVERIFY(press(question(window), "Close Without Waiting"));
        QVERIFY(until([&] { return !boxesWith(window, "Save the changes").isEmpty(); }));
        QVERIFY(until([&] { return !boxesWith(window, "Not exactly").isEmpty(); }));
        QTest::qWait(300);
        QCOMPARE(boxesWith(window, "Save the changes").size(), 1);
        QCOMPARE(window.projectCount(), 1);
        QVERIFY(window.isVisible());
        QVERIFY(press(boxesWith(window, "Not exactly").front(), "OK"));
        QVERIFY(press(boxesWith(window, "Save the changes").front(), "Cancel"));
        QTest::qWait(300);
        window.close();
        QVERIFY(until([&] { return !boxesWith(window, "Save the changes").isEmpty(); }));
        QVERIFY(press(question(window), "Save"));
        QVERIFY(until([&] { return window.projectCount() == 0 && !window.isVisible(); }));
        MainWindow again(hosts());
        again.openProject(file("a.hbl"));
        QVERIFY(shows(again, 0));
        QCOMPARE(objectsIn(again.project(0)->client()), std::size_t(2));
    }

    // The same with the name of a new project half typed.
    void notesWhileAskedForAName() {
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.newProject({600, 400});
        QVERIFY(shows(window, 0) && drawCurve(window, 0, false));
        action(window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(window, file("slow.dxf")));
        window.close();
        QVERIFY(press(question(window), "Close Without Waiting"));
        QVERIFY(until([&] { return !boxesWith(window, "Save the changes").isEmpty(); }));
        QVERIFY(press(question(window), "Save"));
        QVERIFY(until([&] { return window.findChild<QFileDialog*>() != nullptr; }));
        QVERIFY(boxesWith(window, "Not exactly").isEmpty());
        QVERIFY(until([&] { return !boxesWith(window, "Not exactly").isEmpty(); }));
        QTest::qWait(300);
        QVERIFY(window.findChild<QFileDialog*>());
        QVERIFY(press(boxesWith(window, "Not exactly").front(), "OK"));
        QVERIFY(chooseFile(window, file("new.hbl")));
        QVERIFY(until([&] { return window.projectCount() == 0 && !window.isVisible(); }));
        QVERIFY(QFile::exists(file("new.hbl")));
    }

    // Two exports, and closing waits for both. The person has both notes to read, also if they
    // chose at the question about waiting to stay.
    void staysWithTheNotesOfTwoExports_data() {
        QTest::addColumn<bool>("isCancelled");
        QTest::newRow("waiting") << false;
        QTest::newRow("cancelled") << true;
    }
    void staysWithTheNotesOfTwoExports() {
        QFETCH(const bool, isCancelled);
        makeFile("a.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0) && drawCurve(window, 0, true));
        for (const char* name : {"slow-1.dxf", "slow-2.dxf"}) {
            action(window, "Export Sheet...")->trigger();
            QVERIFY(chooseFile(window, file(name)));
        }
        window.close();
        if (isCancelled)
            QVERIFY(press(question(window), "Cancel"));
        QVERIFY(until([&] { return boxesWith(window, "Not exactly").size() == 2; }));
        QTest::qWait(1500);
        QCOMPARE(window.projectCount(), 1);
        QCOMPARE(window.findChildren<QMessageBox*>().size(), 2);
        for (QMessageBox* box : boxesWith(window, "Not exactly"))
            QVERIFY(press(box, "OK"));
        window.close();
        QVERIFY(until([&] { return window.projectCount() == 0 && !window.isVisible(); }));
    }

    // The person does not wait for the shown one and is asked about its changes. The notes of
    // the other one end quitting, but leave that question alone, and its answer still counts.
    void notesElsewhereWhileAskedAboutChanges_data() {
        QTest::addColumn<QString>("answer");
        for (const char* answer : {"Save", "Don't Save", "Cancel"})
            QTest::newRow(answer) << str(answer);
    }
    void notesElsewhereWhileAskedAboutChanges() {
        QFETCH(const QString, answer);
        makeFile("a.hbl");
        makeFile("b.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        window.openProject(file("b.hbl"));
        QVERIFY(shows(window, 0) && shows(window, 1));
        QVERIFY(drawCurve(window, 0, false) && drawCurve(window, 1, true));
        const Process host(pidOf(window.project(1)->client().path()));
        QVERIFY(host.hold());
        for (const int i : {1, 0}) {
            window.findChild<QTabWidget*>()->setCurrentIndex(i);
            action(window, "Export Sheet...")->trigger();
            QVERIFY(chooseFile(window, file(i == 1 ? "b.dxf" : "slow-a.dxf")));
        }
        window.close();
        QVERIFY(press(question(window), "Close Without Waiting"));
        QVERIFY(until([&] { return !boxesWith(window, "Save the changes to a").isEmpty(); }));
        QVERIFY(until([&] { return boxesWith(window, "Not exactly").size() == 1; }));
        QVERIFY(host.goOn());
        QVERIFY(until([&] { return boxesWith(window, "Not exactly").size() == 2; }));
        QTest::qWait(300);
        QCOMPARE(window.projectCount(), 2);
        QCOMPARE(boxesWith(window, "Save the changes to a").size(), 1);
        QVERIFY(press(boxesWith(window, "Save the changes to a").front(), qPrintable(answer)));
        const int left = answer == u"Cancel" ? 2 : 1;
        QVERIFY(until([&] { return window.projectCount() == left; }));
        QTest::qWait(500);
        QCOMPARE(window.projectCount(), left);
        QVERIFY(window.isVisible());
        QCOMPARE(boxesWith(window, "to b.dxf").size(), 1);
        MainWindow again(hosts());
        if (answer != u"Cancel") {
            again.openProject(file("a.hbl"));
            QVERIFY(shows(again, 0));
            QCOMPARE(objectsIn(again.project(0)->client()), std::size_t(answer == u"Save" ? 2 : 1));
        }
    }

    // The host is told to close before the answer of the export is read.
    void notesWhileTheHostCloses_data() {
        QTest::addColumn<bool>("isSaved");
        QTest::newRow("saved") << true;
        QTest::newRow("unsaved") << false;
    }
    void notesWhileTheHostCloses() {
        QFETCH(const bool, isSaved);
        makeFile("a.hbl");
        makeFile("b.hbl");
        MainWindow window(hosts());
        window.show();
        window.openProject(file("b.hbl"));
        window.openProject(file("a.hbl"));
        QVERIFY(shows(window, 0) && shows(window, 1) && drawCurve(window, 1, isSaved));
        const Process host(pidOf(window.project(1)->client().path()));
        QVERIFY(host.hold());
        action(window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(window, file("a.dxf")));
        window.close();
        QVERIFY(press(question(window), "Close Without Waiting"));
        QVERIFY(host.goOn());
        if (!isSaved) {
            QVERIFY(until([&] {
                return !boxesWith(window, "Save the changes").isEmpty() ||
                       !boxesWith(window, "Not exactly").isEmpty();
            }));
            QTest::qWait(500);
            QCOMPARE(window.projectCount(), 2);
            QCOMPARE(boxesWith(window, "Save the changes").size(), 1);
            QVERIFY(press(boxesWith(window, "Save the changes").front(), "Don't Save"));
        }
        QVERIFY(until([&] { return window.projectCount() == 0 && !window.isVisible(); }));
    }

    // The export runs already when the host is told to close, and it stops that too.
    void leavesPastAnExportThatRuns() {
        makeFile("a.hbl");
        makeFile("b.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        window.openProject(file("b.hbl"));
        QVERIFY(shows(window, 0) && shows(window, 1) && draw(window, 1));
        action(window, "Export Sheet...")->trigger();
        QVERIFY(chooseFile(window, file("none/slow.svg")));
        window.close();
        QVERIFY(press(question(window), "Close Without Waiting"));
        QVERIFY(until([&] {
            const auto* box = question(window);
            return box && box->text().contains(str("Save the changes"));
        }));
        QVERIFY(press(question(window), "Don't Save"));
        QVERIFY(until([&] { return window.projectCount() == 0 && !window.isVisible(); }));
    }

    // A save that this window has not even sent is no reason to stay either.
    void leavesWithASaveThatIsNotSent_data() {
        QTest::addColumn<QString>("answer");
        QTest::newRow("save") << str("Save");
        QTest::newRow("don't save") << str("Don't Save");
    }
    void leavesWithASaveThatIsNotSent() {
        QFETCH(const QString, answer);
        makeFile("a.hbl");
        makeFile("b.hbl");
        Hosts slow = hosts();
        slow.program = str(HOBEL_SLOW_HOST);
        MainWindow window(slow);
        window.show();
        window.openProject(file("a.hbl"));
        window.openProject(file("b.hbl"));
        QVERIFY(shows(window, 0) && shows(window, 1) && draw(window, 1));
        auto& c = const_cast<ProjectClient&>(window.project(1)->client());
        c.command(str("test.slow"), obj({{"ms", answer == u"Save" ? 6000 : 60000}}), {});
        action(window, "Save")->trigger();
        window.close();
        QVERIFY(press(question(window), "Close Without Waiting"));
        QVERIFY(until([&] {
            const auto* box = question(window);
            return box && box->text().contains(str("Save the changes"));
        }));
        QVERIFY(press(question(window), qPrintable(answer)));
        QVERIFY(until([&] { return window.projectCount() == 0 && !window.isVisible(); }));
    }
};

HOBEL_WIDGET_TEST_MAIN(WindowTest)
#include "tst_window.moc"
