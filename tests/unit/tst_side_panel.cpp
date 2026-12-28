// SPDX-License-Identifier: EUPL-1.2
#include "shell/named_list.h"
#include "shell/new_project_dialog.h"
#include "shell/side_panel.h"
#include "support/peer.h"
#include "support/widget_test_main.h"

#include <QAction>
#include <QColorDialog>
#include <QDropEvent>
#include <QLineEdit>
#include <QMimeData>
#include <QTest>

#include <memory>

using namespace hobel;
using namespace hobel::shell;
using hobel::test::obj;
using hobel::test::str;

namespace {

proto::ViewLayer layer(const char* id, const char* name, std::size_t objects = 0) {
    proto::ViewLayer made{str(id), str(name), {0x70, 0x40, 0x20}, true, false, {}};
    for (std::size_t i = 0; i < objects; ++i)
        made.drawables.push_back(std::make_shared<proto::Drawable>());
    return made;
}

// Two sheets. The first has, from the top, Holes (l3, locked), Cut (l2, active, two objects)
// and Notes (l1, hidden).
proto::View sample(std::int64_t revision = 7) {
    proto::View view;
    view.revision = revision;
    proto::ViewSheet front{str("s1"), str("Front"), {300, 200.5}, str("l2"), {}};
    front.layers = {layer("l1", "Notes"), layer("l2", "Cut", 2), layer("l3", "Holes")};
    front.layers[0].visible = false;
    front.layers[2].locked = true;
    front.layers[2].colour = {0, 0xff, 0};
    proto::ViewSheet back{str("s2"), str("Back"), {100, 50}, str("l4"), {layer("l4", "Cut")}};
    view.sheets = {front, back};
    return view;
}

struct Desk {
    SidePanel panel;
    std::vector<PanelEdit> edits;
    QStringList sheets;

    explicit Desk(const proto::View& view = sample()) {
        QObject::connect(&panel, &SidePanel::editAsked, &panel,
                         [this](const PanelEdit& edit) { edits.push_back(edit); });
        // As the project's tab does it when nothing is under way.
        QObject::connect(&panel, &SidePanel::stepAsked, &panel,
                         [this](const std::function<std::optional<PanelEdit>()>& make) {
                             if (const std::optional<PanelEdit> edit = make())
                                 edits.push_back(*edit);
                         });
        QObject::connect(&panel, &SidePanel::sheetAsked, &panel,
                         [this](const doc::Id& sheet) { sheets << sheet; });
        panel.resize(320, 500);
        show(view);
        panel.setVisible(true);
        panel.activateWindow();
        (void)QTest::qWaitForWindowActive(&panel);
    }
    void show(const proto::View& view, const char* sheet = "s1") {
        panel.show(std::make_shared<proto::View>(view), str(sheet));
    }
    NamedList& list(const char* name) { return *panel.findChild<NamedList*>(str(name)); }
    NamedList& layers() { return list("layers"); }
    QLineEdit* editor() { return layers().findChild<QLineEdit*>(); }
    QStringList names(const char* which) {
        QStringList all;
        for (int row = 0; row < list(which).topLevelItemCount(); ++row)
            all << list(which).topLevelItem(row)->text(0);
        return all;
    }
    QAction* action(const char* title) {
        for (QAction* a : panel.findChildren<QAction*>())
            if (a->text().section(u'\t', 0, 0).remove(u'&') == str(title))
                return a;
        qFatal("There is no %s", title);
    }
    void click(const char* id, int column) {
        layers().setCurrentId(str(id));
        const auto index = layers().model()->index(layers().currentIndex().row(), column);
        QTest::mouseClick(layers().viewport(), Qt::LeftButton, {},
                          layers().visualRect(index).center());
    }
    // The only one since the last call.
    PanelEdit asked() {
        if (edits.size() != 1) {
            for (const PanelEdit& edit : edits)
                qWarning() << edit.command << edit.args << edit.controls;
            qWarning("%d edits", static_cast<int>(edits.size()));
            return {};
        }
        PanelEdit edit = edits.front();
        edits.clear();
        return edit;
    }
};

// Qt hands a drop only to where a real drag is, and there is none without a screen.
struct Droppable : NamedList {
    using NamedList::dropEvent;
};

QJsonObject unchanged(const char* id, qint64 since = 7) {
    return obj({{"unchanged_since", since}, {"unchanged_ids", QJsonArray{str(id)}}});
}

QJsonObject with(QJsonObject all, const char* name, const QJsonValue& value) {
    all.insert(str(name), value);
    return all;
}

#define ASKED(NAME, ARGS, CONTROLS)                                                                \
    do {                                                                                           \
        const PanelEdit asked_ = desk.asked();                                                     \
        QCOMPARE(asked_.command, str(NAME));                                                       \
        QCOMPARE(asked_.args, ARGS);                                                               \
        QCOMPARE(asked_.controls, CONTROLS);                                                       \
        QVERIFY(!asked_.failed.isEmpty());                                                         \
    } while (false)

} // namespace

