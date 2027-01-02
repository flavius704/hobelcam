// SPDX-License-Identifier: EUPL-1.2
// The reviewer's own tests of three things in the window, with the real host program: "Copy and
// Move", the direction of turns, and removing segments between nodes.
#include "proto/registry.h"
#include "shell/canvas.h"
#include "shell/main_window.h"
#include "shell/node_panel.h"
#include "shell/number_text.h"
#include "shell/project_client.h"
#include "shell/project_tab.h"
#include "shell/transform_panel.h"
#include "support/peer.h"
#include "support/shown.h"
#include "support/waiting.h"
#include "support/widget_test_main.h"

#include <QAction>
#include <QComboBox>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <algorithm>

#include <cmath>
#include <csignal>
#include <cstdint>
#include <memory>
#include <numbers>
#include <optional>

using namespace hobel;
using namespace hobel::shell;
using hobel::proto::Mode;
using hobel::proto::ProjectPath;
using hobel::test::obj;
using hobel::test::Peer;
using hobel::test::str;

namespace {

template <typename Condition> bool until(Condition condition) {
    return hobel::test::waitUntil(condition, hobel::test::kIsSanitized ? 120000 : 20000);
}

// A window with a project of rectangles of 50 x 30 mm, v1 from (10, 10), v2 from (110, 10) and so
// on, and another program on the same project.
struct Shop {
    MainWindow window;
    std::unique_ptr<Peer> agent;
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
        proto::HostFinder finder(proto::Registry::open().value(),
                                 *ProjectPath::readUntitled(client().path()), proto::Role::Mcp,
                                 Mode::Open, {});
        QObject::connect(&finder, &proto::HostFinder::found, &finder,
                         [&] { agent = std::make_unique<Peer>(finder.take()); });
        finder.start();
        if (!until([&] { return agent != nullptr; }))
            qFatal("No second program");
        for (int i = 0; i < rectangles; ++i)
            (void)agent->command("draw.rectangle", obj({{"on", str("l1")},
                                                        {"corner", QJsonArray{10 + 100 * i, 10}},
                                                        {"size", QJsonArray{50, 30}}}));
        if (!has(std::size_t(rectangles)) || !settles())
            qFatal("No rectangles");
    }

    const ProjectClient& client() const { return window.project(0)->client(); }
    Canvas& canvas() const { return window.project(0)->canvas(); }
    std::size_t objects() const {
        std::size_t n = 0;
        for (const auto& layer : client().view()->sheets[0].layers)
            n += layer.drawables.size();
        return n;
    }
    bool has(std::size_t n) {
        const bool does = until([&] {
            agent->pump();
            return objects() == n;
        });
        if (!does)
            qWarning() << objects() << "objects," << messages;
        return does;
    }
    // Once everything has been answered and is shown.
    bool settles() {
        const hobel::test::UpToDate all(const_cast<ProjectClient&>(client()));
        return until([&] {
            agent->pump();
            return all.isShownBy(client());
        });
    }
    QStringList selected() const {
        const IdSet& ids = canvas().selection();
        QStringList all(ids.begin(), ids.end());
        all.sort();
        return all;
    }
    QStringList ids() const {
        QStringList all;
        for (const auto& layer : client().view()->sheets[0].layers)
            for (const auto& one : layer.drawables)
                all << one->id;
        all.sort();
        return all;
    }
    // From the lower left to the upper right corner of the object that is drawn as number i.
    QString frame(std::size_t i) const {
        geom::Bounds all;
        for (const auto& contour : client().view()->sheets[0].layers[0].drawables.at(i)->contours)
            all.include(contour.bounds());
        return str("%1,%2 %3,%4")
            .arg(QString::number(all.min.x, 'f', 2), QString::number(all.min.y, 'f', 2),
                 QString::number(all.max.x, 'f', 2), QString::number(all.max.y, 'f', 2));
    }
    void click(geom::Vec2 point, Qt::KeyboardModifiers keys = {}) const {
        const QPoint at = canvas().camera().toCanvas(point).toPoint();
        QTest::mousePress(&canvas(), Qt::LeftButton, keys, at);
        QTest::mouseRelease(&canvas(), Qt::LeftButton, keys, at);
    }
    void key(Qt::Key which) const { QTest::keyClick(&canvas(), which); }
    void act(const char* title) const {
        for (QAction* one : window.findChildren<QAction*>())
            if (one->text().section(u'\t', 0, 0).remove(u'&') == str(title))
                return one->trigger();
        qFatal("There is no %s", title);
    }
    // The strip of the tool that is in the hand, or null.
    template <typename Panel> Panel* strip() const {
        for (Panel* one : window.findChildren<Panel*>())
            if (!one->isHidden())
                return one;
        return nullptr;
    }
    void type(const char* field, const char* number) const {
        auto* line = strip<TransformPanel>()->template findChild<QLineEdit*>(str(field));
        QVERIFY(line);
        line->setFocus();
        line->selectAll();
        QTest::keyClicks(line, str(number).replace(u'.', QLocale().decimalPoint()));
    }
    QPushButton& button(const char* name) const {
        return *strip<TransformPanel>()->template findChild<QPushButton*>(str(name));
    }
    QToolButton& nodeButton(const char* name) const {
        return *strip<NodePanel>()->template findChild<QToolButton*>(str(name));
    }
    // v1 is selected, and the transform tool is in the hand.
    void takeTransformTool() const {
        click({10, 25});
        act("Transform Tool");
        QVERIFY(strip<TransformPanel>());
    }
    void takeNodeTool(const QStringList& ids) const {
        canvas().selectAll();
        QCOMPARE(selected(), ids);
        act("Edit Nodes");
        QVERIFY(strip<NodePanel>());
        QVERIFY(until([&] {
            return strip<NodePanel>()
                ->template findChild<QLabel*>(str("hint"))
                ->text()
                .startsWith(str("Click a node"));
        }));
    }
    // One more object is there then, and it is the only one that is selected.
    void copy(const char* x) {
        const std::size_t before = objects();
        const QStringList old = ids();
        type("byX", x);
        type("byY", "0");
        QVERIFY(button("copyBy").isEnabled());
        QTest::mouseClick(&button("copyBy"), Qt::LeftButton);
        QVERIFY(has(before + 1));
        QVERIFY(settles());
        QCOMPARE(selected().size(), 1);
        QVERIFY(!old.contains(selected().front()));
    }
};

} // namespace

