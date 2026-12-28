// SPDX-License-Identifier: EUPL-1.2
#include "shell/side_panel.h"

#include "shell/named_list.h"
#include "shell/new_project_dialog.h"
#include "shell/number_text.h"

#include <QAction>
#include <QColorDialog>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QScopedValueRollback>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace hobel::shell {
namespace {

// Columns after the name.
enum LayerColumn { kActive = 1, kColour, kShown, kLocked };
constexpr int kSize = 1;
// The protocol lets a precondition name this many.
constexpr std::size_t kMostNamed = 1024;

QString text(const char* latin1) {
    return QString::fromLatin1(latin1);
}

QColor colourOf(const doc::Colour& colour) {
    return {colour.red, colour.green, colour.blue};
}

std::vector<doc::Id> idsOf(const auto& things) {
    std::vector<doc::Id> ids;
    for (const auto& thing : things)
        ids.push_back(thing.id);
    return ids;
}

QHBoxLayout* heading(const QString& title,
                     const std::vector<std::pair<QString, QAction*>>& buttons) {
    auto* row = new QHBoxLayout;
    row->setContentsMargins(6, 4, 2, 2);
    row->setSpacing(0);
    auto* label = new QLabel(title);
    row->addWidget(label);
    row->addStretch();
    for (const auto& [sign, action] : buttons) {
        auto* button = new QToolButton;
        button->setAutoRaise(true);
        button->setText(sign);
        const QString what = action->text().section(u'\t', 0, 0).remove(u'&');
        button->setToolTip(what);
        button->setAccessibleName(what);
        QObject::connect(button, &QToolButton::clicked, action, &QAction::trigger);
        QObject::connect(action, &QAction::enabledChanged, button, &QToolButton::setEnabled);
        row->addWidget(button);
    }
    return row;
}

} // namespace

SidePanel::SidePanel(QWidget* parent)
    : QWidget(parent), m_sheets(new NamedList({tr("Sheet"), tr("Size")})),
      m_layers(
          new NamedList({tr("Layer"), tr("Active"), tr("Colour"), tr("Shown"), tr("Locked")})) {
    m_sheets->setObjectName(text("sheets"));
    m_sheets->setAccessibleName(tr("Sheets"));
    m_layers->setObjectName(text("layers"));
    m_layers->setAccessibleName(tr("Layers, topmost first"));
    makeActions();

    const auto signs = [](QAction* add, QAction* remove, QAction* up, QAction* down) {
        return std::vector<std::pair<QString, QAction*>>{{QStringLiteral("+"), add},
                                                         {QStringLiteral("\u2212"), remove},
                                                         {QStringLiteral("\u2191"), up},
                                                         {QStringLiteral("\u2193"), down}};
    };
    auto* column = new QVBoxLayout(this);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    column->addLayout(heading(tr("Sheets"), signs(m_sheets->actions().constFirst(), m_removeSheet,
                                                  m_sheetUp, m_sheetDown)));
    column->addWidget(m_sheets, 1);
    column->addLayout(heading(tr("Layers"), signs(m_layers->actions().constFirst(), m_removeLayer,
                                                  m_layerUp, m_layerDown)));
    column->addWidget(m_layers, 2);

    connect(m_sheets, &QTreeWidget::currentItemChanged, this, [this](const QTreeWidgetItem* item) {
        if (!m_isShowing && item)
            emit sheetAsked(NamedList::idOf(item));
    });
    connect(m_sheets, &QTreeWidget::itemChanged, this, &SidePanel::sheetEdited);
    connect(m_sheets, &NamedList::moveAsked, this, &SidePanel::moveSheet);
    connect(m_sheets, &NamedList::stepAsked, this, &SidePanel::stepSheet);
    connect(m_sheets, &NamedList::removeAsked, m_removeSheet, &QAction::trigger);
    connect(m_sheets, &NamedList::editingEnded, this, &SidePanel::showSheets);

    connect(m_layers, &QTreeWidget::currentItemChanged, this, &SidePanel::showActions);
    connect(m_layers, &QTreeWidget::itemChanged, this, &SidePanel::layerEdited);
    connect(m_layers, &QTreeWidget::itemClicked, this, &SidePanel::layerClicked);
    connect(m_layers, &NamedList::chosen, m_activate, &QAction::trigger);
    connect(m_layers, &NamedList::moveAsked, this, &SidePanel::moveLayer);
    connect(m_layers, &NamedList::stepAsked, this, &SidePanel::stepLayer);
    connect(m_layers, &NamedList::removeAsked, m_removeLayer, &QAction::trigger);
    connect(m_layers, &NamedList::editingEnded, this, &SidePanel::showLayers);
}

