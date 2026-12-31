// SPDX-License-Identifier: EUPL-1.2
// The reviewer's own tests of the menu Shape in the window, with the real host program: what is
// selected before and after, locked and hidden layers, one step to undo, and numbers as typed.
#include "proto/registry.h"
#include "shell/canvas.h"
#include "shell/main_window.h"
#include "shell/number_text.h"
#include "shell/path_panel.h"
#include "shell/project_client.h"
#include "shell/project_tab.h"
#include "support/peer.h"
#include "support/widget_test_main.h"

#include <QAction>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QTest>

#include <algorithm>
#include <memory>

using namespace hobel;
using namespace hobel::shell;
using hobel::proto::Mode;
using hobel::proto::ProjectPath;
using hobel::test::obj;
using hobel::test::Peer;
using hobel::test::str;

namespace {

template <typename Condition> bool until(Condition condition) {
    return QTest::qWaitFor(condition, 20000);
}

// A window with a project of rectangles of 50 x 30 mm, v1 from (10, 10), v2 from (110, 10) and so
// on, and another program on the same project.
struct Shop {
    MainWindow window{Hosts{proto::Registry::open().value(),
                            str(HOBEL_PROGRAM),
                            {.find = hobel::test::patientTimes()}}};
    std::unique_ptr<Peer> agent;
    QStringList messages;