class ReviewCopies : public QObject {
    Q_OBJECT

private slots:
    void init() { QSettings().remove(str("transformTool")); }

    // A copy that is deleted is not one that was undone: nobody chose the original, and a second
    // Delete must not take it.
    void deletingTheCopyLeavesTheOriginal_data() {
        QTest::addColumn<bool>("isWithTool");
        QTest::newRow("with the transform tool") << true;
        QTest::newRow("later, with the selection tool") << false;
    }
    void deletingTheCopyLeavesTheOriginal() {
        QFETCH(const bool, isWithTool);
        Shop shop(1);
        shop.takeTransformTool();
        shop.copy("100");
        if (!isWithTool)
            shop.act("Select");
        shop.act("Delete");
        QVERIFY(shop.has(1));
        QVERIFY(shop.settles());
        QCOMPARE(shop.ids(), QStringList{str("v1")});
        QCOMPARE(shop.selected(), QStringList{});
        shop.act("Delete");
        QVERIFY(shop.settles());
        QCOMPARE(shop.ids(), QStringList{str("v1")});
    }

    // The same with a row of them.
    void deletingTheLastOfARowLeavesTheOthers() {
        Shop shop(1);
        shop.takeTransformTool();
        for (int i = 0; i < 3; ++i)
            shop.copy("60");
        for (int i = 0; i < 3; ++i) {
            shop.act("Delete");
            QVERIFY(shop.settles());
        }
        QCOMPARE(shop.objects(), std::size_t(3));
    }

    // Neither is one that became something else: its pieces are selected, as without the copying.
    void ungroupingTheCopySelectsItsObjects_data() {
        QTest::addColumn<bool>("isCopied");
        QTest::newRow("the copy") << true;
        QTest::newRow("the group itself") << false;
    }
    void ungroupingTheCopySelectsItsObjects() {
        QFETCH(const bool, isCopied);
        Shop shop(2);
        shop.canvas().selectAll();
        shop.act("Group");
        QVERIFY(shop.has(1));
        QVERIFY(shop.settles());
        const QStringList group = shop.selected();
        QCOMPARE(group.size(), 1);
        shop.act("Transform Tool");
        if (isCopied)
            shop.copy("300");
        shop.act("Ungroup");
        QVERIFY(shop.has(isCopied ? 3 : 2));
        QVERIFY(shop.settles());
        QCOMPARE(shop.selected().size(), 2);
        QCOMPARE(shop.ids().contains(group.front()), isCopied);
    }

    void anotherProgramDeletesTheCopy() {
        Shop shop(1);
        shop.takeTransformTool();
        shop.copy("100");
        (void)shop.agent->command("arrange.delete", obj({{"objects", shop.selected().front()}}));
        QVERIFY(shop.has(1));
        QVERIFY(shop.settles());
        QCOMPARE(shop.selected(), QStringList{});
    }

