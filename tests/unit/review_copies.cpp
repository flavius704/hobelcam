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

#include <cmath>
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
    return QTest::qWaitFor(condition, 20000);
}

// A window with a project of rectangles of 50 x 30 mm, v1 from (10, 10), v2 from (110, 10) and so
// on, and another program on the same project.
struct Shop {
    MainWindow window{Hosts{proto::Registry::open().value(), str(HOBEL_PROGRAM), {}}};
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
        QMessageBox* asked = nullptr;
        QVERIFY(until([&] {
            shop.agent->pump();
            for (QMessageBox* box : shop.window.findChildren<QMessageBox*>())
                if (box->isVisible())
                    asked = box;
            return asked != nullptr;
        }));
        QCOMPARE(shop.objects(), std::size_t(6));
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
        QTest::keyClick(&shop.canvas(), Qt::Key_X, Qt::ControlModifier);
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
    }
};

HOBEL_WIDGET_TEST_MAIN(ReviewCopies)
#include "review_copies.moc"
