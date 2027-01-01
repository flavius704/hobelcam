// SPDX-License-Identifier: EUPL-1.2
// The reviewer's own tests of moving, turning, copying and grouping in the window, with the real
// host program: orders given faster than they are answered, numbers, Undo, and snapping.
#include "proto/registry.h"
#include "shell/canvas.h"
#include "shell/main_window.h"
#include "shell/path_panel.h"
#include "shell/project_client.h"
#include "shell/project_tab.h"
#include "shell/shape_panel.h"
#include "shell/side_panel.h"
#include "shell/transform_panel.h"
#include "support/peer.h"
#include "support/shown.h"
#include "support/widget_test_main.h"

#include <QAction>
#include <QClipboard>
#include <QCursor>
#include <QJsonArray>
#include <QJsonObject>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>

#include <algorithm>
#include <cmath>
#include <memory>
#include <set>

using namespace hobel;
using namespace hobel::shell;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

template <typename Condition> bool until(Condition condition) {
    return QTest::qWaitFor(condition, 20000);
}

// A window with rectangles of 50 x 30 mm, v1 from (10, 10), v2 from (110, 10) and so on.
struct Shop {
    MainWindow window;
    QStringList messages;

    explicit Shop(int rectangles, const char* program = HOBEL_PROGRAM)
        : window(Hosts{proto::Registry::open().value(),
                       str(program),
                       {.find = hobel::test::patientTimes()}}) {
        window.resize(1200, 800);
        window.show();
        window.newProject({600, 400});
        if (!until([&] { return client().view() != nullptr; }))
            qFatal("No project");
        QObject::connect(window.project(0), &ProjectTab::said, &window,
                         [this](const QString& message) { messages << message; });
        for (int i = 0; i < rectangles; ++i)
            run("draw.rectangle", {{str("on"), str("l1")},
                                   {str("corner"), QJsonArray{10 + 100 * i, 10}},
                                   {str("size"), QJsonArray{50, 30}}});
    }

    ProjectClient& client() const {
        return const_cast<ProjectClient&>(window.project(0)->client());
    }
    Canvas& canvas() const { return window.project(0)->canvas(); }
    void run(const char* name, const QJsonObject& args) {
        client().command(str(name), args, [](const auto&) {});
        if (!settles())
            qFatal("No answer");
    }
    // Once everything has been answered and is shown. An order may wait for the picture of the one
    // before it, so that takes as long as there comes something new.
    bool settles() {
        for (int quiet = 0; quiet < 2; ++quiet) {
            const std::int64_t before = client().seen();
            const hobel::test::UpToDate all(client());
            if (!until([&] { return all.isShownBy(client()); }))
                return false;
            if (client().seen() != before)
                quiet = -1;
        }
        return true;
    }
    static QString frame(const std::vector<geom::Contour>& contours) {
        geom::Bounds all;
        for (const geom::Contour& contour : contours)
            all.include(contour.bounds());
        const auto shown = [](double value) { return QString::number(value + 0.0, 'f', 2); };
        return str("%1,%2 %3,%4")
            .arg(shown(all.min.x), shown(all.min.y), shown(all.max.x), shown(all.max.y));
    }
    // What is there, and with a star what of it is selected.
    QStringList drawing() const {
        QStringList all;
        for (const auto& layer : client().view()->sheets[0].layers)
            for (const auto& one : layer.drawables)
                all << frame(one->contours) +
                           (canvas().selection().contains(one->id) ? str(" *") : QString());
        all.sort();
        return all;
    }
    std::vector<std::vector<geom::Contour>> contours() const {
        std::vector<std::vector<geom::Contour>> all;
        for (const auto& layer : client().view()->sheets[0].layers)
            for (const auto& one : layer.drawables)
                all.push_back(one->contours);
        return all;
    }
    void act(const QString& title) const {
        for (QAction* one : window.findChildren<QAction*>())
            if (one->text().section(u'\t', 0, 0).remove(u'&') == title)
                return one->trigger();
        qFatal("There is no %s", qPrintable(title));
    }
    QPoint at(geom::Vec2 point) const { return canvas().camera().toCanvas(point).toPoint(); }
    void click(geom::Vec2 point, Qt::KeyboardModifiers keys = {}) const {
        QTest::mousePress(&canvas(), Qt::LeftButton, keys, at(point));
        QTest::mouseRelease(&canvas(), Qt::LeftButton, keys, at(point));
    }
    // In two steps, so that it is surely a drag.
    void drag(geom::Vec2 from, geom::Vec2 to, Qt::KeyboardModifiers keys = {}) const {
        QTest::mousePress(&canvas(), Qt::LeftButton, {}, at(from));
        for (const QPoint point : {(at(from) + at(to)) / 2 + QPoint(9, 7), at(to)}) {
            QMouseEvent event(QEvent::MouseMove, point, canvas().mapToGlobal(point), Qt::NoButton,
                              Qt::LeftButton, keys);
            QApplication::sendEvent(&canvas(), &event);
        }
        QTest::mouseRelease(&canvas(), Qt::LeftButton, keys, at(to));
    }
    TransformPanel& panel() const {
        for (TransformPanel* one : window.findChildren<TransformPanel*>())
            if (!one->isHidden())
                return *one;
        qFatal("No transform tool");
    }
    void type(const char* field, const QString& number) const {
        auto* line = panel().findChild<QLineEdit*>(str(field));
        QVERIFY(line);
        line->setFocus();
        line->selectAll();
        QTest::keyClicks(line, number);
    }
    // And moves the copy.
    void takeTransformTool() const {
        act(str("Transform Tool"));
        type("byX", str("30"));
        type("byY", str("40"));
    }
    void copy() const {
        takeTransformTool();
        press("copyBy");
        act(str("Select"));
    }
    void draw() const {
        act(str("Rectangle"));
        click({300, 200});
        click({350, 260});
        act(str("Select"));
    }
    // 1200 pairs of lines, and the list of what can be done with them.
    void drawPairs() {
        for (int part = 0; part < 3; ++part) {
            QJsonArray steps;
            const auto line = [&](int x, int y, int toX, int toY) {
                steps.append(
                    QJsonObject{{str("name"), str("draw.line")},
                                {str("args"), QJsonObject{{str("on"), str("l1")},
                                                          {str("from"), QJsonArray{x, y}},
                                                          {str("to"), QJsonArray{toX, toY}}}}});
            };
            for (int i = 0; i < 400; ++i) {
                const int x = 10 + 10 * (i % 40);
                const int y = 60 + 100 * part + 8 * (i / 40);
                line(x, y, x + 2, y);
                line(x + 2, y, x + 2, y + 3);
            }
            run("project.batch", {{str("steps"), steps}});
        }
    }
    // The button that joins all that is there.
    QPushButton& readyToJoin() {
        canvas().selectAll();
        if (!settles())
            qFatal("No answer");
        act(str("By Coincident Nodes..."));
        QPushButton* apply = nullptr;
        if (!until([&] {
                for (PathPanel* panel : window.findChildren<PathPanel*>())
                    apply = panel->findChild<QPushButton*>(str("apply"));
                return apply && apply->isEnabled();
            }))
            qFatal("Nothing to join");
        messages.clear();
        return *apply;
    }
    void order(const QString& what) const {
        if (what == u"arrow")
            QTest::keyClick(&canvas(), Qt::Key_Right);
        else if (what == u"draw")
            draw();
        else if (what == u"first one")
            click({10, 25});
        else
            act(what);
    }
    std::set<doc::Id> there(const char* layer) const {
        std::set<doc::Id> all;
        for (const auto& one : client().view()->sheets[0].layers)
            if (one.id == str(layer))
                for (const auto& each : one.drawables)
                    all.insert(each->id);
        return all;
    }
    void press(const char* button) const {
        QAbstractButton* one = panel().findChild<QAbstractButton*>(str(button));
        QVERIFY(one && one->isEnabled());
        one->click();
    }
};

} // namespace

class ReviewTransformsAtOnce : public QObject {
    Q_OBJECT

private:
    static void row(const char* name, std::initializer_list<const char*> orders) {
        QStringList all;
        for (const char* one : orders)
            all << str(one);
        QTest::newRow(name) << all;
    }
    // What is selected on it stays selected, and the next thing is drawn on another one.
    static void leaveFirstLayer(Shop& shop, const char* how, const char* field, bool value) {
        shop.run("layer.add", {{str("sheet"), str("s1")}, {str("name"), str("Two")}});
        shop.run("layer.set-active", {{str("id"), shop.client().view()->sheets[0].layers[1].id}});
        shop.run(how, {{str("id"), str("l1")}, {str(field), value}});
    }
    void compareWithSlow(const char* program = HOBEL_PROGRAM, const char* fault = nullptr) {
        QFETCH(const QStringList, orders);
        const auto drawn = [&](bool isAtOnce, QStringList& messages) {
            Shop shop(3, program);
            shop.click({10, 25});
            shop.click({110, 25}, Qt::ShiftModifier);
            for (const QString& order : orders) {
                if (order == u"arrow")
                    QTest::keyClick(&shop.canvas(), Qt::Key_Right);
                else if (order == u"other one")
                    shop.click({210, 25});
                else if (order == u"second one")
                    shop.click({110, 25});
                else if (order == u"nothing")
                    QTest::keyClick(&shop.canvas(), Qt::Key_Escape);
                else if (order == u"first one")
                    shop.click({10, 25});
                else if (order == u"first ones") {
                    shop.click({10, 25});
                    shop.click({110, 25}, Qt::ShiftModifier);
                } else if (order == u"copy")
                    shop.copy();
                else if (order == u"take the tool")
                    shop.takeTransformTool();
                else if (order == u"copy with it")
                    shop.press("copyBy");
                else if (order == u"draw")
                    shop.draw();
                else if (order == u"shown") {
                    if (!shop.settles())
                        qFatal("No answer");
                } else if (order == u"hide")
                    leaveFirstLayer(shop, "layer.show", "visible", false);
                else if (order == u"lock")
                    leaveFirstLayer(shop, "layer.lock", "locked", true);
                else if (order == u"another deletes v1")
                    shop.client().command(str("arrange.delete"), {{str("objects"), str("v1")}},
                                          [](const auto&) {});
                else
                    shop.act(order);
                if (!isAtOnce && !shop.settles())
                    qFatal("No answer");
            }
            if (!shop.settles())
                qFatal("No answer");
            messages = shop.messages;
            return shop.drawing();
        };
        QStringList slowly;
        QStringList quickly;
        const QStringList wanted = drawn(false, slowly);
        const QStringList is = drawn(true, quickly);
        if (is != wanted)
            qInfo() << "slowly" << wanted << slowly << "at once" << is << quickly;
        if (fault)
            QEXPECT_FAIL("", fault, Abort);
        QCOMPARE(is, wanted);
    }

private slots:
    void init() {
        QSettings().remove(str("transformTool"));
        QSettings().remove(str("view/snap"));
        // Or what Paste does depends on what was tried before.
        QGuiApplication::clipboard()->clear();
    }