    // Undone, it is still as it was: the original again, and with a Redo the copy.
    void undoOfADeletedCopy() {
        Shop shop(1);
        shop.takeTransformTool();
        shop.copy("100");
        const QStringList both = shop.ids();
        shop.act("Delete");
        QVERIFY(shop.has(1));
        shop.act("Undo");
        QVERIFY(shop.has(2));
        QVERIFY(shop.settles());
        QCOMPARE(shop.ids(), both);
        shop.act("Undo");
        QVERIFY(shop.has(1));
        QVERIFY(shop.settles());
        QCOMPARE(shop.ids(), QStringList{str("v1")});
    }

    // An Undo of something else says nothing about the copy that is deleted after it, however
    // soon. So the original is not selected, and a second Delete does not take it.
    void deletesAfterAnotherUndo_data() {
        QTest::addColumn<bool>("isByAnother");
        QTest::addColumn<bool>("isAtOnce");
        QTest::newRow("own Undo") << false << false;
        QTest::newRow("own Undo, at once") << false << true;
        QTest::newRow("Undo by the other program") << true << false;
        QTest::newRow("Undo by the other program, at once") << true << true;
    }
    void deletesAfterAnotherUndo() {
        QFETCH(const bool, isByAnother);
        QFETCH(const bool, isAtOnce);
        Shop shop(1);
        shop.takeTransformTool();
        shop.copy("100");
        const QStringList copy = shop.selected();
        shop.type("byY", "50");
        QTest::mouseClick(&shop.button("moveBy"), Qt::LeftButton);
        QVERIFY(shop.settles());
        QCOMPARE(shop.frame(1), str("210.00,60.00 260.00,90.00"));
        if (isByAnother)
            (void)shop.agent->command("project.undo");
        else
            shop.act("Undo");
        if (!isAtOnce) {
            QVERIFY(shop.settles());
            QCOMPARE(shop.frame(1), str("110.00,10.00 160.00,40.00"));
            QCOMPARE(shop.selected(), copy);
        }
        shop.act("Delete");
        shop.act("Delete");
        QVERIFY(shop.settles());
        QVERIFY(shop.ids().contains(str("v1")));
        QVERIFY(!shop.selected().contains(str("v1")));
        shop.act("Delete");
        QVERIFY(shop.settles());
        QVERIFY(shop.ids().contains(str("v1")));
    }

    // The other program undoes something else and then deletes the copy, and the window sees both
    // in one picture. That leads to no original either.
    void undoneAndDeletedInOnePicture() {
        Shop shop(1);
        shop.takeTransformTool();
        shop.copy("100");
        const QString copy = shop.selected().front();
        QJsonArray zigzag;
        for (int i = 0; i < 100; ++i)
            zigzag.append(QJsonArray{0.5 * i, 100 + 10 * (i % 2)});
        const QJsonObject drawn =
            shop.agent->command("draw.polyline", obj({{"on", str("s1")}, {"points", zigzag}}));
        const QString line = drawn.value(str("value")).toObject().value(str("id")).toString();
        QVERIFY(!line.isEmpty());
        const QJsonObject moved = shop.agent->command(
            "transform.move", obj({{"objects", copy}, {"by", QJsonArray{0, 50}}}));
        const std::int64_t first = moved.value(str("revision")).toInteger();
        QVERIFY(first > 0);
        QVERIFY(until([&] { return shop.client().view()->revision == first; }));
        QCOMPARE(shop.selected(), QStringList{copy});
        std::vector<std::int64_t> seen;
        const auto watch = connect(&shop.client(), &ProjectClient::viewChanged, this,
                                   [&] { seen.push_back(shop.client().view()->revision); });
        // The array is too much for the pipe, and the window reads nothing before all is done, as
        // the loop does not run. The host lets up to 32 pictures wait and then keeps the last only.
        const auto runs = [&](const char* name, const QJsonObject& args) -> std::int64_t {
            const std::int64_t id = shop.agent->sendCommand(name, args);
            while (!shop.agent->replies.contains(id)) {
                if (!shop.agent->socket().waitForReadyRead(20000))
                    return -1;
                shop.agent->pump();
            }
            const QJsonObject reply = Peer::content(shop.agent->replies.at(id));
            return reply.value(str("revision")).toInteger();
        };
        QCOMPARE(runs("transform.array", obj({{"objects", line},
                                              {"kind", str("grid")},
                                              {"columns", 100},
                                              {"rows", 90},
                                              {"spacing", QJsonArray{60, 40}}})),
                 first + 1);
        QCOMPARE(runs("project.undo", {}), first + 2);
        QCOMPARE(runs("arrange.delete", obj({{"objects", copy}})), first + 3);
        const std::int64_t last = first + 43;
        for (std::int64_t next = first + 4; next <= last; ++next)
            QCOMPARE(runs("transform.move", obj({{"objects", line}, {"by", QJsonArray{0, 1}}})),
                     next);
        QVERIFY(until([&] { return shop.client().view()->revision == last; }));
        QVERIFY(shop.settles());
        disconnect(watch);
        for (const std::int64_t revision : {first + 2, first + 3})
            QVERIFY(std::ranges::find(seen, revision) == seen.end());
        QCOMPARE(shop.ids(), (QStringList{str("v1"), line}));
        QCOMPARE(shop.selected(), QStringList{});
    }

