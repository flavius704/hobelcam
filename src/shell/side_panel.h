// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "proto/view.h"

#include <QJsonObject>
#include <QString>
#include <QWidget>

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

class QAbstractButton;
class QAction;
class QTreeWidgetItem;

namespace hobel::shell {

class NamedList;

// What the panel wants to have done.
struct PanelEdit {
    QString command;
    QJsonObject args;
    QJsonObject controls; // preconditions
    QString failed;       // a sentence for when it is refused
    // To be asked first if there is one, with the word for the button that does it.
    QString question;
    QString answer;
    // Whether the question still says what will happen.
    std::function<bool(const proto::View&)> isStillSo;
    // The field of the result with a sheet to show, if any.
    QString showsSheet;
};

// The sheets of a project, and the layers of the one that is shown. It changes nothing itself:
// it shows the view it is given, and tells what the person wants. What others change shows at
// once, except the name that is being typed.
class SidePanel : public QWidget {
    Q_OBJECT
public:
    explicit SidePanel(QWidget* parent = nullptr);

    void show(const proto::ViewPtr& view, const doc::Id& sheet);
    bool isNaming() const; // somebody is writing a name in one of the lists
    void finishNaming();

signals:
    void sheetAsked(const doc::Id& sheet);
    void editAsked(const PanelEdit& edit);
    // For one that counts from where things are. What it is about must have been shown by then.
    void stepAsked(const std::function<std::optional<PanelEdit>()>& make);

private:
    void makeActions();
    void showSheets();
    void showLayers();
    void showActions();
    const proto::ViewSheet* sheet() const; // the one that is shown
    const proto::ViewSheet* findSheet(const doc::Id& id) const;
    const proto::ViewLayer* findLayer(const doc::Id& id) const;
    const proto::ViewLayer* layer() const; // the one with the cursor

    void sheetEdited(QTreeWidgetItem* item, int column);
    void layerEdited(QTreeWidgetItem* item, int column);
    void layerClicked(QTreeWidgetItem* item, int column);

    void addSheet();
    void duplicateSheet();
    void resizeSheet();
    void removeSheet();
    void moveSheet(int from, int to);
    void stepSheet(int from, int by);
    void addLayer();
    void activateLayer(const doc::Id& id);
    void colourLayer(const doc::Id& id);
    void mergeLayer();
    void removeLayer();
    void moveLayer(int from, int to);
    void stepLayer(int from, int by);

    // About one sheet or layer as the view has it.
    void ask(const char* command, const doc::Id& id, QJsonObject args, const QString& failed);
    PanelEdit about(const char* command, const doc::Id& id, QJsonObject args,
                    const QString& failed) const;
    QJsonObject unchangedLayers(const std::vector<doc::Id>& ids, bool withContents) const;

    proto::ViewPtr m_view;
    doc::Id m_sheet;
    bool m_isShowing = false; // it is this class that changes the lists
    NamedList* m_sheets;
    NamedList* m_layers;
    // Those that are not always possible.
    QAction* m_removeSheet = nullptr;
    QAction* m_sheetUp = nullptr;
    QAction* m_sheetDown = nullptr;
    QAction* m_visible = nullptr;
    QAction* m_locked = nullptr;
    QAction* m_activate = nullptr;
    QAction* m_merge = nullptr;
    QAction* m_removeLayer = nullptr;
    QAction* m_layerUp = nullptr;
    QAction* m_layerDown = nullptr;
};

} // namespace hobel::shell