    // Orders given at once leave what they leave when each waits for the one before.
    void asWhenSlow_data() {
        QTest::addColumn<QStringList>("orders");
        const char* const left = "Rotate a Quarter to the Left";
        row("turn, turn", {left, left});
        row("turn, mirror, turn", {left, "Mirror Left and Right", left});
        row("turn, duplicate", {left, "Duplicate"});
        row("turn, undo, turn", {left, "Undo", left});
        row("duplicate, undo", {"Duplicate", "Undo"});
        row("group, undo", {"Group", "Undo"});
        row("duplicate, duplicate", {"Duplicate", "Duplicate"});
        row("duplicate, turn", {"Duplicate", left});
        row("duplicate, delete", {"Duplicate", "Delete"});
        row("duplicate, arrow", {"Duplicate", "arrow"});
        row("duplicate, group", {"Duplicate", "Group"});
        row("group, turn", {"Group", left});
        row("group, duplicate", {"Group", "Duplicate"});
        row("group, ungroup", {"Group", "Ungroup"});
        row("group, delete", {"Group", "Delete"});
        row("group, arrow", {"Group", "arrow"});
        row("three in a row", {"Duplicate", "Duplicate", "Delete"});
        row("many in a row", {"Duplicate", "arrow", "arrow", left, "Group", "arrow", "Duplicate"});
        row("group, ungroup, turn", {"Group", "Ungroup", left});
        row("duplicate, undo, duplicate", {"Duplicate", "Undo", "Duplicate"});
        row("duplicate, to the back", {"Duplicate", "Send to Back"});
        // What the person selects in between is what counts, but only for what comes then.
        row("duplicate, other one, turn", {"Duplicate", "other one", left});
        row("duplicate, turn, other one", {"Duplicate", left, "other one"});
        row("duplicate, turn, other one, arrow", {"Duplicate", left, "other one", "arrow"});
        row("duplicate, group, other one, duplicate",
            {"Duplicate", "Group", "other one", "Duplicate"});
        // By the strip of the transform tool.
        row("copy, delete", {"copy", "Delete"});
        row("copy, arrow", {"copy", "arrow"});
        row("copy, turn, duplicate", {"copy", left, "Duplicate"});
        row("copy, undo, arrow", {"copy", "Undo", "arrow"});
        row("copy, turn, other one", {"copy", left, "other one"});
        // Something new is selected too once it is drawn.
        row("draw, arrow", {"draw", "arrow"});
        row("draw, delete", {"draw", "Delete"});
        row("draw, draw, turn", {"draw", "draw", left});
        row("duplicate, draw, turn", {"Duplicate", "draw", left});
        row("draw, other one, arrow", {"draw", "other one", "arrow"});
        // What was made is gone again by the time the last order comes.
        row("duplicate, undo, delete", {"Duplicate", "Undo", "Delete"});
        row("duplicate, undo, arrow", {"Duplicate", "Undo", "arrow"});
        row("group, undo, turn", {"Group", "Undo", left});
    }
    void asWhenSlow() { compareWithSlow(); }

    // A copy that still waits is left out if something else becomes selected. Then the Delete
    // meant for the copy must not take what is selected instead.
    void leftOutWithWhatFollows_data() {
        QTest::addColumn<QString>("before");
        QTest::addColumn<QString>("after");
        QTest::newRow("draw, delete") << str("draw") << str("Delete");
        QTest::newRow("unite, delete") << str("Unite") << str("Delete");
        QTest::newRow("group, ungroup") << str("Group") << str("Ungroup");
        QTest::newRow("duplicate, turn") << str("Duplicate") << str("Rotate a Quarter to the Left");
    }
    void leftOutWithWhatFollows() {
        QFETCH(const QString, before);
        QFETCH(const QString, after);
        const auto drawn = [&](bool isWhole) {
            Shop shop(3);
            shop.click({10, 25});
            shop.click({110, 25}, Qt::ShiftModifier);
            if (before == u"draw")
                shop.draw();
            else
                shop.act(before);
            if (isWhole) {
                shop.takeTransformTool();
                shop.press("copyBy");
                shop.act(after);
            }
            if (!shop.settles())
                qFatal("No answer");
            if (isWhole)
                [&] {
                    QVERIFY2(shop.messages.contains(
                                 str("What was still waiting to be done was left out. What was to "
                                     "follow was left out too.")),
                             qPrintable(shop.messages.join(str("|"))));
                }();
            return shop.drawing();
        };
        const QStringList wanted = drawn(false);
        QCOMPARE(drawn(true), wanted);
    }

    // What is left out was not to select anything, so what follows is still about the same.
    void turnIsLeftOutAlone() {
        Shop shop(3);
        shop.click({10, 25});
        shop.draw();
        shop.takeTransformTool();
        shop.press("moveBy");
        shop.act(str("Delete"));
        QVERIFY(shop.settles());
        QCOMPARE(shop.drawing().size(), 3);
    }

    // What was pasted is selected when the picture shows it, as what was drawn or copied is.
    void pastedAmongOthers_data() {
        QTest::addColumn<QStringList>("orders");
        row("paste, delete", {"Copy", "shown", "Paste", "Delete"});
        row("paste, arrow", {"Copy", "shown", "Paste", "arrow"});
        row("paste, draw, delete", {"Copy", "shown", "Paste", "draw", "Delete"});
        row("draw, paste, delete", {"Copy", "shown", "draw", "Paste", "Delete"});
        row("paste, paste, delete", {"Copy", "shown", "Paste", "Paste", "Delete"});
        row("paste, draw, undo, delete", {"Copy", "shown", "Paste", "draw", "Undo", "Delete"});
        row("unite, paste, delete", {"Copy", "shown", "Unite", "Paste", "Delete"});
        row("paste, unite, delete", {"Copy", "shown", "Paste", "Unite", "Delete"});
        row("paste, duplicate, delete", {"Copy", "shown", "Paste", "Duplicate", "Delete"});
        // With nothing selected while it is on its way.
        row("cut, paste, delete", {"Cut", "shown", "Paste", "Delete"});
        row("nothing, draw, delete", {"nothing", "shown", "draw", "Delete"});
        row("nothing, delete", {"nothing", "shown", "Delete"});
    }
    void pastedAmongOthers() { compareWithSlow(); }