    // The creation of the copy is undone in one picture with other steps. If all of them were Undos
    // nobody deleted it, and the original is selected as after one Undo. Once 33 pictures wait only
    // the last is shown, so what is to be in it comes soon after the array.
    void undoneInOnePicture_data() {
        QTest::addColumn<QStringList>("then");
        QTest::addColumn<bool>("isOriginalSelected");
        const QString undo = str("project.undo");
        const QStringList undos(35, undo);
        QTest::newRow("only Undos") << undos << true;
        QTest::newRow("a Redo between them")
            << QStringList{str("project.redo"), undo} + undos << false;
        QTest::newRow("another step between them")
            << QStringList{str("transform.move")} + undos << false;
    }
    void undoneInOnePicture() {
        QFETCH(const QStringList, then);
        QFETCH(const bool, isOriginalSelected);
        Shop shop(1);
        QJsonArray zigzag;
        for (int i = 0; i < 100; ++i)
            zigzag.append(QJsonArray{0.5 * i, 100 + 10 * (i % 2)});
        const QString line =
            shop.agent->command("draw.polyline", obj({{"on", str("s1")}, {"points", zigzag}}))
                .value(str("value"))[str("id")]
                .toString();
        const QJsonObject move = obj({{"objects", line}, {"by", QJsonArray{0, 1}}});
        for (int i = 0; i < 36; ++i)
            (void)shop.agent->command("transform.move", move);
        QVERIFY(shop.settles());
        shop.takeTransformTool();
        shop.copy("100");
        const QStringList copy = shop.selected();
        const auto shown = shop.client().view()->revision;
        std::vector<std::int64_t> seen;
        const auto watch = connect(&shop.client(), &ProjectClient::viewChanged, this,
                                   [&] { seen.push_back(shop.client().view()->revision); });
        // The window reads nothing meanwhile, as in the test before.
        auto last = shown;
        const auto run = [&](const QString& name, const QJsonObject& args) {
            const auto id = shop.agent->sendCommand(name.toLatin1().constData(), args);
            for (shop.agent->pump(); !shop.agent->replies.contains(id); shop.agent->pump())
                if (!shop.agent->socket().waitForReadyRead(20000))
                    return false;
            return Peer::content(shop.agent->replies.at(id)).value(str("revision")).toInteger() ==
                   ++last;
        };
        QVERIFY(run(str("transform.array"), obj({{"objects", line},
                                                 {"kind", str("grid")},
                                                 {"columns", 100},
                                                 {"rows", 90},
                                                 {"spacing", QJsonArray{60, 40}}})));
        QVERIFY(run(str("project.undo"), {})); // of the array
        QVERIFY(run(str("project.undo"), {})); // of the copy
        const auto undone = last;
        for (const QString& name : then)
            QVERIFY(run(name, name == u"transform.move" ? move : QJsonObject()));
        QVERIFY(until([&] { return shop.client().view()->revision == last; }));
        QVERIFY(shop.settles());
        disconnect(watch);
        QVERIFY(std::ranges::find(seen, undone) == seen.end());
        QCOMPARE(shop.ids(), (QStringList{str("v1"), line}));
        const QStringList original{str("v1")};
        // On a slow computer the array can come in the same picture. It is no Undo either.
        const bool isArrayApart = std::ranges::find(seen, shown + 1) != seen.end();
        QCOMPARE(shop.selected(), isOriginalSelected && isArrayApart ? original : QStringList{});
        // Pictures come one by one again.
        shop.click({10, 25});
        shop.copy("200");
        shop.act("Undo");
        QVERIFY(shop.has(2));
        QVERIFY(shop.settles());
        QCOMPARE(shop.selected(), original);
        shop.act("Redo");
        QVERIFY(shop.has(3));
        QVERIFY(shop.settles());
        QCOMPARE(shop.selected().size(), 1);
        QVERIFY(shop.selected() != original);
    }

    // The window says why none of them is selected, and an Undo afterwards is about the copying.
    void tooManyCopiesToSelect() {
        Shop shop(1, HOBEL_MANY_COPIES_HOST);
        shop.takeTransformTool();
        shop.type("byX", "100");
        shop.type("byY", "0");
        QTest::mouseClick(&shop.button("copyBy"), Qt::LeftButton);
        QVERIFY(shop.has(2));
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY2(shop.messages.front().contains(str("too many copies")),
                 qPrintable(shop.messages.front()));
        const QStringList original{str("v1")};
        QCOMPARE(shop.selected(), original);
        shop.act("Undo");
        QVERIFY(shop.has(1));
        QVERIFY(shop.settles());
        QCOMPARE(shop.ids(), original);
        QCOMPARE(shop.selected(), original);
        QCOMPARE(shop.messages.size(), 1);
    }