class SidePanelTest : public QObject {
    Q_OBJECT

private slots:
    void showsTheProject() {
        Desk desk;
        QCOMPARE(desk.names("sheets"), (QStringList{str("Front"), str("Back")}));
        const QString size = desk.list("sheets").topLevelItem(0)->text(1);
        QVERIFY2(size == u"300 x 200.5" || size == u"300 x 200,5", qPrintable(size));
        QCOMPARE(desk.list("sheets").currentId(), str("s1"));

        // The topmost first.
        QCOMPARE(desk.names("layers"), (QStringList{str("Holes"), str("Cut"), str("Notes")}));
        QCOMPARE(desk.layers().currentId(), str("l2")); // the active one
        const auto* holes = desk.layers().topLevelItem(0);
        const auto* cut = desk.layers().topLevelItem(1);
        const auto* notes = desk.layers().topLevelItem(2);
        QVERIFY(cut->text(1) != holes->text(1) && holes->text(1) == notes->text(1));
        QCOMPARE(holes->data(2, Qt::DecorationRole).value<QColor>(), QColor(0, 255, 0));
        QCOMPARE(holes->checkState(3), Qt::Checked);
        QCOMPARE(notes->checkState(3), Qt::Unchecked);
        QCOMPARE(holes->checkState(4), Qt::Checked);
        QCOMPARE(cut->checkState(4), Qt::Unchecked);

        desk.show(sample(), "s2");
        QCOMPARE(desk.list("sheets").currentId(), str("s2"));
        QCOMPARE(desk.names("layers"), QStringList{str("Cut")});
        QCOMPARE(desk.layers().currentId(), str("l4"));
        QVERIFY(!desk.action("Remove Layer")->isEnabled());
        // Showing is no edit and no choice.
        QVERIFY(desk.edits.empty() && desk.sheets.isEmpty());
    }

    void layers() {
        Desk desk;
        desk.click("l3", 1);
        ASKED("layer.set-active", obj({{"id", "l3"}}), QJsonObject());
        desk.click("l2", 1); // is active
        QVERIFY(desk.edits.empty());
        desk.layers().setCurrentId(str("l1"));
        QTest::keyClick(&desk.layers(), Qt::Key_Return);
        ASKED("layer.set-active", obj({{"id", "l1"}}), QJsonObject());

        // A check box is at the left or in the middle, depending on the style.
        desk.layers().setCurrentId(str("l1"));
        desk.action("Shown")->trigger();
        ASKED("layer.show", obj({{"id", "l1"}, {"visible", true}}), unchanged("l1"));
        desk.layers().topLevelItem(0)->setCheckState(4, Qt::Unchecked);
        ASKED("layer.lock", obj({{"id", "l3"}, {"locked", false}}), unchanged("l3"));

        // Above the active one.
        desk.action("Add Layer")->trigger();
        const QJsonObject added = desk.asked().args;
        const QJsonArray steps = added[str("steps")].toArray();
        QCOMPARE(steps.size(), 2);
        QCOMPARE(steps[0].toObject(),
                 obj({{"name", "layer.add"}, {"args", obj({{"sheet", "s1"}, {"position", 2}})}}));
        QCOMPARE(steps[1].toObject(),
                 obj({{"name", "layer.set-active"}, {"args", obj({{"id", "$0.id"}})}}));

        desk.layers().setCurrentId(str("l3"));
        desk.action("Merge into the One Below")->trigger();
        ASKED("layer.merge", obj({{"id", "l3"}, {"into", "l2"}}),
              with(unchanged("l3"), "unchanged_ids", QJsonArray{str("l3"), str("l2")}));
        desk.layers().setCurrentId(str("l1"));
        QVERIFY(!desk.action("Merge into the One Below")->isEnabled());
    }

    void colour() {
        Desk desk;
        desk.click("l3", 2);
        auto* dialog = desk.panel.findChild<QColorDialog*>();
        QVERIFY(dialog && dialog->currentColor() == QColor(0, 255, 0));
        desk.show(sample(9)); // meanwhile
        dialog->setCurrentColor(QColor(1, 2, 255));
        dialog->accept();
        ASKED("layer.colour", obj({{"id", "l3"}, {"colour", "#0102ff"}}), unchanged("l3", 7));
        desk.click("l3", 2);
        desk.panel.findChildren<QColorDialog*>().constLast()->reject();
        QVERIFY(desk.edits.empty());
    }