    // With nothing selected while the first of them is on its way.
    void deletedFromNothing_data() {
        QTest::addColumn<QStringList>("orders");
        row("draw, delete, delete", {"nothing", "shown", "draw", "Delete", "Delete"});
        row("draw, undo, delete", {"nothing", "shown", "draw", "Undo", "Delete"});
        row("draw, other one, delete", {"nothing", "shown", "draw", "other one", "Delete"});
        row("draw, draw, delete", {"nothing", "shown", "draw", "draw", "Delete"});
        row("draw, delete, draw, delete", {"nothing", "shown", "draw", "Delete", "draw", "Delete"});
        row("draw, nothing, delete", {"nothing", "shown", "draw", "nothing", "Delete"});
        row("unite, nothing, draw, delete", {"Unite", "nothing", "draw", "Delete"});
        row("cut, paste, paste, delete", {"Cut", "shown", "Paste", "Paste", "Delete"});
        // Undo takes back a Delete that still waits, and then what was pasted stays selected.
        row("cut, paste, delete, undo", {"Cut", "Paste", "Delete", "Undo", "nothing"});
        // What is selected then is gone already.
        row("copy, delete, undo, undo, draw, delete",
            {"copy", "shown", "Delete", "Undo", "Undo", "draw", "Delete"});
        row("hidden, draw, delete", {"first one", "hide", "shown", "draw", "Delete"});
        row("hidden, paste, delete", {"first one", "Copy", "hide", "shown", "Paste", "Delete"});
        row("locked, draw, delete", {"first one", "lock", "shown", "draw", "Delete"});
        row("locked, paste, delete", {"first one", "Copy", "lock", "shown", "Paste", "Delete"});
        row("locked, delete", {"first one", "lock", "shown", "Delete"});
    }
    void deletedFromNothing() { compareWithSlow(); }
    // Paste waits for what is still on its way to the clipboard, and what comes next does not.
    void pastedBeforeItIsThere_data() {
        QTest::addColumn<QStringList>("orders");
        row("copy, paste", {"first one", "Copy", "Paste"});
        row("cut, paste", {"first one", "Cut", "Paste"});
        row("cut, paste, delete", {"first one", "Cut", "Paste", "Delete"});
        row("copy, paste, delete", {"first one", "Copy", "Paste", "Delete"});
        row("copy, paste, arrow", {"first one", "Copy", "Paste", "arrow"});
        row("copy, paste twice", {"first one", "Copy", "Paste", "Paste", "arrow"});
        row("each copies what was pasted",
            {"first one", "Copy", "Paste", "arrow", "Copy", "Paste", "arrow", "Cut", "Paste"});
        row("copy, paste, duplicate", {"first one", "Copy", "Paste", "Duplicate", "Delete"});
        row("copy, paste, group", {"first ones", "Copy", "Paste", "Group", "arrow"});
        row("copy, paste, unite", {"first ones", "Copy", "Paste", "Unite", "arrow"});
        row("copy, paste, other one, delete",
            {"first one", "Copy", "Paste", "other one", "Delete"});
        row("draw, copy, paste, arrow", {"draw", "Copy", "Paste", "arrow"});
    }
    void pastedBeforeItIsThere() { compareWithSlow(); }
    void pastedFromNothing_data() {
        QTest::addColumn<QStringList>("orders");
        // Nothing is selected when they are given, but something is about to be.
        row("copy, delete, paste, delete", {"first one", "Copy", "Delete", "Paste", "Delete"});
        row("copy, shown, delete, paste, delete",
            {"first one", "Copy", "shown", "Delete", "Paste", "Delete"});
        row("copy, shown, delete, paste", {"first one", "Copy", "shown", "Delete", "Paste"});
        row("cut, paste, arrow", {"first one", "Cut", "Paste", "arrow"});
        row("cut, paste, arrow twice", {"first one", "Cut", "Paste", "arrow", "arrow", "Undo"});
        row("cut, paste, duplicate", {"first one", "Cut", "Paste", "Duplicate"});
        row("cut both, paste, group", {"first ones", "Cut", "Paste", "Group", "arrow"});
        row("nothing, draw, copy, paste", {"nothing", "draw", "Copy", "Paste", "arrow"});
        row("nothing, draw, arrow", {"nothing", "draw", "arrow"});
        row("nothing, draw, cut", {"nothing", "draw", "Cut"});
    }
    void pastedFromNothing() { compareWithSlow(); }
    // Something is about to be selected, but the person has chosen nothing since. So these orders
    // are about nothing, and what follows them is about what was done before.
    void orderedAboutNothing_data() {
        QTest::addColumn<QStringList>("orders");
        row("draw, nothing, group, arrow", {"draw", "nothing", "Group", "arrow"});
        row("copy, paste, nothing, arrow, other one, arrow, cut",
            {"first one", "Copy", "Paste", "nothing", "arrow", "other one", "arrow", "Cut"});
    }
    void orderedAboutNothing() { compareWithSlow(); }
    void followedByUndo_data() {
        QTest::addColumn<QStringList>("orders");
        row("arrow", {"first one", "Copy", "Paste", "nothing", "arrow", "Undo"});
        row("arrow, twice", {"first one", "Copy", "Paste", "nothing", "arrow", "Undo", "Undo"});
        row("duplicate", {"first one", "Copy", "Paste", "nothing", "Duplicate", "Undo"});
        row("delete", {"first one", "Copy", "Paste", "nothing", "Delete", "Undo"});
        row("drawn", {"draw", "nothing", "arrow", "Undo"});
        row("copy", {"first one", "Copy", "Paste", "Copy", "Undo"});
    }
    void followedByUndo() { compareWithSlow(HOBEL_PROGRAM, "Undo does nothing, see M5-78"); }
    void followedByPaste_data() {
        QTest::addColumn<QStringList>("orders");
        row("copy", {"first one", "Copy", "Paste", "nothing", "Copy", "Paste"});
        row("cut", {"first one", "Copy", "Paste", "nothing", "Cut", "Paste"});
        row("paste again",
            {"first one", "Cut", "Paste", "nothing", "Cut", "Paste", "shown", "Paste"});
    }
    void followedByPaste() { compareWithSlow(HOBEL_PROGRAM, "Paste is refused, see M5-78"); }
    // Each that the menu has for what is selected, with nothing selected until the Paste comes.
    void anyOrderFromNothing_data() {
        QTest::addColumn<QStringList>("orders");
        for (const char* order :
             {"Copy", "Group", "Unite", "Send to Back", "Bring to Front",
              "Rotate a Quarter to the Left", "Mirror Left and Right", "draw", "Redo"})
            row(order, {"first ones", "Cut", "Paste", order, "arrow", "Paste"});
        row("undo it", {"first ones", "Cut", "Paste", "arrow", "Undo", "Duplicate"});
        row("other one", {"first one", "Cut", "Paste", "arrow", "other one", "arrow", "Cut"});
        row("in a row", {"first one", "Cut", "Paste", "Cut", "Paste", "Duplicate", "Cut", "Paste"});
    }
    void anyOrderFromNothing() { compareWithSlow(); }
    // What comes on the sheet that was left is not what is ordered about on the other one.
    void orderedOnAnotherSheet() {
        Shop shop(3);
        shop.run("sheet.add", {{str("name"), str("Two")}});
        QVERIFY(shop.settles());
        shop.click({10, 25});
        for (const char* order : {"Copy", "Paste"})
            shop.act(str(order));
        emit shop.window.findChild<SidePanel*>()->sheetAsked(shop.client().view()->sheets[1].id);
        QTest::keyClick(&shop.canvas(), Qt::Key_Right);
        for (const char* order : {"Cut", "Delete", "Rotate a Quarter to the Left"})
            shop.act(str(order));
        QVERIFY(shop.settles());
        QCOMPARE(shop.drawing().size(), 4);
        for (const QString& each : shop.drawing())
            QVERIFY2(each.contains(str("0.00,10.00 ")), qPrintable(each));
    }
    // The key goes down before there is anything to move, and up after it has come.
    void arrowHeldUntilItIsThere() {
        Shop shop(1);
        shop.click({10, 25});
        QVERIFY(shop.settles());
        for (const char* order : {"Cut", "Paste"})
            shop.act(str(order));
        QTest::keyPress(&shop.canvas(), Qt::Key_Right);
        QVERIFY(until([&] { return shop.drawing().size() == 1; }));
        QTest::qWait(100);
        QTest::keyPress(&shop.canvas(), Qt::Key_Right);
        QTest::keyRelease(&shop.canvas(), Qt::Key_Right);
        QVERIFY(shop.settles());
        QCOMPARE(shop.drawing(), QStringList{str("12.00,10.00 62.00,40.00 *")});
    }
    // Whatever becomes of it, the menu does not go on offering orders about nothing.
    void nothingComesAnyMore_data() {
        QTest::addColumn<QStringList>("orders");
        row("paste, undo", {"first one", "Copy", "Paste", "Undo"});
        row("duplicate, undo", {"first one", "Duplicate", "Undo"});
        row("draw, undo", {"draw", "Undo"});
        row("strip, undo", {"first one", "take the tool", "copy with it", "Undo", "Select"});
        row("paste, paste", {"first one", "Copy", "Paste", "Paste", "arrow", "Cut"});
        row("nothing to unite", {"first one", "Unite"});
        row("nothing to ungroup", {"first one", "Ungroup"});
    }
    void nothingComesAnyMore() {
        for (const char* program : {HOBEL_PROGRAM, HOBEL_LATE_VIEWS_HOST}) {
            QFETCH(const QStringList, orders);
            Shop shop(3, program);
            for (const QString& order : orders)
                if (order == u"take the tool")
                    shop.takeTransformTool();
                else if (order == u"copy with it")
                    shop.press("copyBy");
                else
                    shop.order(order);
            QVERIFY(shop.settles());
            QTest::keyClick(&shop.canvas(), Qt::Key_Escape);
            QVERIFY(shop.settles());
            QTest::qWait(50);
            for (QAction* one : shop.window.findChildren<QAction*>())
                if (one->text().section(u'\t', 0, 0).remove(u'&') == u"Cut")
                    QVERIFY2(!one->isEnabled(), program);
        }
    }
    void undoneBeforeItIsThere_data() {
        QTest::addColumn<QStringList>("orders");
        // Undo takes back a Paste that still waits, and then nothing is selected, as later on.
        row("copy, paste, undo", {"first one", "Copy", "Paste", "Undo"});
        row("copy, paste, undo, delete", {"first one", "Copy", "Paste", "Undo", "Delete"});
        row("copy, paste, undo, arrow", {"first one", "Copy", "Paste", "Undo", "arrow"});
        row("copy, paste, paste, undo, delete",
            {"first one", "Copy", "Paste", "Paste", "Undo", "Delete"});
        row("cut, paste, paste, undo, delete",
            {"first one", "Cut", "Paste", "Paste", "Undo", "Delete"});
        row("copy, paste, other one, undo, delete",
            {"first one", "Copy", "Paste", "other one", "Undo", "Delete"});
        row("cut, paste, undo, undo", {"first one", "Cut", "Paste", "Undo", "Undo", "nothing"});
    }
    void undoneBeforeItIsThere() { compareWithSlow(); }
    void pastedAmongOtherOrders_data() {
        QTest::addColumn<QStringList>("orders");
        // What is gone is not what the person selects by selecting nothing.
        row("cut, paste, nothing", {"first one", "Cut", "Paste", "nothing"});
        row("cut, paste, nothing, delete", {"first one", "Cut", "Paste", "nothing", "Delete"});
        row("copy, delete, paste, nothing, delete",
            {"first one", "Copy", "Delete", "Paste", "nothing", "Delete"});
        row("cut both, paste, other one, arrow",
            {"first ones", "Cut", "Paste", "other one", "arrow"});
        row("cut, paste, cut, paste, paste, arrow",
            {"first ones", "Cut", "Paste", "Cut", "Paste", "Paste", "arrow"});
        // One of the two is gone when it is pasted.
        row("copy both, another deletes one, paste, the other, delete",
            {"first ones", "Copy", "shown", "another deletes v1", "Paste", "second one", "Delete"});
        row("copy, lock, cut, paste, delete",
            {"first one", "Copy", "lock", "first one", "Cut", "Paste", "Delete"});
        row("copy, paste, redo, arrow", {"first one", "Copy", "Paste", "Redo", "arrow"});
        // Undo takes back one after the other, and the next Paste is a new one.
        row("copy, paste, delete, undo, undo",
            {"first one", "Copy", "Paste", "Delete", "Undo", "Undo", "nothing"});
        row("copy, paste, arrow, undo, undo",
            {"first one", "Copy", "Paste", "arrow", "Undo", "Undo", "nothing"});
        row("copy, paste, undo, paste, arrow",
            {"first one", "Copy", "Paste", "Undo", "Paste", "arrow"});
        // What the person selects before the Undo stays selected, also if it is the same one.
        row("copy, second one, paste, second one, undo, arrow",
            {"first one", "Copy", "second one", "Paste", "second one", "Undo", "arrow"});
        row("copy, other one, paste, undo, delete",
            {"first one", "Copy", "other one", "Paste", "Undo", "Delete"});
        row("copy, paste, undo, other one, delete",
            {"first one", "Copy", "Paste", "Undo", "other one", "Delete"});
        row("copy, paste, draw, undo, undo, delete",
            {"first one", "Copy", "Paste", "draw", "Undo", "Undo", "Delete"});
        // Nothing is selected then, but the next Paste is going to select something.
        row("copy, paste, undo, paste, duplicate",
            {"first one", "Copy", "Paste", "Undo", "Paste", "Duplicate"});
        row("copy, paste, undo, paste, cut, paste",
            {"first one", "Copy", "Paste", "Undo", "Paste", "Cut", "Paste"});
        // And what something before it still makes does not come back to be selected.
        row("copy, paste, copy, paste, undo, delete",
            {"first one", "Copy", "Paste", "Copy", "Paste", "Undo", "Delete"});
        row("duplicate, copy, paste, undo, delete",
            {"first one", "Duplicate", "Copy", "Paste", "Undo", "Delete"});
        row("draw, copy, paste, undo, delete", {"draw", "Copy", "Paste", "Undo", "Delete"});
        row("copy, paste, undo, undo", {"first one", "Copy", "Paste", "Undo", "Undo"});
        row("arrow, copy, paste, undo, undo",
            {"first one", "arrow", "Copy", "Paste", "Undo", "Undo"});
        row("copy, delete, paste, undo, undo",
            {"first one", "Copy", "Delete", "Paste", "Undo", "Undo"});
    }
    void pastedAmongOtherOrders() { compareWithSlow(); }
    // Given up with the tool it waited behind, and then what the clipboard had is not taken.
    void copiedAndGivenUp() {
        QGuiApplication::clipboard()->setText(
            str("<svg xmlns='http://www.w3.org/2000/svg' width='9mm' height='9mm'>"
                "<path d='M0 0H5V5Z'/></svg>"));
        Shop shop(3);
        shop.click({10, 25});
        QVERIFY(shop.settles());
        const QStringList before = shop.drawing();
        shop.takeTransformTool();
        shop.press("copyBy");
        shop.press("copyBy");
        for (const char* order : {"Copy", "Paste", "Delete", "Select"})
            shop.act(str(order));
        QVERIFY(shop.settles());
        QStringList is = shop.drawing();
        is.replaceInStrings(str(" *"), QString());
        for (QString one : before)
            QVERIFY(is.contains(one.remove(str(" *"))));
        QVERIFY(!is.join(u'|').contains(str(" 5.00,")));
    }
    void pastedWithLatePictures_data() { pastedBeforeItIsThere_data(); }
    void pastedWithLatePictures() { compareWithSlow(HOBEL_LATE_VIEWS_HOST); }
    void pastedFromNothingWithLatePictures_data() { pastedFromNothing_data(); }
    void pastedFromNothingWithLatePictures() { compareWithSlow(HOBEL_LATE_VIEWS_HOST); }
    void undoneWithLatePictures_data() { undoneBeforeItIsThere_data(); }
    void undoneWithLatePictures() { compareWithSlow(HOBEL_LATE_VIEWS_HOST); }
    // Closing waits for it, and what was there before is never taken instead.
    void deletedBeforeClosing_data() {
        QTest::addColumn<QStringList>("orders");
        QTest::addColumn<bool>("isLate");
        QTest::addColumn<QString>("answer");
        QTest::addColumn<int>("left");
        const QString close = str("Close Project");
        const QStringList drawn{str("draw"), str("Delete"), close};
        const QStringList pasted{str("first one"), str("Cut"),    str("shown"),
                                 str("Paste"),     str("Delete"), close};
        const QStringList after{str("draw"), close, str("Delete")};
        for (const bool isLate : {false, true})
            for (const char* answer : {"Save", "Cancel"}) {
                const auto add = [&](const char* name, const QStringList& orders, int left) {
                    QTest::addRow("%s, %s%s", name, answer, isLate ? ", late" : "")
                        << orders << isLate << str(answer) << left;
                };
                add("draw, delete, close", drawn, 2);
                add("cut, paste, delete, close", pasted, 1);
                add("draw, close, delete", after, 2);
                add("close, delete", {close, str("Delete")}, 2);
            }
    }
    void deletedBeforeClosing() {
        QFETCH(const QStringList, orders);
        QFETCH(const bool, isLate);
        QFETCH(const QString, answer);
        QFETCH(const int, left);
        const QTemporaryDir folder;
        const QString path = folder.filePath(str("a.hbl"));
        Shop shop(2, isLate ? HOBEL_LATE_VIEWS_HOST : HOBEL_PROGRAM);
        shop.run("project.save-as", {{str("path"), path}});
        // Something to ask about, whatever comes of the orders.
        shop.run("sheet.add", {{str("name"), str("Two")}});
        const QStringList before = shop.drawing();
        QCOMPARE(before.size(), 2);
        for (const QString& order : orders)
            if (order == u"shown")
                QVERIFY(shop.settles());
            else
                shop.order(order);
        QPushButton* button = nullptr;
        QVERIFY(until([&] {
            for (QMessageBox* box : shop.window.findChildren<QMessageBox*>())
                for (QPushButton* one : box->findChildren<QPushButton*>())
                    if (box->isVisible() && one->text().remove(u'&') == answer)
                        button = one;
            return button != nullptr;
        }));
        button->click();
        if (answer == u"Save") {
            QVERIFY(until([&] { return shop.window.projectCount() == 0; }));
            shop.window.openProject(path);
            QVERIFY(until([&] {
                return shop.window.projectCount() == 1 && shop.client().view() != nullptr;
            }));
        }
        QVERIFY(shop.settles());
        QStringList is = shop.drawing();
        is.replaceInStrings(str(" *"), QString());
        QCOMPARE(is.size(), left);
        for (const QString& one : std::as_const(is))
            QVERIFY(before.contains(one));
    }
    // What is selected on another sheet is not in the way of what is drawn on this one.
    void deletedOnAnotherSheet_data() { manyPasted_data(); }
    void deletedOnAnotherSheet() {
        QFETCH(const bool, isAtOnce);
        Shop shop(1);
        shop.run("sheet.add", {{str("name"), str("Two")}});
        shop.click({10, 25});
        QVERIFY(shop.settles());
        emit shop.window.findChild<SidePanel*>()->sheetAsked(shop.client().view()->sheets[1].id);
        shop.draw();
        if (!isAtOnce)
            QVERIFY(shop.settles());
        shop.act(str("Delete"));
        QVERIFY(shop.settles());
        QCOMPARE(shop.drawing().size(), 1);
        QVERIFY(std::ranges::all_of(shop.client().view()->sheets[1].layers,
                                    [](const auto& layer) { return layer.drawables.empty(); }));
    }
    // Delete is about nodes then, and none are chosen of what has just been pasted.
    void deletedAmongNodes_data() {
        QTest::addColumn<QStringList>("orders");
        row("nodes, delete", {"first one", "Edit Nodes", "shown", "Delete"});
        row("all nodes, delete",
            {"first one", "Edit Nodes", "shown", "Select All", "shown", "Delete"});
        row("nodes, paste, delete",
            {"first one", "Copy", "Edit Nodes", "shown", "Paste", "Delete"});
        row("nothing, nodes, paste, delete",
            {"first one", "Copy", "shown", "nothing", "Edit Nodes", "shown", "Paste", "Delete"});
        row("nodes, cut, paste, delete",
            {"first one", "Edit Nodes", "shown", "Cut", "shown", "Paste", "Delete"});
    }
    void deletedAmongNodes() { compareWithSlow(); }