    // Back and forth over a copy, and then over a copy that was deleted.
    void walksOverADeletedCopy_data() {
        QTest::addColumn<bool>("isByAnother");
        QTest::newRow("this window") << false;
        QTest::newRow("the other program") << true;
    }
    void walksOverADeletedCopy() {
        QFETCH(const bool, isByAnother);
        Shop shop(1);
        const auto step = [&](const char* title, const char* command, std::size_t objects) {
            if (isByAnother)
                (void)shop.agent->command(command);
            else
                shop.act(title);
            QVERIFY(shop.has(objects));
            QVERIFY(shop.settles());
        };
        const QStringList original{str("v1")};
        shop.takeTransformTool();
        shop.copy("100");
        const QStringList copy = shop.selected();
        for (int i = 0; i < 2; ++i) {
            step("Undo", "project.undo", 1);
            QCOMPARE(shop.selected(), original);
            step("Redo", "project.redo", 2);
            QCOMPARE(shop.selected(), copy);
        }
        shop.act("Delete");
        QVERIFY(shop.has(1));
        QVERIFY(shop.settles());
        for (int i = 0; i < 2; ++i) {
            QCOMPARE(shop.selected(), QStringList{});
            step("Undo", "project.undo", 2);
            QCOMPARE(shop.selected(), QStringList{});
            step("Undo", "project.undo", 1);
            QCOMPARE(shop.selected(), QStringList{});
            step("Redo", "project.redo", 2);
            QCOMPARE(shop.selected(), QStringList{});
            // It is there again, so whoever selects it can have it deleted by the Redo.
            shop.click({110, 25});
            QCOMPARE(shop.selected(), copy);
            step("Redo", "project.redo", 1);
        }
        QCOMPARE(shop.selected(), QStringList{});
        shop.act("Delete");
        QVERIFY(shop.settles());
        QCOMPARE(shop.ids(), original);
    }

    // Without waiting for any answer.
    void deletesAndUndoesAtOnce() {
        Shop shop(1);
        shop.takeTransformTool();
        shop.copy("100");
        const QStringList both = shop.ids();
        shop.act("Delete");
        shop.act("Undo");
        QVERIFY(shop.settles());
        QVERIFY(shop.has(2));
        QCOMPARE(shop.ids(), both);
        QVERIFY(!shop.selected().contains(str("v1")));
        shop.act("Undo");
        QVERIFY(shop.has(1));
        QVERIFY(shop.settles());
        QCOMPARE(shop.ids(), QStringList{str("v1")});
    }

    // Of three in a row the middle one is deleted. Then all goes back, and forth again.
    void deletesTheMiddleOfARow() {
        Shop shop(1);
        shop.takeTransformTool();
        QStringList made;
        for (int i = 0; i < 3; ++i) {
            shop.copy("100");
            made << shop.selected();
        }
        shop.click({210, 25});
        QCOMPARE(shop.selected(), made.mid(1, 1));
        shop.act("Delete");
        QVERIFY(shop.has(3));
        QVERIFY(shop.settles());
        QCOMPARE(shop.selected(), QStringList{});
        shop.click({310, 25});
        QCOMPARE(shop.selected(), made.mid(2, 1));
        shop.act("Undo"); // the middle one is back
        QVERIFY(shop.has(4));
        QVERIFY(shop.settles());
        QCOMPARE(shop.selected(), made.mid(2, 1));
        for (int i = 2; i >= 0; --i) {
            shop.act("Undo");
            QVERIFY(shop.has(std::size_t(i + 1)));
            QVERIFY(shop.settles());
            QCOMPARE(shop.selected(), i > 0 ? made.mid(i - 1, 1) : QStringList{str("v1")});
        }
        for (int i = 0; i < 3; ++i) {
            shop.act("Redo");
            QVERIFY(shop.has(std::size_t(i + 2)));
            QVERIFY(shop.settles());
            QCOMPARE(shop.selected(), made.mid(i, 1));
        }
    }

    // Ungrouped, grouped again by an Undo, and undone itself.
    void undoesUngroupingACopy() {
        Shop shop(2);
        shop.canvas().selectAll();
        shop.act("Group");
        QVERIFY(shop.has(1));
        QVERIFY(shop.settles());
        const QStringList group = shop.selected();
        shop.act("Transform Tool");
        shop.copy("300");
        shop.act("Ungroup");
        QVERIFY(shop.has(3));
        QVERIFY(shop.settles());
        for (const std::size_t left : {std::size_t(2), std::size_t(1)}) {
            shop.act("Undo");
            QVERIFY(shop.has(left));
            QVERIFY(shop.settles());
            QVERIFY(!shop.selected().contains(group.front()));
        }
        shop.act("Delete");
        QVERIFY(shop.settles());
        QCOMPARE(shop.ids(), group);
    }