    explicit Shop(int rectangles) {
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
    // Once everything has been answered.
    bool settles() {
        const auto done = std::make_shared<bool>(false);
        const_cast<ProjectClient&>(client()).command(str("project.info"), {},
                                                     [done](const auto&) { *done = true; });
        return until([&] {
            agent->pump();
            return *done && client().view()->revision == client().seen();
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
    PathPanel& strip() const {
        for (PathPanel* one : window.findChildren<PathPanel*>())
            if (!one->isHidden())
                return *one;
        qFatal("There is no strip");
    }
    QPushButton& apply() const { return *strip().findChild<QPushButton*>(str("apply")); }
    QLineEdit& number() const { return *strip().findChild<QLineEdit*>(str("number")); }
    QString says(const char* label) const { return strip().findChild<QLabel*>(str(label))->text(); }
    // Once the strip has said what would happen.
    bool looked() {
        const bool has = until([&] {
            agent->pump();
            return apply().isEnabled() && !says("result").isEmpty() &&
                   !says("result").startsWith(str("Looking"));
        });
        if (!has)
            qWarning() << says("result") << says("left") << says("hint");
        return has;
    }
    void rectangle(const char* layer, geom::Vec2 corner, double width, double height) {
        const std::size_t before = objects();
        (void)agent->command("draw.rectangle", obj({{"on", str(layer)},
                                                    {"corner", QJsonArray{corner.x, corner.y}},
                                                    {"size", QJsonArray{width, height}}}));
        if (!has(before + 1) || !settles())
            qFatal("No rectangle");
    }
    // All that is drawn: ids in their order, and their outlines.
    QStringList drawn() const {
        QStringList all;
        for (const auto& layer : client().view()->sheets[0].layers)
            for (const auto& one : layer.drawables) {
                QString line = one->id;
                for (const auto& contour : one->contours) {
                    const geom::Bounds box = contour.bounds();
                    line += str(" [%1 %2 %3 %4: %5]")
                                .arg(QString::number(box.min.x, 'f', 3),
                                     QString::number(box.min.y, 'f', 3),
                                     QString::number(box.max.x, 'f', 3),
                                     QString::number(box.max.y, 'f', 3))
                                .arg(contour.segments().size());
                }
                all << line;
            }
        return all;
    }
};

} // namespace

class ReviewShapeTools : public QObject {
    Q_OBJECT

private slots:
    void init() { QSettings().clear(); }

    // A board and a hole on one layer, and on another what lies on top. That one was to cut.
    void saysWhatIsLeftOut_data() {
        QTest::addColumn<QString>("command");
        QTest::newRow("locked") << str("layer.lock");
        QTest::newRow("hidden") << str("layer.show");
    }
    void saysWhatIsLeftOut() {
        QFETCH(const QString, command);
        Shop shop(0);
        shop.rectangle("l1", {10, 10}, 200, 100);
        shop.rectangle("l1", {20, 20}, 20, 20);
        (void)shop.agent->command("layer.add", obj({{"sheet", str("s1")}, {"name", str("Top")}}));
        shop.rectangle("l2", {150, 50}, 10, 10);
        shop.canvas().selectAll();
        QCOMPARE(shop.selected().size(), 3);
        QVERIFY(shop.settles());
        QJsonObject args{{str("id"), str("l2")}};
        if (command == str("layer.show"))
            args.insert(str("visible"), false);
        (void)shop.agent->command(command.toLatin1().constData(), args);
        QVERIFY(shop.settles());
        QCOMPARE(shop.selected().size(), 3);
        shop.act("Subtract...");
        QVERIFY(shop.looked());
        const QString said = shop.says("result") + u' ' + shop.says("left") + u' ' +
                             shop.says("hint") + shop.messages.join(u' ');
        QVERIFY2(said.contains(str("locked")) || said.contains(str("hidden")),
                 "Nothing says that the topmost one is left out");
    }

    // The order that counts is the one the person has just made, also when the picture does not
    // show it yet.
    void ordersThenSubtracts_data() {
        QTest::addColumn<bool>("isAtOnce");
        QTest::newRow("at once") << true;
        QTest::newRow("later") << false;
    }
    void ordersThenSubtracts() {
        QFETCH(const bool, isAtOnce);
        Shop shop(0);
        shop.rectangle("l1", {10, 10}, 200, 100);
        shop.rectangle("l1", {20, 20}, 20, 20);
        shop.click({10, 60});
        QCOMPARE(shop.selected(), QStringList{str("v1")});
        shop.act("Bring to Front");
        if (!isAtOnce)
            QVERIFY(shop.settles());
        shop.canvas().selectAll();
        shop.act("Subtract...");
        if (!isAtOnce)
            QVERIFY(shop.looked());
        QVERIFY(shop.apply().isEnabled());
        shop.apply().click();
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        const QStringList after = shop.drawn();
        shop.act("Undo");
        QVERIFY(shop.has(2));
        // v1 was on top by then, so it cuts, and nothing is left of v2.
        QVERIFY(shop.drawn().front().startsWith(str("v2")));
        QCOMPARE(after, QStringList());
    }

    void oneStepEach_data() {
        QTest::addColumn<QString>("title");
        for (const char* title :
             {"Unite", "Intersect", "Subtract...", "Offset...", "Round Corners...",
              "Bevel Corners...", "Dogbones...", "T-Bones..."})
            QTest::newRow(title) << str(title);
    }
    void oneStepEach() {
        QFETCH(const QString, title);
        Shop shop(0);
        // An L and a square. They meet, except for bones, which leave alone what others cross.
        (void)shop.agent->command(
            "draw.polyline",
            obj({{"on", str("l1")},
                 {"closed", true},
                 {"points",
                  QJsonArray{QJsonArray{10, 10}, QJsonArray{210, 10}, QJsonArray{210, 60},
                             QJsonArray{60, 60}, QJsonArray{60, 210}, QJsonArray{10, 210}}}}));
        QVERIFY(shop.has(1));
        QVERIFY(shop.settles());
        shop.rectangle("l1",
                       {title.contains(str("bones"), Qt::CaseInsensitive) ? 300.0 : 180.0, 40}, 100,
                       100);
        const QStringList before = shop.drawn();
        shop.canvas().selectAll();
        shop.act(title.toLatin1().constData());
        if (title.endsWith(str("..."))) {
            QVERIFY(shop.looked());
            shop.apply().click();
        }
        QVERIFY(shop.settles());
        const QStringList after = shop.drawn();
        QVERIFY(after != before);
        QCOMPARE(shop.messages.size(), 1);
        // Something is selected, and all of it is there.
        QVERIFY(until([&] {
            const QStringList kept = shop.selected();
            const QStringList ids = shop.ids();
            return !kept.isEmpty() &&
                   std::ranges::all_of(kept, [&](const QString& id) { return ids.contains(id); });
        }));
        shop.act("Undo");
        QVERIFY(shop.settles());
        QCOMPARE(shop.drawn(), before);
        shop.act("Redo");
        QVERIFY(shop.settles());
        QCOMPARE(shop.drawn(), after);
        shop.act("Undo");
        shop.act("Undo"); // the second takes back the rectangle, so it was one step
        QVERIFY(shop.has(1));
    }

    // Undone, or something else selected, before the answer is there.
    void undoesAtOnce() {
        Shop shop(3);
        const QStringList before = shop.drawn();
        shop.canvas().selectAll();
        shop.act("Unite");
        shop.act("Undo");
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(shop.drawn(), before);
        shop.canvas().selectAll();
        shop.act("Unite");
        shop.act("Undo");
        shop.act("Redo");
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(shop.objects(), std::size_t(1));
    }
    void selectsOthersMeanwhile() {
        Shop shop(4);
        shop.click({10, 25});
        shop.click({110, 25}, Qt::ShiftModifier);
        shop.act("Unite");
        shop.click({310, 25});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(shop.objects(), std::size_t(3));
        QCOMPARE(shop.selected(), QStringList{str("v4")});
        // And what a second one is to do goes to those that were selected then.
        shop.act("Offset...");
        QTest::keyClick(&shop.number(), Qt::Key_Return);
        shop.click({210, 25});
        QVERIFY(shop.settles());
        QVERIFY(shop.settles());
        QCOMPARE(shop.objects(), std::size_t(4));
        QCOMPARE(shop.selected(), QStringList{str("v3")});
    }

    // What is deleted by another while the strip is open is no longer meant.
    void deletedWhileTheStripIsOpen() {
        Shop shop(0);
        shop.rectangle("l1", {10, 10}, 200, 100);
        shop.rectangle("l1", {20, 20}, 20, 20);
        shop.rectangle("l1", {60, 20}, 20, 20);
        shop.canvas().selectAll();
        shop.act("Subtract...");
        QVERIFY(shop.looked());
        (void)shop.agent->command("arrange.delete", obj({{"objects", str("v2 v3")}}));
        QVERIFY(shop.has(1));
        QVERIFY(until([&] { return !shop.apply().isEnabled(); }));
        QCOMPARE(shop.says("result"), str("Select what is to be cut as well as what cuts it."));
    }

    void numbersAsTyped_data() {
        QTest::addColumn<QString>("typed");
        QTest::addColumn<QString>("frame"); // of the new outline, or empty
        QTest::newRow("comma") << str("2,5") << str("7.50,7.50 62.50,42.50");
        QTest::newRow("point") << str("2.5") << str("7.50,7.50 62.50,42.50");
        QTest::newRow("blanks") << str("  2.5 ") << str("7.50,7.50 62.50,42.50");
        QTest::newRow("two") << str("1.000,5") << QString();
        QTest::newRow("three") << str("1,000.5") << QString();
        QTest::newRow("words") << str("2 5") << QString();
        QTest::newRow("infinite") << str("1e999") << QString();
        QTest::newRow("inf") << str("inf") << QString();
        QTest::newRow("nan") << str("nan") << QString();
        QTest::newRow("empty") << QString() << QString();
        QTest::newRow("huge") << str("1000000000") << QString();
    }
    void numbersAsTyped() {
        QFETCH(const QString, typed);
        QFETCH(const QString, frame);
        Shop shop(1);
        shop.canvas().selectAll();
        shop.act("Offset...");
        QVERIFY(shop.looked());
        shop.number().setFocus();
        shop.number().selectAll();
        QTest::keyClick(&shop.number(), Qt::Key_Delete);
        QTest::keyClicks(&shop.number(), typed);
        QTest::keyClick(&shop.number(), Qt::Key_Return);
        QVERIFY(shop.settles());
        QTest::qWait(300);
        QVERIFY(shop.settles());
        if (frame.isEmpty()) {
            QCOMPARE(shop.objects(), std::size_t(1));
            QVERIFY(!shop.messages.isEmpty() || !shop.says("result").isEmpty());
            return;
        }
        QCOMPARE(shop.objects(), std::size_t(2));
        QCOMPARE(shop.frame(1), frame);
    }

    // Nothing changes, it is said, and the same objects stay selected.
    void refused() {
        Shop shop(2);
        (void)shop.agent->command(
            "draw.line",
            obj({{"on", str("l1")}, {"from", QJsonArray{0, 200}}, {"to", QJsonArray{50, 220}}}));
        QVERIFY(shop.has(3));
        QVERIFY(shop.settles());
        const QStringList before = shop.drawn();
        shop.canvas().selectAll();
        const QStringList chosen = shop.selected();
        shop.act("Unite");
        QVERIFY(shop.settles());
        QCOMPARE(shop.messages.size(), 1);
        QCOMPARE(shop.drawn(), before);
        QCOMPARE(shop.selected(), chosen);
        shop.act("Undo"); // no step was made
        QVERIFY(shop.has(2));
    }
};

HOBEL_WIDGET_TEST_MAIN(ReviewShapeTools)
#include "review_shape_tools.moc"