void SidePanel::makeActions() {
    const auto add = [this](NamedList* list, const QString& title, auto&& done) {
        auto* action = new QAction(title, list);
        list->addAction(action);
        connect(action, &QAction::triggered, this, std::forward<decltype(done)>(done));
        return action;
    };
    const auto line = [](NamedList* list) {
        auto* separator = new QAction(list);
        separator->setSeparator(true);
        list->addAction(separator);
    };
    // The keys are those of NamedList. As shortcuts they would be in the way of the menu's.
    const auto rename = [](NamedList* list) { return [list] { list->editCurrentName(); }; };
    const auto move = [](NamedList* list, int by) {
        return [list, by] {
            const int row = list->indexOfTopLevelItem(list->currentItem());
            emit list->stepAsked(row, by);
        };
    };
    add(m_sheets, tr("&Add Sheet"), [this] { addSheet(); });
    add(m_sheets, tr("D&uplicate Sheet"), [this] { duplicateSheet(); });
    add(m_sheets, tr("&Rename Sheet\tF2"), rename(m_sheets));
    add(m_sheets, tr("Sheet &Size..."), [this] { resizeSheet(); });
    line(m_sheets);
    m_sheetUp = add(m_sheets, tr("Move Sheet U&p\tAlt+Up"), move(m_sheets, -1));
    m_sheetDown = add(m_sheets, tr("Move Sheet D&own\tAlt+Down"), move(m_sheets, 1));
    line(m_sheets);
    m_removeSheet = add(m_sheets, tr("Re&move Sheet\tDel"), [this] { removeSheet(); });

    add(m_layers, tr("&Add Layer"), [this] { addLayer(); });
    m_activate =
        add(m_layers, tr("Make A&ctive\tReturn"), [this] { activateLayer(m_layers->currentId()); });
    add(m_layers, tr("&Rename Layer\tF2"), rename(m_layers));
    add(m_layers, tr("C&olour..."), [this] { colourLayer(m_layers->currentId()); });
    const auto tick = [this](LayerColumn field) {
        return [this, field](bool on) {
            if (QTreeWidgetItem* item = m_layers->currentItem())
                item->setCheckState(field, on ? Qt::Checked : Qt::Unchecked);
        };
    };
    m_visible = add(m_layers, tr("&Shown"), tick(kShown));
    m_visible->setCheckable(true);
    m_locked = add(m_layers, tr("&Locked"), tick(kLocked));
    m_locked->setCheckable(true);
    line(m_layers);
    m_layerUp = add(m_layers, tr("Move Layer U&p\tAlt+Up"), move(m_layers, -1));
    m_layerDown = add(m_layers, tr("Move Layer &Down\tAlt+Down"), move(m_layers, 1));
    line(m_layers);
    m_merge = add(m_layers, tr("Mer&ge into the One Below"), [this] { mergeLayer(); });
    m_removeLayer = add(m_layers, tr("Re&move Layer\tDel"), [this] { removeLayer(); });
}

// ---- Showing

void SidePanel::show(const proto::ViewPtr& view, const doc::Id& sheet) {
    m_view = view;
    m_sheet = sheet;
    m_sheets->noteRevision(view->revision);
    m_layers->noteRevision(view->revision);
    showSheets();
    showLayers();
}

bool SidePanel::isNaming() const {
    return m_sheets->isNaming() || m_layers->isNaming();
}

void SidePanel::finishNaming() {
    m_sheets->finishNaming();
    m_layers->finishNaming();
}

void SidePanel::showSheets() {
    if (!m_view)
        return;
    const QScopedValueRollback showing(m_isShowing, true);
    const auto rows = m_sheets->setRows(idsOf(m_view->sheets));
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const proto::ViewSheet& sheet = m_view->sheets[i];
        m_sheets->setName(rows[i], sheet.name);
        rows[i]->setText(
            kSize, tr("%1 x %2").arg(numberText(sheet.size.width), numberText(sheet.size.height)));
    }
    if (m_sheets->currentId() != m_sheet)
        m_sheets->setCurrentId(m_sheet);
    showActions();
}