    // The window took it away already, and the project refuses.
    void aRefusedDeletionDoesNotLeadToTheOriginal() {
        Shop shop(1);
        shop.takeTransformTool();
        shop.copy("100");
        const QStringList both = shop.ids();
        const auto id =
            shop.agent->sendCommand("layer.lock", obj({{"id", str("l1")}, {"locked", true}}));
        for (shop.agent->pump(); !shop.agent->replies.contains(id); shop.agent->pump())
            QVERIFY(shop.agent->socket().waitForReadyRead(20000));
        shop.act("Delete");
        QVERIFY(shop.settles());
        QVERIFY(shop.has(2));
        QCOMPARE(shop.ids(), both);
        QVERIFY(!shop.selected().contains(str("v1")));
        QCOMPARE(shop.messages.size(), 1);
        (void)shop.agent->command("project.undo"); // of the locking
        QVERIFY(shop.settles());
        QVERIFY(!shop.selected().contains(str("v1")));
        QCOMPARE(shop.ids(), both);
    }

    // The host is gone right after an Undo that the window never saw. Nothing of that is left
    // over for the project that comes back.
    void theHostDiesAfterAnUndo() {
        Shop shop(1);
        shop.takeTransformTool();
        shop.copy("100");
        ProjectTab* const tab = shop.window.project(0);
        const auto pid =
            static_cast<pid_t>(proto::Registry::open()
                                   .value()
                                   .find(*ProjectPath::readUntitled(shop.client().path()))
                                   .value()
                                   ->pid);
        shop.act("Undo");
        QCOMPARE(::kill(pid, SIGKILL), 0);
        QVERIFY(until([&] { return tab->client().state() == ProjectClient::State::Ended; }));
        QPushButton* reopen = nullptr;
        QVERIFY(until([&] {
            for (QPushButton* one : tab->findChildren<QPushButton*>())
                if (one->isVisible() && one->text().remove(u'&') == str("Reopen"))
                    reopen = one;
            return reopen != nullptr;
        }));
        reopen->click();
        const auto answered = [&] {
            const hobel::test::UpToDate all(const_cast<ProjectClient&>(tab->client()));
            return until([&] { return all.isShownBy(tab->client()); });
        };
        QVERIFY(until([&] {
            return tab->client().state() == ProjectClient::State::Ready && tab->client().view();
        }));
        QVERIFY(answered());
        QCOMPARE(shop.selected(), QStringList{});
        // Whether the Undo was done in time is not known. A new copy tells the same as ever.
        const std::size_t before = shop.objects();
        QVERIFY(before == 1 || before == 2);
        shop.takeTransformTool();
        shop.type("byX", "200");
        shop.type("byY", "0");
        QTest::mouseClick(&shop.button("copyBy"), Qt::LeftButton);
        QVERIFY(until([&] { return shop.objects() == before + 1; }));
        QVERIFY(answered());
        QCOMPARE(shop.selected().size(), 1);
        QVERIFY(!shop.selected().contains(str("v1")));
        shop.act("Delete");
        QVERIFY(answered());
        QCOMPARE(shop.objects(), before);
        QVERIFY(!shop.selected().contains(str("v1")));
        // The host says a moment later that what is gone is not selected.
        QVERIFY(until([&] { return shop.selected().isEmpty(); }));
        // And an Undo in the project that came back leads to the original as before.
        shop.click({10, 25});
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        QTest::mouseClick(&shop.button("copyBy"), Qt::LeftButton);
        QVERIFY(until([&] { return shop.objects() == before + 1; }));
        QVERIFY(answered());
        QVERIFY(!shop.selected().contains(str("v1")));
        shop.act("Undo");
        QVERIFY(until([&] { return shop.objects() == before; }));
        QVERIFY(answered());
        QCOMPARE(shop.selected(), QStringList{str("v1")});
    }

    void copiesByADecimalNumber() {
        Shop shop(1);
        shop.takeTransformTool();
        const auto revision = shop.client().view()->revision;
        shop.copy("62.5");
        QCOMPARE(shop.client().view()->revision, revision + 1);
        QCOMPARE(shop.frame(0), str("10.00,10.00 60.00,40.00"));
        QCOMPARE(shop.frame(1), str("72.50,10.00 122.50,40.00"));
        QCOMPARE(shop.messages, QStringList{});
    }