    // What the person sees selected may not suffer from orders that were meant for a copy.
    void originalsStay_data() {
        QTest::addColumn<QStringList>("orders");
        QTest::addColumn<bool>("isLate");
        const auto add = [](const char* name, std::initializer_list<const char*> orders,
                            bool isLate) {
            QStringList all;
            for (const char* one : orders)
                all << str(one);
            QTest::newRow(name) << all << isLate;
        };
        add("arrow", {"arrow"}, false);
        add("arrow, delete", {"arrow", "Delete"}, false);
        add("delete, delete", {"Delete", "Delete"}, false);
        add("duplicate, delete", {"Duplicate", "Delete"}, false);
        add("unite, delete", {"Unite", "Delete"}, false);
        add("move, copy, delete", {"move with it", "copy with it", "Delete"}, false);
        add("copy, move, delete", {"copy with it", "move with it", "Delete"}, false);
        add("delete, undo", {"Delete", "Undo"}, false);
        add("cut", {"Cut"}, false);
        add("to the front", {"Bring to Front", "Delete"}, false);
        add("paste, delete", {"Paste", "Delete"}, false);
        add("late, delete", {"Delete"}, true);
        add("late, arrow, delete", {"arrow", "Delete"}, true);
        add("late, delete, undo", {"Delete", "Undo"}, true);
        add("late, paste, delete", {"Paste", "Delete"}, true);
    }
    void originalsStay() {
        QFETCH(const QStringList, orders);
        QFETCH(const bool, isLate);
        Shop shop(3, isLate ? HOBEL_LATE_VIEWS_HOST : HOBEL_PROGRAM);
        shop.click({10, 25});
        shop.click({110, 25}, Qt::ShiftModifier);
        shop.act(str("Copy"));
        QVERIFY(shop.settles());
        shop.messages.clear();
        shop.draw();
        shop.takeTransformTool();
        shop.press("copyBy");
        for (const QString& order : orders) {
            if (order == u"arrow")
                QTest::keyClick(&shop.canvas(), Qt::Key_Right);
            else if (order == u"copy with it")
                shop.press("copyBy");
            else if (order == u"move with it")
                shop.press("moveBy");
            else
                shop.act(order);
        }
        QVERIFY(shop.settles());
        QStringList is = shop.drawing();
        is.replaceInStrings(str(" *"), QString());
        QCOMPARE(is.filter(str("300.00,200.00")).size(), 1);
        for (const char* one :
             {"10.00,10.00 60.00,40.00", "110.00,10.00 160.00,40.00", "210.00,10.00 260.00,40.00"})
            QVERIFY2(is.contains(str(one)), one);
        // The Undo has taken back the Delete already, so nothing was to follow.
        const QString rest =
            orders.contains(str("Undo")) ? QString() : str(" What was to follow was left out too.");
        QVERIFY(
            shop.messages.contains(str("What was still waiting to be done was left out.") + rest));
    }