    void removesLayers() {
        Desk desk;
        desk.layers().setCurrentId(str("l3"));
        QTest::keyClick(&desk.layers(), Qt::Key_Delete);
        QCOMPARE(desk.edits.at(0).question, QString());
        ASKED("layer.remove", obj({{"id", "l3"}, {"with_objects", false}}),
              with(unchanged("l3"), "unchanged_contents", QJsonArray{str("l3")}));
        desk.layers().setCurrentId(str("l2"));
        desk.action("Remove Layer")->trigger();
        QVERIFY(desk.edits.at(0).question.contains(u"Cut") &&
                desk.edits.at(0).question.contains(u'2'));
        ASKED("layer.remove", obj({{"id", "l2"}, {"with_objects", true}}),
              with(unchanged("l2"), "unchanged_contents", QJsonArray{str("l2")}));
    }

    void order() {
        Desk desk;
        const QJsonObject none;
        desk.layers().setCurrentId(str("l3"));
        QTest::keyClick(&desk.layers(), Qt::Key_Up, Qt::AltModifier); // is the topmost
        QVERIFY(desk.edits.empty() && !desk.action("Move Layer Up")->isEnabled());
        QTest::keyClick(&desk.layers(), Qt::Key_Down, Qt::AltModifier);
        ASKED("layer.reorder", obj({{"id", "l3"}, {"position", 1}}), none);
        desk.layers().setCurrentId(str("l1"));
        QTest::keyClick(&desk.layers(), Qt::Key_Down, Qt::AltModifier);
        QVERIFY(desk.edits.empty() && !desk.action("Move Layer Down")->isEnabled());
        desk.action("Move Layer Up")->trigger();
        ASKED("layer.reorder", obj({{"id", "l1"}, {"position", 1}}), none);

        // Each row to each place between the rows. It is the rows that count, from the top.
        const char* const ids[] = {"l3", "l2", "l1"};
        for (int from = 0; from < 3; ++from) {
            for (int gap = 0; gap <= 3; ++gap) {
                desk.layers().setCurrentId(str(ids[from]));
                const auto rect = [&](int row) {
                    return desk.layers().visualRect(desk.layers().model()->index(row, 0));
                };
                const QPoint at = gap == 3 ? rect(2).bottomLeft() + QPoint(5, from == 1 ? 30 : -1)
                                           : rect(gap).topLeft() + QPoint(5, 2);
                QMimeData data;
                QDropEvent drop(at, Qt::MoveAction, &data, Qt::LeftButton, Qt::NoModifier);
                (desk.layers().*&Droppable::dropEvent)(&drop);
                QVERIFY(drop.dropAction() != Qt::MoveAction); // or Qt removes the row
                const int to = gap > from ? gap - 1 : gap;
                if (to == from)
                    QVERIFY(desk.edits.empty());
                else
                    ASKED("layer.reorder", obj({{"id", ids[from]}, {"position", 2 - to}}), none);
            }
        }
        QCOMPARE(desk.names("layers"), (QStringList{str("Holes"), str("Cut"), str("Notes")}));
    }

    void renames() {
        Desk desk;
        desk.layers().setFocus();
        desk.action("Rename Layer")->trigger();
        QVERIFY(desk.editor());
        QTest::keyClicks(desk.editor(), str("Kerf"));
        QTest::keyClick(desk.editor(), Qt::Key_Return);
        QTRY_VERIFY(!desk.editor());
        ASKED("layer.rename", obj({{"id", "l2"}, {"name", "Kerf"}}), unchanged("l2"));

        // Given up, or left as it was.
        desk.show(sample());
        for (const Qt::Key key : {Qt::Key_Escape, Qt::Key_Return}) {
            desk.action("Rename Layer")->trigger();
            if (key == Qt::Key_Escape)
                QTest::keyClicks(desk.editor(), str("Kerf"));
            QTest::keyClick(desk.editor(), key);
            QTRY_VERIFY(!desk.editor());
            QVERIFY(desk.edits.empty());
            QCOMPARE(desk.names("layers").at(1), str("Cut"));
        }
    }