    // The other program sees one change, and what it selected stays so.
    void anotherProgramSeesOneChange() {
        Shop shop(2);
        QVERIFY(!shop.agent->call("view.subscribe").contains(str("code")));
        QVERIFY(shop.agent->sees(shop.client().view()->revision));
        shop.takeTransformTool();
        const auto seen = shop.agent->revisions.size();
        shop.copy("300");
        const auto revision = shop.client().view()->revision;
        QVERIFY(shop.agent->sees(revision));
        QCOMPARE(shop.agent->revisions.size(), seen + 1);
        // Its Undo takes the copy away, and the window goes back to the original.
        (void)shop.agent->command("project.undo");
        QVERIFY(shop.has(2));
        QVERIFY(shop.settles());
        QCOMPARE(shop.selected(), QStringList{str("v1")});
    }

    void doesNotCopyFromALockedLayer() {
        Shop shop(1);
        shop.takeTransformTool();
        shop.type("byX", "100");
        // Locked by the other program, before the window can read of it.
        const auto id =
            shop.agent->sendCommand("layer.lock", obj({{"id", str("l1")}, {"locked", true}}));
        for (shop.agent->pump(); !shop.agent->replies.contains(id); shop.agent->pump())
            QVERIFY(shop.agent->socket().waitForReadyRead(20000));
        QVERIFY(!Peer::content(shop.agent->replies.at(id)).contains(str("code")));
        QTest::mouseClick(&shop.button("copyBy"), Qt::LeftButton);
        QVERIFY(shop.settles());
        QCOMPARE(shop.objects(), std::size_t(1));
        QCOMPARE(shop.messages.size(), 1);
        QVERIFY2(shop.messages.front().contains(str("locked")), qPrintable(shop.messages.front()));
    }

    // What was pressed before the project is closed is not lost without a word: it is in the file.
    void closesWhileCopiesWait() {
        const QTemporaryDir folder;
        const QString file = folder.filePath(str("copies.hbl"));
        Shop shop(1);
        (void)shop.agent->command("project.save-as", obj({{"path", file}}));
        QVERIFY(shop.settles());
        shop.takeTransformTool();
        shop.type("byX", "20");
        shop.type("byY", "0");
        for (int i = 0; i < 5; ++i)
            QTest::mouseClick(&shop.button("copyBy"), Qt::LeftButton);
        shop.act("Close Project");
        // Only the last answer can say whether there is something to save.
        // If that takes long, the window first offers to close without waiting for it, and takes
        // the offer back by itself.
        const auto saves = [](const QAbstractButton* each) {
            return each->text().remove(u'&') == u"Save";
        };
        QMessageBox* asked = nullptr;
        QVERIFY(until([&] {
            shop.agent->pump();
            for (QMessageBox* box : shop.window.findChildren<QMessageBox*>())
                if (box->isVisible() && std::ranges::any_of(box->buttons(), saves))
                    asked = box;
            return asked != nullptr;
        }));
        // The picture may come after the answer, but no copy may be made after the question.
        const std::int64_t known = shop.client().seen();
        QVERIFY(shop.has(6));
        QCOMPARE(shop.client().view()->revision, known);
        QTest::mouseClick(asked->button(QMessageBox::Cancel), Qt::LeftButton);
        QVERIFY(shop.settles());
        QCOMPARE(shop.window.projectCount(), 1);
        QCOMPARE(shop.messages, QStringList{});
    }

    void turnsInTheDirectionThatIsChosen_data() {
        QTest::addColumn<int>("direction");
        QTest::addColumn<QByteArray>("angle");
        QTest::newRow("counter-clockwise") << 0 << QByteArray("90");
        QTest::newRow("counter-clockwise, below 0") << 0 << QByteArray("-30");
        QTest::newRow("clockwise") << 1 << QByteArray("30");
        QTest::newRow("clockwise, below 0") << 1 << QByteArray("-30.5");
        QTest::newRow("counter-clockwise, a fraction") << 0 << QByteArray("30.5");
    }
    void turnsInTheDirectionThatIsChosen() {
        QFETCH(const int, direction);
        QFETCH(const QByteArray, angle);
        Shop shop(1);
        shop.takeTransformTool();
        shop.strip<TransformPanel>()
            ->findChild<QComboBox*>(str("direction"))
            ->setCurrentIndex(direction);
        const geom::Contour before =
            shop.client().view()->sheets[0].layers[0].drawables[0]->contours[0];
        shop.type("angle", angle.constData());
        QTest::mouseClick(&shop.button("turn"), Qt::LeftButton);
        QVERIFY(shop.settles());
        // Of the lower side, which went to the right.
        const geom::Contour after =
            shop.client().view()->sheets[0].layers[0].drawables[0]->contours[0];
        const auto at = [](const geom::Contour& contour) {
            const geom::Segment& side = contour.segments().front();
            return std::atan2(side.end().y - side.start().y, side.end().x - side.start().x);
        };
        const double wanted = angle.toDouble() * (direction == 1 ? -1.0 : 1.0);
        const double turned =
            std::remainder((at(after) - at(before)) * 180.0 / std::numbers::pi, 360.0);
        QVERIFY2(std::abs(turned - wanted) < 1e-6, qPrintable(QString::number(turned)));
        // As it was typed, and as a number that every language reads the same.
        QCOMPARE(QSettings().value(str("transformTool/angle")).toDouble(), angle.toDouble());
        QCOMPARE(QSettings().value(str("transformTool/clockwise")).toBool(), direction == 1);
        for (const char* nothing : {"0", "360", "-720"}) {
            shop.type("angle", nothing);
            QVERIFY2(!shop.button("turn").isEnabled(), nothing);
        }
    }