    void deletedWithLatePictures_data() {
        QTest::addColumn<QStringList>("orders");
        row("draw, delete", {"nothing", "shown", "draw", "Delete"});
        row("draw, draw, delete", {"nothing", "shown", "draw", "draw", "Delete"});
        row("copy, delete, undo, undo, draw, delete",
            {"copy", "shown", "Delete", "Undo", "Undo", "draw", "Delete"});
        row("cut, paste, delete", {"Cut", "shown", "Paste", "Delete"});
        row("paste, paste, delete", {"Copy", "shown", "Paste", "Paste", "Delete"});
        row("draw, paste, delete", {"Copy", "shown", "draw", "Paste", "Delete"});
        row("paste, draw, undo, delete", {"Copy", "shown", "Paste", "draw", "Undo", "Delete"});
        row("unite, paste, arrow", {"Copy", "shown", "Unite", "Paste", "arrow"});
        row("paste, unite, delete", {"Copy", "shown", "Paste", "Unite", "Delete"});
    }
    void deletedWithLatePictures() { compareWithSlow(HOBEL_LATE_VIEWS_HOST); }

    // More than the answer names, right behind something else that is not shown yet.
    void manyPasted_data() {
        QTest::addColumn<bool>("isAtOnce");
        QTest::newRow("slowly") << false;
        QTest::newRow("at once") << true;
    }
    void manyPasted() {
        QFETCH(const bool, isAtOnce);
        Shop shop(0);
        shop.drawPairs();
        shop.canvas().selectAll();
        QVERIFY(shop.settles());
        shop.act(str("Cut"));
        QVERIFY(shop.settles());
        QCOMPARE(shop.drawing().size(), 0);
        shop.draw();
        if (!isAtOnce)
            QVERIFY(shop.settles());
        shop.act(str("Paste"));
        if (!isAtOnce)
            QVERIFY(shop.settles());
        shop.act(str("Delete"));
        QVERIFY(shop.settles());
        if (isAtOnce)
            QEXPECT_FAIL("", "What was drawn goes too, see M5-73", Abort);
        QCOMPARE(shop.drawing().size(), 1); // what was drawn
    }

    // In a function of its own, so that the parts of the test take about the same time.
    void moreAsWhenSlow_data() {
        QTest::addColumn<QStringList>("orders");
        const char* const left = "Rotate a Quarter to the Left";
        // One of them keeps its id, the other is gone.
        row("unite, arrow", {"Unite", "arrow"});
        row("unite, delete", {"Unite", "Delete"});
        row("unite, duplicate", {"Unite", "Duplicate"});
        row("unite, duplicate, arrow", {"Unite", "Duplicate", "arrow"});
        row("unite, undo, arrow", {"Unite", "Undo", "arrow"});
        row("duplicate, unite, turn", {"Duplicate", "Unite", left});
        row("unite, other one, arrow", {"Unite", "other one", "arrow"});
        row("unite, undo, delete", {"Unite", "Undo", "Delete"});
        row("unite, undo, redo, arrow", {"Unite", "Undo", "Redo", "arrow"});
        row("unite, first one, arrow", {"Unite", "first one", "arrow"});
        row("unite, other one, delete", {"Unite", "other one", "Delete"});
        row("unite, nothing, delete", {"Unite", "nothing", "Delete"});
        row("unite, arrow, delete", {"Unite", "arrow", "Delete"});
        row("unite, group, arrow", {"Unite", "Group", "arrow"});
        row("copy, unite, arrow", {"copy", "Unite", "arrow"});
        row("duplicate, unite, delete", {"Duplicate", "Unite", "Delete"});
        // Two that select something, one right behind the other.
        row("unite, draw, turn", {"Unite", "draw", left});
        row("unite, draw, delete", {"Unite", "draw", "Delete"});
        row("unite, draw, draw, delete", {"Unite", "draw", "draw", "Delete"});
        row("draw, unite, arrow", {"draw", "first ones", "Unite", "arrow"});
        row("copy, draw, delete", {"copy", "draw", "Delete"});
        row("copy, shown, undo, draw, delete", {"copy", "shown", "Undo", "draw", "Delete"});
        // While nodes are edited a click chooses the next object, too.
        row("nodes, duplicate, other one, first one, turn",
            {"first one", "Edit Nodes", "Duplicate", "other one", "first one", left});
        row("nodes, duplicate, first one, turn",
            {"first one", "Edit Nodes", "Duplicate", "first one", left});
        row("copy, undo, first ones, redo, arrow", {"copy", "Undo", "first ones", "Redo", "arrow"});
        row("duplicate, nothing, delete", {"Duplicate", "nothing", "Delete"});
        // The person goes back to the originals.
        row("duplicate, other one, first ones, delete",
            {"Duplicate", "other one", "first ones", "Delete"});
        row("duplicate, other one, first ones, arrow",
            {"Duplicate", "other one", "first ones", "arrow"});
        row("draw, other one, first ones, delete", {"draw", "other one", "first ones", "Delete"});
        row("duplicate, first ones, delete", {"Duplicate", "first ones", "Delete"});
        // Also if it is what is selected still.
        row("duplicate, the same one, delete", {"first one", "Duplicate", "first one", "Delete"});
        row("duplicate, the same one, arrow", {"first one", "Duplicate", "first one", "arrow"});
        row("draw, the same one, delete", {"first one", "draw", "first one", "Delete"});
        row("copy, first ones, delete", {"copy", "first ones", "Delete"});
        row("duplicate, first ones, duplicate, delete",
            {"Duplicate", "first ones", "Duplicate", "Delete"});
        row("copy, undo, redo, delete", {"copy", "Undo", "Redo", "Delete"});
        row("duplicate, first ones, undo, redo, arrow",
            {"Duplicate", "first ones", "Undo", "Redo", "arrow"});
    }
    void moreAsWhenSlow() { compareWithSlow(); }

    // The answers to all orders are there long before the pictures, which come one by one.
    void withLatePictures_data() {
        QTest::addColumn<QStringList>("orders");
        const char* const left = "Rotate a Quarter to the Left";
        row("unite, draw", {"Unite", "draw"});
        row("unite, draw, turn", {"Unite", "draw", left});
        row("unite, draw, delete", {"Unite", "draw", "Delete"});
        row("unite, draw, draw, delete", {"Unite", "draw", "draw", "Delete"});
        row("draw, draw", {"draw", "draw"});
        row("group", {"Group"});
        row("group, draw, undo", {"Group", "draw", "Undo"});
        row("copy, undo", {"copy", "Undo"});
        row("copy, undo, arrow", {"copy", "Undo", "arrow"});
        // Leaving the tool would leave out the second one, as it waits for the picture.
        const char* const again = "copy with it";
        row("copy twice", {"take the tool", again, again});
        row("copy twice, undo", {"take the tool", again, again, "Undo"});
        row("copy twice, undo, undo", {"take the tool", again, again, "Undo", "Undo"});
        row("copy, undo, redo, arrow", {"copy", "Undo", "Redo", "arrow"});
        row("duplicate, undo, delete", {"Duplicate", "Undo", "Delete"});
    }
    void withLatePictures() { compareWithSlow(HOBEL_LATE_VIEWS_HOST); }
    void chosenWithLatePictures_data() {
        QTest::addColumn<QStringList>("orders");
        // What the person selects meanwhile stays selected.
        row("unite, other one", {"Unite", "other one"});
        row("unite, nothing", {"Unite", "nothing"});
        row("unite, draw, other one", {"Unite", "draw", "other one"});
        row("unite, other one, draw", {"Unite", "other one", "draw"});
        row("copy, undo, other one", {"copy", "Undo", "other one"});
        row("group, other one, delete", {"Group", "other one", "Delete"});
        // Another program takes what was made, or one of what it was made of.
        const char* const gone = "another deletes v1";
        row("unite, gone, delete", {"Unite", gone, "Delete"});
        row("unite, gone, draw, delete", {"Unite", gone, "draw", "Delete"});
        row("draw, gone, delete", {"draw", gone, "Delete"});
        row("copy, gone, delete", {"copy", gone, "Delete"});
    }
    void chosenWithLatePictures() { compareWithSlow(HOBEL_LATE_VIEWS_HOST); }
    void drawnWithLatePictures_data() {
        QTest::addColumn<QStringList>("orders");
        // What was drawn right after the copies, which are followed in another way.
        row("copy, draw", {"copy", "draw"});
        row("copy, draw, delete", {"copy", "draw", "Delete"});
        row("copy, draw, undo", {"copy", "draw", "Undo"});
        row("copy, undo, draw", {"copy", "Undo", "draw"});
        row("copy, undo, draw, delete", {"copy", "Undo", "draw", "Delete"});
        row("copy, shown, undo, draw", {"copy", "shown", "Undo", "draw"});
        row("copy, shown, undo, draw, delete", {"copy", "shown", "Undo", "draw", "Delete"});
        row("copy, other one, draw", {"copy", "other one", "draw"});
        row("draw, undo", {"draw", "Undo"});
        row("draw, undo, draw", {"draw", "Undo", "draw"});
        row("draw, draw, undo", {"draw", "draw", "Undo"});
        row("unite, undo, draw, delete", {"Unite", "Undo", "draw", "Delete"});
        row("unite, draw, undo, undo, delete", {"Unite", "draw", "Undo", "Undo", "Delete"});
        row("unite, draw, nothing, draw", {"Unite", "draw", "nothing", "draw"});
    }
    void drawnWithLatePictures() { compareWithSlow(HOBEL_LATE_VIEWS_HOST); }

