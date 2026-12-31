// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "shell/project_tab.h"

#include <QHash>
#include "shell/clipboard.h"

#include <QMainWindow>
#include <QPointer>
#include <QProcess>

#include <memory>
#include <utility>
#include <vector>

class QAction;
class QMenu;
class QStackedWidget;
class QTabWidget;

namespace hobel::shell {

class UnsavedDialog;

// The window: menus, and a tab for each open project.
class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(Hosts hosts, QWidget* parent = nullptr);
    ~MainWindow() override;

    // Goes to its tab if it is open here already.
    void openProject(const QString& path);
    void newProject(doc::Size workArea);
    // Asks which projects to recover, if a crash left changes that were not saved. It takes a
    // moment to find out.
    void offerUnsaved();
    // Opened elsewhere, and this window is to show them. Some desktops let it come to the front
    // only with the token that they gave to the program that was started.
    void openPassed(const QStringList& files, const QString& token);

    int projectCount() const;
    ProjectTab* project(int index) const;
    ProjectTab* currentProject() const; // or null

protected:
    bool event(QEvent* event) override;
    void changeEvent(QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

private:
    void makeMenus();
    void addDrawTools();
    void paintToolIcons();
    ProjectTab* add(proto::ProjectPath path, proto::Mode mode, QJsonObject args);
    void remove(ProjectTab* tab);
    int indexOf(const proto::ProjectPath& path) const; // of its tab, or -1
    enum class Unasked { No, Yes };
    void lookForUnsaved(Unasked unasked);
    void showUnsaved();
    void askNew();
    void askOpen();
    void showCurrent();
    void listLayers();
    void closeNext();

    Hosts m_hosts;
    Clipboard m_clipboard;
    QStackedWidget* m_pages;
    QTabWidget* m_tabs;
    QAction* m_save = nullptr;
    QAction* m_saveAs = nullptr;
    QAction* m_import = nullptr;
    QAction* m_export = nullptr;
    QAction* m_exportSelected = nullptr;
    QAction* m_close = nullptr;
    QAction* m_undo = nullptr;
    QAction* m_redo = nullptr;
    QAction* m_cut = nullptr;
    QAction* m_copy = nullptr;
    QAction* m_duplicate = nullptr;
    std::vector<QAction*> m_paste;
    QAction* m_delete = nullptr;
    QAction* m_selectAll = nullptr;
    QAction* m_selectNone = nullptr;
    std::vector<QAction*> m_arrange; // they need a selection
    // And whether it needs one. A corner can be clicked without.
    std::vector<std::pair<QAction*, bool>> m_path;
    QAction* m_check = nullptr;
    // What the left button does.
    struct ToolAction {
        QAction* action;
        Tool tool;
    };
    std::vector<ToolAction> m_tools;
    QAction* m_transform = nullptr; // one of them
    QMenu* m_toLayer = nullptr;
    QAction* m_zoomIn = nullptr;
    QAction* m_zoomOut = nullptr;
    QAction* m_fit = nullptr;
    QAction* m_snap = nullptr;
    QLabel* m_position;
    // The window closes once every project has agreed.
    bool m_isLeaving = false;
    std::unique_ptr<QProcess> m_looking; // for unsaved projects
    Unasked m_unasked = Unasked::Yes;    // whether anybody waits for what it finds
    QPointer<UnsavedDialog> m_unsaved;
    // Files that were asked for while their tabs were closing already.
    QHash<ProjectTab*, QString> m_openAgain;
};

} // namespace hobel::shell