    // Everything around the name changes while it is typed.
    void typingStays() {
        Desk desk;
        desk.layers().setFocus();
        desk.action("Rename Layer")->trigger();
        QTest::keyClicks(desk.editor(), str("Ke"));
        const QPointer<QLineEdit> editor = desk.editor();
        std::int64_t revision = 7;
        const auto now = [&](std::vector<proto::ViewLayer> layers, const char* active = "l2") {
            auto view = sample(++revision);
            view.sheets[0].layers = std::move(layers);
            view.sheets[0].activeLayer = str(active);
            desk.show(view);
        };
        const auto a = layer("l1", "Notes");
        const auto b = layer("l2", "Cut", 2);
        const auto c = layer("l3", "Holes");
        const auto d = layer("l5", "New");
        const std::vector<std::vector<proto::ViewLayer>> steps{
            {a, b, c, d}, {b, a, c, d}, {d, c, a, b}, {b},          {c, b, a},
            {a, d, b, c}, {a, b},       {b, d},       {d, a, b, c}, {layer("l2", "Mine"), a, c}};
        for (const auto& step : steps) {
            now(step, step.front().id == u"l2" ? "l2" : step.front().id.toLatin1().constData());
            QStringList names;
            for (const auto& one : step)
                names.prepend(one.id == u"l2" ? str("Cut") : one.name);
            QCOMPARE(desk.names("layers"), names);
            QVERIFY(editor && editor == desk.editor());
            QCOMPARE(editor->text(), str("Ke"));
            QVERIFY(editor->hasFocus() && editor->isVisible());
            QCOMPARE(desk.layers().currentId(), str("l2"));
        }
        QTest::keyClicks(editor, str("rf"));
        QTest::keyClick(editor, Qt::Key_Return);
        QTRY_VERIFY(!editor);
        // About the layer as it was when the typing began, so the host refuses it.
        ASKED("layer.rename", obj({{"id", "l2"}, {"name", "Kerf"}}), unchanged("l2", 7));
        QTRY_COMPARE(desk.names("layers").constLast(), str("Mine"));

        // And with the layer itself.
        desk.action("Rename Layer")->trigger();
        QTest::keyClicks(desk.editor(), str("x"));
        now({a, c}, "l1");
        QTRY_VERIFY(!desk.editor());
        QCOMPARE(desk.names("layers"), (QStringList{str("Holes"), str("Notes")}));
        QVERIFY(desk.edits.empty());
        // The next one is about what it shows now.
        desk.layers().setCurrentId(str("l3"));
        desk.action("Rename Layer")->trigger();
        QTest::keyClicks(desk.editor(), str("y"));
        QTest::keyClick(desk.editor(), Qt::Key_Return);
        QTRY_VERIFY(!desk.editor());
        ASKED("layer.rename", obj({{"id", "l3"}, {"name", "y"}}), unchanged("l3", revision));
    }

    void sheets() {
        Desk desk;
        auto& list = desk.list("sheets");
        const QJsonObject none;
        QTest::keyClick(&list, Qt::Key_Down);
        QCOMPARE(desk.sheets, QStringList{str("s2")});
        desk.show(sample(), "s2");
        QTest::keyClick(&list, Qt::Key_Up, Qt::AltModifier);
        ASKED("sheet.reorder", obj({{"id", "s2"}, {"position", 0}}), none);
        desk.action("Add Sheet")->trigger();
        QCOMPARE(desk.edits.at(0).showsSheet, str("id"));
        ASKED("sheet.add", none, none);
        desk.action("Duplicate Sheet")->trigger();
        QCOMPARE(desk.edits.at(0).showsSheet, str("id"));
        ASKED("sheet.duplicate", obj({{"id", "s2"}}), none);
        list.topLevelItem(1)->setText(0, str("Rear"));
        ASKED("sheet.rename", obj({{"id", "s2"}, {"name", "Rear"}}), none);

        desk.action("Sheet Size...")->trigger();
        auto* dialog = desk.panel.findChild<SizeDialog*>();
        QVERIFY(dialog);
        QCOMPARE(dialog->typed(), (doc::Size{100, 50}));
        dialog->findChild<QLineEdit*>(str("width"))->setText(str("120.5"));
        dialog->accept();
        ASKED("sheet.resize", obj({{"id", "s2"}, {"size", QJsonArray{120.5, 50}}}), none);
    }

    void removesSheets() {
        Desk desk;
        const QJsonArray all{str("l1"), str("l2"), str("l3")};
        desk.action("Remove Sheet")->trigger();
        const PanelEdit edit = desk.edits.at(0);
        QVERIFY(edit.question.contains(u"Front") && edit.question.contains(u'2'));
        ASKED("sheet.remove", obj({{"id", "s1"}}),
              obj({{"unchanged_since", 7}, {"unchanged_ids", all}, {"unchanged_contents", all}}));
        auto view = sample();
        QVERIFY(edit.isStillSo(view));
        view.sheets[0].layers.push_back(layer("l9", "By an agent", 1));
        QVERIFY(!edit.isStillSo(view));
        view.sheets.erase(view.sheets.begin());
        QVERIFY(!edit.isStillSo(view));

        desk.show(sample(), "s2");
        desk.action("Remove Sheet")->trigger(); // there is nothing on it
        QCOMPARE(desk.asked().question, QString());
        view = sample();
        view.sheets.pop_back();
        desk.show(view);
        QVERIFY(!desk.action("Remove Sheet")->isEnabled());
    }
};

HOBEL_WIDGET_TEST_MAIN(SidePanelTest)
#include "tst_side_panel.moc"