    // Copies, drawn shapes and the results of tools among each other, where one wrong step makes
    // the Delete behind them take the wrong ones. A copy or another tool waits for the picture, and
    // an Undo would take back what still waits. So it is shown before, where the step itself is
    // meant.
    void mixedWithLatePictures_data() {
        QTest::addColumn<QStringList>("orders");
        const char* const again = "copy with it";
        const char* const tool = "take the tool";
        row("two copies, draw", {tool, again, "shown", again, "draw", "Delete"});
        row("two copies, undo, draw", {tool, again, again, "Undo", "draw", "Delete"});
        row("two copies, draw, two undos",
            {tool, again, "shown", again, "draw", "Undo", "Undo", "Delete"});
        row("two copies, two undos, redo, draw, undo",
            {tool, again, again, "Undo", "Undo", "Redo", "draw", "Undo", "Delete"});
        row("two copies, shown, two undos, draw",
            {tool, again, again, "shown", "Undo", "Undo", "draw", "Delete"});
        row("copy of copies, undo, draw", {tool, again, "shown", again, "Undo", "draw", "Delete"});
        row("copy, undo, redo, draw, undo",
            {"copy", "shown", "Undo", "shown", "Redo", "draw", "Undo", "Delete"});
        row("copy, draw, undo", {"copy", "draw", "Undo", "Delete"});
        row("copy, draw, two undos", {"copy", "draw", "Undo", "Undo", "Delete"});
    }
    void mixedWithLatePictures() { compareWithSlow(HOBEL_LATE_VIEWS_HOST); }
    void moreMixedWithLatePictures_data() {
        QTest::addColumn<QStringList>("orders");
        const char* const again = "copy with it";
        const char* const tool = "take the tool";
        row("copy, draw, undo, redo", {"copy", "draw", "Undo", "shown", "Redo", "Delete"});
        row("copy, draw, draw, undo", {"copy", "draw", "draw", "Undo", "Delete"});
        row("copy, draw, copy, undo",
            {tool, again, "draw", "shown", tool, again, "Undo", "Delete"});
        row("copy, delete, undo", {"copy", "shown", "Delete", "Undo", "Delete"});
        row("copy, unite, two undos, draw",
            {"copy", "shown", "Unite", "Undo", "Undo", "draw", "Delete"});
        row("copy, duplicate, two undos", {"copy", "shown", "Duplicate", "Undo", "Undo", "Delete"});
        row("unite, copy, draw", {"Unite", "shown", tool, again, "draw", "Delete"});
        row("unite, copy, undo, draw", {"Unite", "shown", tool, again, "Undo", "draw", "Delete"});
        row("draw, copy, two undos", {"draw", "shown", tool, again, "Undo", "Undo", "Delete"});
    }
    void moreMixedWithLatePictures() { compareWithSlow(HOBEL_LATE_VIEWS_HOST); }

    // And the window never sees what was there in between.
    void inOnePicture_data() {
        QTest::addColumn<QStringList>("orders");
        row("unite, draw, delete", {"Unite", "draw", "Delete"});
        row("unite, draw, other one", {"Unite", "draw", "other one"});
        row("unite, gone, draw, delete", {"Unite", "another deletes v1", "draw", "Delete"});
        row("draw, undo, draw", {"draw", "Undo", "draw"});
        row("copy, draw, delete", {"copy", "draw", "Delete"});
        row("copy, undo, arrow", {"copy", "Undo", "arrow"});
    }
    void inOnePicture() {
        qputenv("HOBEL_TEST_ONLY_LAST_VIEW", "1");
        const auto reset = qScopeGuard([] { qunsetenv("HOBEL_TEST_ONLY_LAST_VIEW"); });
        compareWithSlow(HOBEL_LATE_VIEWS_HOST);
    }

    // What was typed about it is refused while the old picture still shows it selected.
    void shapeGoneBeforeThePicture() {
        Shop shop(2, HOBEL_LATE_VIEWS_HOST);
        shop.click({10, 25});
        shop.act(str("Change Shape"));
        ShapePanel* strip = nullptr;
        QVERIFY(until([&] {
            strip = shop.window.findChild<ShapePanel*>();
            return strip && strip->shape();
        }));
        QVERIFY(shop.settles());
        shop.messages.clear();
        shop.client().command(str("arrange.delete"), {{str("objects"), str("v1")}},
                              [](const auto&) {});
        auto* width = strip->findChild<QLineEdit*>(str("width"));
        QVERIFY(width);
        width->setFocus();
        width->selectAll();
        QTest::keyClicks(width, str("80"));
        QTest::keyClick(width, Qt::Key_Return);
        QVERIFY(until([&] { return !shop.messages.isEmpty(); }));
        QVERIFY(shop.settles());
        QCOMPARE(shop.drawing().size(), 1);
        const QString said = shop.messages.join(u' ');
        QVERIFY2(!said.contains(str("about another kind of shape")), qPrintable(said));
        QVERIFY2(said.contains(str("If it is deleted or of another kind now")), qPrintable(said));
    }

    // One of the originals is gone by then, so Duplicate is refused. What was meant for the copies
    // must not happen to the originals, and the person is told.
    void refusedInBetween_data() {
        QTest::addColumn<QStringList>("orders");
        for (const char* const each :
             {"Delete", "arrow", "Duplicate", "Group", "Rotate a Quarter to the Left", "Undo",
              "arrow|Delete", "Group|Undo|Delete", "other one|Delete"})
            QTest::newRow(each) << str(each).split(u'|');
    }
    void refusedInBetween() {
        QFETCH(const QStringList, orders);
        Shop shop(3);
        shop.click({10, 25});
        shop.click({110, 25}, Qt::ShiftModifier);
        QVERIFY(shop.settles());
        shop.messages.clear();
        shop.client().command(str("arrange.delete"), {{str("objects"), str("v1")}},
                              [](const auto&) {});
        shop.act(str("Duplicate"));
        for (const QString& order : orders) {
            if (order == u"arrow")
                QTest::keyClick(&shop.canvas(), Qt::Key_Right);
            else if (order == u"other one")
                shop.click({210, 25});
            else
                shop.act(order);
        }
        QVERIFY(shop.settles());
        QStringList is = shop.drawing();
        is.replaceInStrings(str(" *"), QString());
        qInfo() << is << shop.messages;
        QVERIFY(is.contains(str("110.00,10.00 160.00,40.00")));
        QVERIFY(is.size() <= 2);
        QVERIFY(!shop.messages.isEmpty());
        // And the window goes on as ever.
        shop.click({110, 25});
        shop.act(str("Duplicate"));
        shop.act(str("Delete"));
        QVERIFY(shop.settles());
        QCOMPARE(shop.drawing().size(), is.size());
    }

    // One of them is gone by then, so nothing is united. The other must not suffer for it.
    void uniteRefused_data() {
        QTest::addColumn<QString>("order");
        for (const char* const each : {"Delete", "arrow", "Duplicate"})
            QTest::newRow(each) << str(each);
    }
    void uniteRefused() {
        QFETCH(const QString, order);
        Shop shop(3);
        shop.click({10, 25});
        shop.click({110, 25}, Qt::ShiftModifier);
        QVERIFY(shop.settles());
        shop.messages.clear();
        shop.client().command(str("arrange.delete"), {{str("objects"), str("v1")}},
                              [](const auto&) {});
        shop.act(str("Unite"));
        if (order == u"arrow")
            QTest::keyClick(&shop.canvas(), Qt::Key_Right);
        else
            shop.act(order);
        QVERIFY(shop.settles());
        QStringList is = shop.drawing();
        is.replaceInStrings(str(" *"), QString());
        qInfo() << is << shop.messages;
        QCOMPARE(is,
                 (QStringList{str("110.00,10.00 160.00,40.00"), str("210.00,10.00 260.00,40.00")}));
        QVERIFY(!shop.messages.isEmpty());
    }

    // More objects go than one result names.
    void manyJoined_data() {
        QTest::addColumn<QStringList>("orders");
        QTest::newRow("arrow") << QStringList{str("arrow")};
        QTest::newRow("delete") << QStringList{str("Delete")};
        QTest::newRow("undo, delete") << QStringList{str("Undo"), str("Delete")};
        QTest::newRow("undo, arrow, delete")
            << QStringList{str("Undo"), str("arrow"), str("Delete")};
        QTest::newRow("undo, redo, arrow") << QStringList{str("Undo"), str("Redo"), str("arrow")};
        QTest::newRow("undo, redo, undo, delete")
            << QStringList{str("Undo"), str("Redo"), str("Undo"), str("Delete")};
        QTest::newRow("draw, delete") << QStringList{str("draw"), str("Delete")};
        QTest::newRow("undo, draw, delete") << QStringList{str("Undo"), str("draw"), str("Delete")};
        QTest::newRow("undo, first one, delete")
            << QStringList{str("Undo"), str("first one"), str("Delete")};
    }
    void manyJoined() {
        QFETCH(const QStringList, orders);
        const auto drawn = [&](bool isAtOnce, QStringList& messages) {
            Shop shop(1);
            shop.drawPairs();
            shop.readyToJoin().click();
            for (const QString& order : orders) {
                if (!isAtOnce && !shop.settles())
                    qFatal("No answer");
                shop.order(order);
            }
            if (!shop.settles())
                qFatal("No answer");
            messages = shop.messages;
            return shop.drawing();
        };
        QStringList slowly;
        QStringList quickly;
        const QStringList wanted = drawn(false, slowly);
        const QStringList is = drawn(true, quickly);
        qInfo() << "slowly" << wanted.size() << wanted.first(std::min<qsizetype>(wanted.size(), 2))
                << slowly << "at once" << is.size() << is.first(std::min<qsizetype>(is.size(), 2))
                << quickly;
        QVERIFY(is == wanted);
    }