void SidePanel::showLayers() {
    const proto::ViewSheet* shown = sheet();
    if (!shown)
        return;
    const QScopedValueRollback showing(m_isShowing, true);
    std::vector<doc::Id> ids = idsOf(shown->layers);
    std::ranges::reverse(ids);
    const auto rows = m_layers->setRows(ids);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const proto::ViewLayer& layer = shown->layers[rows.size() - 1 - i];
        const bool isActive = layer.id == shown->activeLayer;
        QTreeWidgetItem* row = rows[i];
        m_layers->setName(row, layer.name);
        row->setText(kActive, isActive ? QStringLiteral("\u25cf") : QStringLiteral("\u25cb"));
        row->setTextAlignment(kActive, Qt::AlignCenter);
        row->setData(kActive, Qt::AccessibleTextRole, isActive ? tr("active") : tr("not active"));
        row->setToolTip(kActive, tr("What you draw goes on the active layer."));
        const QColor colour = colourOf(layer.colour);
        row->setData(kColour, Qt::DecorationRole, colour);
        row->setData(kColour, Qt::AccessibleTextRole, colour.name());
        row->setCheckState(kShown, layer.visible ? Qt::Checked : Qt::Unchecked);
        row->setCheckState(kLocked, layer.locked ? Qt::Checked : Qt::Unchecked);
    }
    if (!m_layers->currentItem())
        m_layers->setCurrentId(shown->activeLayer);
    showActions();
}

void SidePanel::showActions() {
    const int sheets = m_sheets->topLevelItemCount();
    const int sheetRow = m_sheets->indexOfTopLevelItem(m_sheets->currentItem());
    m_removeSheet->setEnabled(sheets > 1);
    m_sheetUp->setEnabled(sheetRow > 0);
    m_sheetDown->setEnabled(sheetRow >= 0 && sheetRow + 1 < sheets);

    const int layers = m_layers->topLevelItemCount();
    const int layerRow = m_layers->indexOfTopLevelItem(m_layers->currentItem());
    const proto::ViewLayer* current = layer();
    m_activate->setEnabled(current && sheet()->activeLayer != current->id);
    m_visible->setChecked(current && current->visible);
    m_locked->setChecked(current && current->locked);
    m_removeLayer->setEnabled(current && layers > 1);
    m_layerUp->setEnabled(layerRow > 0);
    m_layerDown->setEnabled(layerRow >= 0 && layerRow + 1 < layers);
    m_merge->setEnabled(layerRow >= 0 && layerRow + 1 < layers);
}

const proto::ViewSheet* SidePanel::findSheet(const doc::Id& id) const {
    if (!m_view)
        return nullptr;
    const auto found = std::ranges::find(m_view->sheets, id, &proto::ViewSheet::id);
    return found == m_view->sheets.end() ? nullptr : &*found;
}

const proto::ViewSheet* SidePanel::sheet() const {
    return findSheet(m_sheet);
}

const proto::ViewLayer* SidePanel::findLayer(const doc::Id& id) const {
    const proto::ViewSheet* shown = sheet();
    if (!shown)
        return nullptr;
    const auto found = std::ranges::find(shown->layers, id, &proto::ViewLayer::id);
    return found == shown->layers.end() ? nullptr : &*found;
}

const proto::ViewLayer* SidePanel::layer() const {
    return findLayer(m_layers->currentId());
}

// ---- Asking for edits

QJsonObject SidePanel::unchangedLayers(const std::vector<doc::Id>& ids, bool withContents) const {
    if (ids.size() > kMostNamed) // then nothing at all may have changed
        return {{text("if_revision"), qint64(m_view->revision)}};
    QJsonArray named;
    for (const doc::Id& id : ids)
        named.append(id);
    QJsonObject controls{{text("unchanged_since"), qint64(m_view->revision)},
                         {text("unchanged_ids"), named}};
    if (withContents)
        controls.insert(text("unchanged_contents"), named);
    return controls;
}

void SidePanel::ask(const char* command, const doc::Id& id, QJsonObject args,
                    const QString& failed) {
    emit editAsked(about(command, id, std::move(args), failed));
}

PanelEdit SidePanel::about(const char* command, const doc::Id& id, QJsonObject args,
                           const QString& failed) const {
    args.insert(text("id"), id);
    const QString name = text(command);
    // Neither the order nor which one is active can undo what someone else did. For sheets
    // there are no preconditions.
    const bool isChecked =
        name.startsWith(u"layer.") && name != u"layer.reorder" && name != u"layer.set-active";
    return {name, args, isChecked ? unchangedLayers({id}, false) : QJsonObject(), failed, {}, {},
            {},   {}};
}