    // "Nothing is chosen afterwards", also where nothing went.
    void nothingIsChosenAfterSegmentsWent_data() {
        QTest::addColumn<bool>("isOneObject");
        QTest::newRow("another contour of the object") << true;
        QTest::newRow("another object") << false;
    }
    void nothingIsChosenAfterSegmentsWent() {
        QFETCH(const bool, isOneObject);
        Shop shop(isOneObject ? 1 : 2);
        if (isOneObject) { // leaves the two sides that are upright
            (void)shop.agent->command("node.remove-segments",
                                      obj({{"object", str("v1")}, {"segments", QJsonArray{0, 2}}}));
            QVERIFY(shop.settles());
            QCOMPARE(shop.client().view()->sheets[0].layers[0].drawables[0]->contours.size(),
                     std::size_t(2));
        }
        shop.takeNodeTool(isOneObject ? QStringList{str("v1")} : QStringList{str("v1"), str("v2")});
        shop.click({10, 25});
        shop.click(isOneObject ? geom::Vec2{60, 10} : geom::Vec2{110, 10}, Qt::ShiftModifier);
        QVERIFY(shop.nodeButton("removeSegments").isEnabled());
        QVERIFY(shop.nodeButton("remove").isEnabled());
        const auto revision = shop.client().view()->revision;
        shop.key(Qt::Key_X);
        QVERIFY(shop.settles());
        QCOMPARE(shop.client().view()->revision, revision + 1);
        // So this is about nothing.
        shop.key(Qt::Key_Delete);
        QVERIFY(shop.settles());
        QCOMPARE(shop.client().view()->revision, revision + 1);
        QVERIFY(!shop.nodeButton("removeSegments").isEnabled());
        QVERIFY(!shop.nodeButton("remove").isEnabled());
    }

    // The letter belongs to the field while someone types there.
    void theKeyIsOnlyForThePicture() {
        Shop shop(1);
        shop.takeNodeTool({str("v1")});
        shop.click({40, 10});
        QVERIFY(shop.nodeButton("removeSegments").isEnabled());
        const auto revision = shop.client().view()->revision;
        for (QLineEdit* field : shop.strip<NodePanel>()->findChildren<QLineEdit*>())
            QTest::keyClick(field, Qt::Key_X);
        QVERIFY(shop.settles());
        QCOMPARE(shop.client().view()->revision, revision);
        // Between two chosen nodes, of a live rectangle, as one step.
        shop.click({10, 10});
        shop.click({10, 40}, Qt::ShiftModifier);
        QTest::mouseClick(&shop.nodeButton("removeSegments"), Qt::LeftButton);
        QVERIFY(shop.settles());
        QCOMPARE(shop.client().view()->revision, revision + 1);
        const auto contours = [&] {
            return shop.client().view()->sheets[0].layers[0].drawables[0]->contours;
        };
        QCOMPARE(contours()[0].segments().size(), std::size_t(3));
        QVERIFY(!contours()[0].closed());
        shop.act("Undo");
        QVERIFY(shop.settles());
        QVERIFY(contours()[0].closed());
        const QJsonObject one = shop.agent->command("query.get", obj({{"object", str("v1")}}));
        QVERIFY(one.value(str("value"))[str("object")].toObject().contains(str("shape")));
        QCOMPARE(shop.messages, QStringList{});
        // With Ctrl it is Cut, and that is about the whole shape.
        shop.click({40, 10});
        QVERIFY(shop.nodeButton("removeSegments").isEnabled());
        const auto before = shop.client().view()->revision;
        QTest::keyClick(&shop.canvas(), Qt::Key_X, Qt::ControlModifier);
        QVERIFY(shop.settles());
        QCOMPARE(shop.client().view()->revision, before + 1);
        QCOMPARE(shop.objects(), 0);
        shop.act("Undo");
        QVERIFY(shop.settles());
        QCOMPARE(shop.client().view()->revision, before + 2);
        QCOMPARE(shop.objects(), 1);
        QCOMPARE(contours()[0].segments().size(), std::size_t(4));
        QVERIFY(contours()[0].closed());
    }
};

HOBEL_WIDGET_TEST_MAIN(ReviewCopies)
#include "review_copies.moc"