    // Another program changes the project right before and right behind the Join, and the window
    // hears of all of it at once.
    // Three tests, as together they take too long for one part of them.
    void joinedAmongOthers_data() {
        amongOthers();
        QTest::newRow("some") << 3 << 5 << QStringList() << false;
        QTest::newRow("some, delete") << 3 << 5 << QStringList{str("Delete")} << false;
        QTest::newRow("some, undo, delete")
            << 3 << 5 << QStringList{str("Undo"), str("Delete")} << false;
        // So many that the host sends only the last one, here and in the two behind.
        QTest::newRow("many") << 12 << 60 << QStringList() << false;
    }
    void joinedAmongOthers() { joinWithOthers(); }
    void changedAmongOthers_data() {
        amongOthers();
        QTest::newRow("many, delete") << 12 << 60 << QStringList{str("Delete")} << false;
        QTest::newRow("many, arrow") << 12 << 60 << QStringList{str("arrow")} << false;
    }
    void changedAmongOthers() { joinWithOthers(); }
    void undoneAmongOthers_data() {
        amongOthers();
        QTest::newRow("many, delete, undo")
            << 12 << 60 << QStringList{str("Delete"), str("Undo")} << false;
        QTest::newRow("many, after a refusal") << 12 << 60 << QStringList() << true;
    }
    void undoneAmongOthers() { joinWithOthers(); }

private:
    static void amongOthers() {
        QTest::addColumn<int>("before");
        QTest::addColumn<int>("behind");
        QTest::addColumn<QStringList>("orders");
        QTest::addColumn<bool>("isRefusedBefore");
    }
    void joinWithOthers() {
        QFETCH(const int, before);
        QFETCH(const int, behind);
        QFETCH(const QStringList, orders);
        QFETCH(const bool, isRefusedBefore);
        Shop shop(1);
        shop.drawPairs();
        std::unique_ptr<test::Peer> other;
        proto::HostFinder finder(proto::Registry::open().value(),
                                 *proto::ProjectPath::readUntitled(shop.client().path()),
                                 proto::Role::Mcp, proto::Mode::Open, {});
        connect(&finder, &proto::HostFinder::found, &finder,
                [&] { other = std::make_unique<test::Peer>(finder.take()); });
        finder.start();
        QVERIFY(until([&] { return other != nullptr; }));
        if (isRefusedBefore) {
            // Something was left out some time ago.
            shop.click({10, 25});
            shop.client().command(str("arrange.group"), {{str("objects"), str("v1 v2")}},
                                  [](const auto&) {});
            shop.act(str("Duplicate"));
            shop.act(str("Delete"));
            QVERIFY(shop.settles());
            QVERIFY(shop.messages.last().endsWith(u"What was to follow was left out too."));
            shop.act(str("Undo"));
            QVERIFY(shop.settles());
        }
        QPushButton& apply = shop.readyToJoin();
        const std::set<doc::Id> all = shop.there("l1");
        // Nothing of this is selected. Its pictures are large.
        const QString layer = other->command("layer.add", test::obj({{"sheet", "s1"}}))
                                  .value(str("value"))[str("id")]
                                  .toString();
        for (int part = 0; part < 3; ++part) {
            QJsonArray steps;
            for (int i = 0; i < 1000; ++i)
                steps.append(
                    QJsonObject{{str("name"), str("draw.rectangle")},
                                {str("args"), test::obj({{"on", layer},
                                                         {"corner", QJsonArray{i % 500, 380}},
                                                         {"size", QJsonArray{1, 1}}})}});
            QVERIFY(test::doneAt(other->command("project.batch", {{str("steps"), steps}})) > 0);
        }
        QVERIFY(shop.settles());
        QVERIFY(apply.isEnabled());
        QCOMPARE(shop.canvas().selection().size(), qsizetype(all.size()));
        const auto unseen = [&](const char* name, const QJsonObject& args) {
            const std::int64_t id = other->sendCommand(name, args);
            for (other->pump(); !other->replies.contains(id); other->pump())
                if (!other->socket().waitForReadyRead(20000))
                    qFatal("No answer");
            return test::doneAt(test::Peer::content(other->replies.at(id)));
        };
        const auto moves = [&](int times) {
            std::int64_t revision = 0;
            for (int i = 0; i < times; ++i)
                revision = unseen("transform.move", test::obj({{"objects", str("layer=") + layer},
                                                               {"by", QJsonArray{1, 0}}}));
            return revision;
        };
        std::vector<std::int64_t> pictures;
        connect(&shop.client(), &ProjectClient::viewChanged, &shop.window,
                [&] { pictures.push_back(shop.client().view()->revision); });
        shop.messages.clear();
        const std::int64_t last = moves(before);
        QVERIFY(last > 0);
        apply.click();
        for (const QString& order : orders)
            shop.order(order);
        // Until the host has got it, and nothing longer.
        while (unseen("project.info", {}) == last)
            QCoreApplication::processEvents();
        QCOMPARE(moves(behind), last + 1 + behind);
        QVERIFY(shop.settles());
        const bool isSeen = std::ranges::find(pictures, last + 1) != pictures.end();
        const std::set<doc::Id> left = shop.there("l1");
        const IdSet& is = shop.canvas().selection();
        const std::set<doc::Id> selected(is.begin(), is.end());
        qInfo() << "seen" << isSeen << "left" << left.size() << "selected" << selected.size()
                << shop.messages;
        QCOMPARE(isSeen, behind < 32);
        QCOMPARE(shop.there(layer.toLatin1().constData()).size(), std::size_t(3000));
        const bool isDeleted = orders.startsWith(str("Delete"));
        if (isSeen) {
            QCOMPARE(left.size(), std::size_t(isDeleted ? 0 : 1201));
            QVERIFY(orders.contains(str("Undo")) || selected == left);
            return;
        }
        // What was ordered is not done to a part of them, and the person hears of it.
        QCOMPARE(left.size(), std::size_t(1201));
        QVERIFY(selected.empty());
        const QString said = shop.messages.join(u'|');
        QVERIFY(said.contains(u"There are too many objects to select what is left of them."));
        // An Undo takes back the Delete that still waits, and then there is nothing to leave out.
        QCOMPARE(said.contains(u"What was to follow was left out too."),
                 !orders.isEmpty() && !orders.contains(str("Undo")));
        // And the window goes on as ever.
        shop.click({10, 25});
        shop.act(str("Delete"));
        QVERIFY(shop.settles());
        QCOMPARE(shop.there("l1").size(), std::size_t(1200));
    }

private slots:
    // Another program takes the Join back before the window has shown it. What is ordered behind it
    // is about what the Join has left.
    void joinedAndUndoneByAnother() {
        Shop shop(1);
        shop.drawPairs();
        std::unique_ptr<test::Peer> other;
        proto::HostFinder finder(proto::Registry::open().value(),
                                 *proto::ProjectPath::readUntitled(shop.client().path()),
                                 proto::Role::Mcp, proto::Mode::Open, {});
        connect(&finder, &proto::HostFinder::found, &finder,
                [&] { other = std::make_unique<test::Peer>(finder.take()); });
        finder.start();
        QVERIFY(until([&] { return other != nullptr; }));
        QPushButton& apply = shop.readyToJoin();
        const auto unseen = [&](const char* name) {
            const std::int64_t id = other->sendCommand(name, {});
            for (other->pump(); !other->replies.contains(id); other->pump())
                if (!other->socket().waitForReadyRead(20000))
                    qFatal("No answer");
            return test::doneAt(test::Peer::content(other->replies.at(id)));
        };
        const std::int64_t last = unseen("project.info");
        apply.click();
        shop.act(str("Delete"));
        while (unseen("project.info") == last)
            QCoreApplication::processEvents();
        const std::int64_t undone = unseen("project.undo");
        QVERIFY(shop.settles());
        qInfo() << "undone" << undone - last << "left" << shop.there("l1").size() << "selected"
                << shop.canvas().selection().size() << shop.messages;
        QCOMPARE(undone, last + 2);
        QCOMPARE(shop.there("l1").size(), std::size_t(2401));
        QVERIFY(!shop.messages.filter(str("Nothing was deleted.")).isEmpty());
    }

    // The arrow keys are as quick as ever once what is left is shown.
    void quickAfterUnite() {
        Shop shop(2);
        shop.canvas().selectAll();
        shop.act(str("Unite"));
        QVERIFY(shop.settles());
        QTest::keyClick(&shop.canvas(), Qt::Key_Right);
        QTest::keyClick(&shop.canvas(), Qt::Key_Right);
        const auto snap = shop.canvas().index().snap({12, 10}, 0.01);
        QVERIFY(snap && snap->kind == Snap::Kind::End);
        QVERIFY(shop.settles());
    }