void SidePanel::sheetEdited(QTreeWidgetItem* item, int column) {
    if (!m_isShowing && column == 0)
        ask("sheet.rename", NamedList::idOf(item), {{text("name"), item->text(0)}},
            tr("The sheet was not renamed."));
}

void SidePanel::layerEdited(QTreeWidgetItem* item, int column) {
    if (m_isShowing)
        return;
    const doc::Id id = NamedList::idOf(item);
    const bool isOn = item->checkState(column) == Qt::Checked;
    if (column == 0) {
        QJsonObject controls = unchangedLayers({id}, false);
        controls.insert(text("unchanged_since"), qint64(m_layers->editedSince()));
        emit editAsked({text("layer.rename"),
                        {{text("id"), id}, {text("name"), item->text(0)}},
                        controls,
                        tr("The layer was not renamed."),
                        {},
                        {},
                        {},
                        {}});
    } else if (column == kShown) {
        ask("layer.show", id, {{text("visible"), isOn}},
            isOn ? tr("The layer was not shown.") : tr("The layer was not hidden."));
    } else if (column == kLocked) {
        ask("layer.lock", id, {{text("locked"), isOn}},
            isOn ? tr("The layer was not locked.") : tr("The layer was not unlocked."));
    }
}

void SidePanel::layerClicked(QTreeWidgetItem* item, int column) {
    if (column == kActive)
        activateLayer(NamedList::idOf(item));
    else if (column == kColour)
        colourLayer(NamedList::idOf(item));
}

void SidePanel::addSheet() {
    emit editAsked({text("sheet.add"), {}, {}, tr("No sheet was added."), {}, {}, {}, text("id")});
}

void SidePanel::duplicateSheet() {
    emit editAsked({text("sheet.duplicate"),
                    {{text("id"), m_sheet}},
                    {},
                    tr("The sheet was not duplicated."),
                    {},
                    {},
                    {},
                    text("id")});
}

void SidePanel::resizeSheet() {
    const proto::ViewSheet* shown = sheet();
    if (!shown)
        return;
    auto* dialog =
        new SizeDialog(tr("Sheet Size"), tr("The size of %1, in millimetres.").arg(shown->name),
                       tr("Resize"), shown->size, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &QDialog::accepted, this, [this, dialog, id = m_sheet] {
        const doc::Size size = dialog->typed();
        ask("sheet.resize", id, {{text("size"), QJsonArray{size.width, size.height}}},
            tr("The sheet was not resized."));
    });
    dialog->open();
}

void SidePanel::removeSheet() {
    const proto::ViewSheet* shown = sheet();
    if (!shown)
        return;
    const std::vector<doc::Id> layers = idsOf(shown->layers);
    std::size_t objects = 0;
    for (const proto::ViewLayer& layer : shown->layers)
        objects += layer.drawables.size();
    PanelEdit edit{text("sheet.remove"),
                   {{text("id"), m_sheet}},
                   unchangedLayers(layers, true),
                   tr("The sheet was not removed."),
                   {},
                   {},
                   {},
                   {}};
    if (objects > 0) {
        edit.question = tr("Remove the sheet %1 with everything on it?").arg(shown->name) + u'\n' +
                        tr("Objects: %1").arg(objects);
        edit.answer = tr("Remove");
        // The preconditions are about these layers. One that was added is not among them.
        edit.isStillSo = [id = m_sheet, layers](const proto::View& view) {
            const auto now = std::ranges::find(view.sheets, id, &proto::ViewSheet::id);
            return now != view.sheets.end() && idsOf(now->layers) == layers;
        };
    }
    emit editAsked(edit);
}

void SidePanel::moveSheet(int from, int to) {
    const QTreeWidgetItem* item = m_sheets->topLevelItem(from);
    if (item && m_sheets->topLevelItem(to))
        ask("sheet.reorder", NamedList::idOf(item), {{text("position"), to}},
            tr("The sheet was not moved."));
}

void SidePanel::stepSheet(int from, int by) {
    const QTreeWidgetItem* item = m_sheets->topLevelItem(from);
    if (!item)
        return;
    emit stepAsked([this, id = NamedList::idOf(item), by]() -> std::optional<PanelEdit> {
        const auto& sheets = m_view->sheets;
        const auto now = std::ranges::find(sheets, id, &proto::ViewSheet::id);
        const auto to = now - sheets.begin() + by;
        if (now == sheets.end() || to < 0 || to >= std::ssize(sheets))
            return std::nullopt;
        return about("sheet.reorder", id, {{text("position"), qint64(to)}},
                     tr("The sheet was not moved."));
    });
}