    // As long as nothing new is to be selected, the picture follows each key at once.
    void quickArrows() {
        Shop shop(1);
        shop.click({10, 25});
        const auto isShownAt = [&](geom::Vec2 corner) {
            const auto snap = shop.canvas().index().snap(corner, 0.01);
            return snap && snap->kind == Snap::Kind::End;
        };
        const auto twice = [&](geom::Vec2 corner) {
            QTest::keyClick(&shop.canvas(), Qt::Key_Right);
            QTest::keyClick(&shop.canvas(), Qt::Key_Right);
            return isShownAt(corner + geom::Vec2{2, 0});
        };
        QVERIFY(twice({10, 10}));
        QVERIFY(shop.settles());
        shop.act(str("Duplicate"));
        QVERIFY(shop.settles());
        QVERIFY(twice({22, 20})); // it is over once the copy is there
        QVERIFY(shop.settles());
        shop.copy();
        QVERIFY(shop.settles());
        QVERIFY(twice({54, 60}));
        QVERIFY(shop.settles());
        shop.draw();
        QVERIFY(shop.settles());
        QVERIFY(twice({300, 200}));
        QVERIFY(shop.settles());
        // Also after one that was taken back before it could be seen.
        shop.act(str("Duplicate"));
        shop.act(str("Undo"));
        QVERIFY(shop.settles());
        shop.canvas().selectAll();
        QVERIFY(twice({302, 200}));
        QVERIFY(shop.settles());
    }

    // The keys are about what is selected, also if they are held until that is there.
    void heldArrow() {
        Shop shop(1);
        shop.click({10, 25});
        shop.act(str("Duplicate"));
        QTest::keyPress(&shop.canvas(), Qt::Key_Right);
        QVERIFY(shop.settles());
        QTest::keyRelease(&shop.canvas(), Qt::Key_Right);
        QVERIFY(shop.settles());
        QCOMPARE(shop.drawing(),
                 (QStringList{str("10.00,10.00 60.00,40.00"), str("21.00,20.00 71.00,50.00 *")}));
        // The mouse has hold of what can be seen.
        shop.act(str("Duplicate"));
        shop.drag({21, 35}, {121, 135}, Qt::ControlModifier);
        QVERIFY(shop.settles());
        QStringList frames = shop.drawing();
        QCOMPARE(frames.size(), 3);
        frames.replaceInStrings(str(" *"), QString());
        QVERIFY(frames.contains(str("10.00,10.00 60.00,40.00")));
        QVERIFY(frames.contains(str("31.00,30.00 81.00,60.00")));
        QVERIFY(!frames.contains(str("21.00,20.00 71.00,50.00")));
    }

    // Several objects and a group, about each corner of the box around them, with numbers as they
    // are typed anywhere, and back to the last bit.
    void numbersAndBack_data() {
        QTest::addColumn<QString>("anchor");
        QTest::addColumn<QString>("point");
        for (const char* const mark : {",", "."}) {
            const QString half = str("12") + str(mark) + str("5");
            QTest::addRow("lower left, %s", mark) << str("anchor0") << half;
            QTest::addRow("centre, %s", mark) << str("anchor4") << half;
            QTest::addRow("upper right, %s", mark) << str("anchor8") << half;
        }
    }
    void numbersAndBack() {
        QFETCH(const QString, anchor);
        QFETCH(const QString, point);
        Shop shop(3);
        shop.click({10, 25});
        shop.click({110, 25}, Qt::ShiftModifier);
        shop.act(str("Group"));
        QVERIFY(shop.settles());
        shop.canvas().selectAll();
        const auto before = shop.contours();
        shop.act(str("Transform Tool"));
        shop.press(anchor.toLatin1().constData());
        // The box is from (10, 10) to (260, 40).
        const geom::Vec2 about = anchor == u"anchor0"   ? geom::Vec2{10, 10}
                                 : anchor == u"anchor4" ? geom::Vec2{135, 25}
                                                        : geom::Vec2{260, 40};
        const auto box = [&] {
            geom::Bounds all;
            for (const auto& one : shop.contours())
                for (const geom::Contour& contour : one)
                    all.include(contour.bounds());
            return all;
        };
        const auto isNear = [](double a, double b) { return std::abs(a - b) < 1e-6; };
        shop.type("angle", str("90"));
        shop.press("turn");
        QVERIFY(shop.settles());
        QVERIFY(isNear(box().min.x, about.x - (40 - about.y)));
        QVERIFY(isNear(box().min.y, about.y + (10 - about.x)));
        shop.act(str("Undo"));
        QVERIFY(shop.settles());
        QVERIFY(shop.contours() == before);
        shop.type("byX", point);
        shop.type("byY", str("-") + point);
        shop.press("moveBy");
        QVERIFY(shop.settles());
        QVERIFY(isNear(box().min.x, 22.5) && isNear(box().min.y, -2.5));
        shop.act(str("Undo"));
        QVERIFY(shop.settles());
        QVERIFY(shop.contours() == before);
        shop.type("width", point);
        shop.press("resize");
        QVERIFY(shop.settles());
        const double factor = 12.5 / 250;
        QVERIFY(isNear(box().width(), 12.5) && isNear(box().height(), 1.5));
        QVERIFY(isNear(box().min.x, about.x + (10 - about.x) * factor));
        QVERIFY(isNear(box().min.y, about.y + (10 - about.y) * factor));
        shop.act(str("Undo"));
        QVERIFY(shop.settles());
        QVERIFY(shop.contours() == before);
        // Nothing of no size, and nothing that is too small to be anything.
        for (const char* const none : {"0", "0,0", "-5", "1e-9", "0.0000001"}) {
            shop.type("width", str(none));
            if (auto* button = shop.panel().findChild<QPushButton*>(str("resize"));
                button->isEnabled())
                button->click();
            QVERIFY(shop.settles());
            const bool isSame = shop.contours() == before;
            if (!isSame)
                qInfo() << none << shop.drawing() << shop.messages;
            QVERIFY(isSame);
        }
    }

    // The strip of the Transform menu takes both marks too, and no scale that is none.
    void scalesAsTyped_data() {
        QTest::addColumn<QString>("number");
        QTest::addColumn<double>("width"); // of what were 150 mm, or 0 if it cannot be done
        for (const char* const is : {"50,5", "50.5", " 50,5 "})
            QTest::newRow(is) << str(is) << 75.75;
        for (const char* const is : {"0", "0,0", "-50", "", "1.234,5", "1,2,3", "nan", "inf"})
            QTest::addRow("\"%s\"", is) << str(is) << 0.0;
    }
    void scalesAsTyped() {
        QFETCH(const QString, number);
        QFETCH(const double, width);
        Shop shop(2);
        shop.canvas().selectAll();
        const QStringList before = shop.drawing();
        shop.act(str("Scale..."));
        QLineEdit* line = nullptr;
        for (auto* one : shop.window.findChildren<QLineEdit*>(str("number")))
            if (one->isVisible())
                line = one;
        QVERIFY(line);
        line->setText(number);
        QTest::keyClick(line, Qt::Key_Return);
        QVERIFY(shop.settles());
        if (width == 0.0) {
            QCOMPARE(shop.drawing(), before);
            return;
        }
        geom::Bounds all;
        for (const auto& one : shop.contours())
            all.include(one[0].bounds());
        QVERIFY(std::abs(all.width() - width) < 1e-6);
        QVERIFY(std::abs(all.min.x + all.max.x - 170) < 1e-6);
        QVERIFY(std::abs(all.min.y + all.max.y - 50) < 1e-6);
        shop.act(str("Undo"));
        QVERIFY(shop.settles());
        QCOMPARE(shop.drawing(), before);
    }

    // A pixel can be a thousandth of a mm or several mm. The end is met exactly at all of them.
    void snapsAtEveryZoom_data() {
        QTest::addColumn<double>("factor");
        QTest::addColumn<int>("keys");
        QTest::addColumn<bool>("isOn");
        QTest::addColumn<bool>("isSnapped");
        for (const double factor : {0.2, 1.0, 40.0, 4000.0}) {
            QTest::addRow("%g", factor) << factor << 0 << true << true;
            QTest::addRow("%g, Ctrl", factor)
                << factor << int(Qt::ControlModifier) << true << false;
            QTest::addRow("%g, off", factor) << factor << 0 << false << false;
            QTest::addRow("%g, off, Ctrl", factor)
                << factor << int(Qt::ControlModifier) << false << true;
        }
    }
    void snapsAtEveryZoom() {
        QFETCH(const double, factor);
        QFETCH(const int, keys);
        QFETCH(const bool, isOn);
        QFETCH(const bool, isSnapped);
        Shop shop(0);
        if (!isOn)
            shop.act(str("Snap to Objects"));
        shop.canvas().zoomBy(factor);
        const double pixel = 1.0 / shop.canvas().camera().scale();
        const geom::Vec2 middle{300.0123, 200.0456};
        const geom::Vec2 target = middle + geom::Vec2{100 * pixel, 50 * pixel};
        // Two lines up from the left, the first one is taken at its lower end.
        const auto line = [&](geom::Vec2 from, geom::Vec2 to) {
            shop.run("draw.line", {{str("on"), str("l1")},
                                   {str("from"), QJsonArray{from.x, from.y}},
                                   {str("to"), QJsonArray{to.x, to.y}}});
        };
        line(middle, middle + geom::Vec2{0, 90 * pixel});
        line(target, target + geom::Vec2{70 * pixel, 0});
        const geom::Vec2 end = shop.contours()[1][0].segments()[0].start();
        shop.drag(middle, target + geom::Vec2{-2 * pixel, -2 * pixel}, Qt::KeyboardModifiers(keys));
        QVERIFY(shop.settles());
        const geom::Vec2 is = shop.contours()[0][0].segments()[0].start();
        QVERIFY(geom::distance(is, end) < 5 * pixel);
        QCOMPARE(geom::distance(is, end) < 1e-9, isSnapped);
    }
};

HOBEL_WIDGET_TEST_MAIN(ReviewTransformsAtOnce)
#include "review_transforms_at_once.moc"