void SidePanel::addLayer() {
    const proto::ViewSheet* shown = sheet();
    if (!shown)
        return;
    // Above the active one, and active itself: who adds a layer wants to draw on it. One step
    // to undo.
    const auto active = std::ranges::find(shown->layers, shown->activeLayer, &proto::ViewLayer::id);
    const auto position = active == shown->layers.end() ? std::ssize(shown->layers)
                                                        : active - shown->layers.begin() + 1;
    const QJsonObject add{{text("name"), text("layer.add")},
                          {text("args"), QJsonObject{{text("sheet"), m_sheet},
                                                     {text("position"), qint64(position)}}}};
    const QJsonObject activate{{text("name"), text("layer.set-active")},
                               {text("args"), QJsonObject{{text("id"), text("$0.id")}}}};
    emit editAsked({text("project.batch"),
                    {{text("steps"), QJsonArray{add, activate}}},
                    {},
                    tr("No layer was added."),
                    {},
                    {},
                    {},
                    {}});
}

void SidePanel::activateLayer(const doc::Id& id) {
    const proto::ViewSheet* shown = sheet();
    if (shown && !id.isEmpty() && id != shown->activeLayer)
        ask("layer.set-active", id, {}, tr("The layer was not made active."));
}

void SidePanel::colourLayer(const doc::Id& id) {
    const proto::ViewLayer* found = findLayer(id);
    if (!found)
        return;
    auto* dialog = new QColorDialog(colourOf(found->colour), this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("Colour of %1").arg(found->name));
    // As it was when the person began to choose.
    connect(dialog, &QColorDialog::colorSelected, this,
            [this, id, controls = unchangedLayers({id}, false)](const QColor& colour) {
                emit editAsked({text("layer.colour"),
                                {{text("id"), id}, {text("colour"), colour.name()}},
                                controls,
                                tr("The layer did not get the colour."),
                                {},
                                {},
                                {},
                                {}});
            });
    dialog->open();
}

void SidePanel::mergeLayer() {
    const int row = m_layers->indexOfTopLevelItem(m_layers->currentItem());
    const QTreeWidgetItem* below = row < 0 ? nullptr : m_layers->topLevelItem(row + 1);
    if (!below)
        return;
    const doc::Id id = m_layers->currentId();
    const doc::Id into = NamedList::idOf(below);
    emit editAsked({text("layer.merge"),
                    {{text("id"), id}, {text("into"), into}},
                    unchangedLayers({id, into}, false),
                    tr("The layers were not merged."),
                    {},
                    {},
                    {},
                    {}});
}

void SidePanel::removeLayer() {
    const proto::ViewLayer* current = layer();
    if (!current)
        return;
    const auto objects = current->drawables.size();
    PanelEdit edit{text("layer.remove"),
                   {{text("id"), current->id}, {text("with_objects"), objects > 0}},
                   unchangedLayers({current->id}, true),
                   tr("The layer was not removed."),
                   {},
                   {},
                   {},
                   {}};
    if (objects > 0) {
        edit.question = tr("Remove the layer %1 with everything on it?").arg(current->name) +
                        u'\n' + tr("Objects: %1").arg(objects);
        edit.answer = tr("Remove");
    }
    emit editAsked(edit);
}

void SidePanel::moveLayer(int from, int to) {
    const QTreeWidgetItem* item = m_layers->topLevelItem(from);
    if (item && m_layers->topLevelItem(to))
        ask("layer.reorder", NamedList::idOf(item),
            {{text("position"), m_layers->topLevelItemCount() - 1 - to}},
            tr("The layer was not moved."));
}

void SidePanel::stepLayer(int from, int by) {
    const QTreeWidgetItem* item = m_layers->topLevelItem(from);
    if (!item)
        return;
    const auto make = [this, id = NamedList::idOf(item), on = m_sheet,
                       by]() -> std::optional<PanelEdit> {
        // The person may look at another sheet by now.
        const proto::ViewSheet* its = findSheet(on);
        if (!its)
            return std::nullopt;
        const auto now = std::ranges::find(its->layers, id, &proto::ViewLayer::id);
        // The list has the top one first, the sheet has it last.
        const auto to = now - its->layers.begin() - by;
        if (now == its->layers.end() || to < 0 || to >= std::ssize(its->layers))
            return std::nullopt;
        return about("layer.reorder", id, {{text("position"), qint64(to)}},
                     tr("The layer was not moved."));
    };
    emit stepAsked(make);
}

} // namespace hobel::shell
