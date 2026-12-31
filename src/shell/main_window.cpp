// SPDX-License-Identifier: EUPL-1.2
#include "shell/main_window.h"

#include "doc/system_path.h"
#include "shell/canvas.h"
#include "shell/draw_tool.h"
#include "shell/new_project_dialog.h"
#include "shell/number_text.h"
#include "shell/path_tools.h"
#include "shell/tool_icon.h"
#include "shell/unsaved_dialog.h"

#include <QAbstractSpinBox>
#include <QAction>
#include <QActionGroup>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QFileDialog>
#include <QFileInfo>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTabWidget>
#include <QTextEdit>
#include <QToolBar>
#include <QVBoxLayout>

#include <cmath>
#include <span>
#include <string_view>
#include <utility>

namespace hobel::shell {
namespace {

constexpr int kSaidFor = 6000; // ms
constexpr double kZoomStep = 1.25;
constexpr doc::Size kUsualWorkArea{2500.0, 1250.0}; // a common board

QString text(const char* latin1) {
    return QString::fromLatin1(latin1);
}

QString coordinate(double value) {
    // Never "-0".
    return numberText(std::round(value * 100.0) / 100.0 + 0.0);
}

doc::Size lastWorkArea() {
    const QSettings settings;
    const doc::Size size{settings.value(text("newProject/width")).toDouble(),
                         settings.value(text("newProject/height")).toDouble()};
    const auto fits = [](double side) { return side > 0.0 && side <= doc::kLargestDimension; };
    return fits(size.width) && fits(size.height) ? size : kUsualWorkArea;
}

} // namespace

MainWindow::MainWindow(Hosts hosts, QWidget* parent)
    : QMainWindow(parent), m_hosts(std::move(hosts)), m_pages(new QStackedWidget),
      m_tabs(new QTabWidget), m_position(new QLabel) {
    auto* start = new QWidget;
    auto* column = new QVBoxLayout(start);
    auto* create = new QPushButton(tr("New Project..."));
    auto* open = new QPushButton(tr("Open Project..."));
    column->addStretch();
    column->addWidget(create, 0, Qt::AlignHCenter);
    column->addWidget(open, 0, Qt::AlignHCenter);
    column->addStretch();
    connect(create, &QPushButton::clicked, this, &MainWindow::askNew);
    connect(open, &QPushButton::clicked, this, &MainWindow::askOpen);

    m_tabs->setDocumentMode(true);
    m_tabs->setTabsClosable(true);
    m_tabs->setMovable(true);
    m_pages->addWidget(start);
    m_pages->addWidget(m_tabs);
    setCentralWidget(m_pages);
    statusBar()->addPermanentWidget(m_position);

    connect(m_tabs, &QTabWidget::currentChanged, this, [this] {
        m_position->clear();
        showCurrent();
    });
    connect(m_tabs, &QTabWidget::tabCloseRequested, this, [this](int index) {
        // Its questions have to be seen with it.
        m_tabs->setCurrentIndex(index);
        project(index)->close();
    });
    makeMenus();
    resize(1200, 800);
    restoreGeometry(QSettings().value(text("window/geometry")).toByteArray());
    showCurrent();
}

bool MainWindow::event(QEvent* event) {
    // Whoever types means the text, also with those keys that a field knows nothing to do with.
    if (event->type() == QEvent::ShortcutOverride) {
        const QWidget* field = focusWidget();
        const bool isTyping =
            qobject_cast<const QLineEdit*>(field) || qobject_cast<const QAbstractSpinBox*>(field) ||
            qobject_cast<const QTextEdit*>(field) || qobject_cast<const QPlainTextEdit*>(field);
        const QKeySequence keys(static_cast<const QKeyEvent*>(event)->keyCombination());
        const auto isIt = [&](const QAction* action) { return action->shortcuts().contains(keys); };
        if (isTyping && (isIt(m_cut) || isIt(m_copy) || isIt(m_duplicate) ||
                         std::ranges::any_of(m_paste, isIt))) {
            event->accept();
            return true;
        }
    }
    return QMainWindow::event(event);
}

void MainWindow::makeMenus() {
    const auto add = [this](QMenu* menu, const QString& title, const QKeySequence& keys,
                            auto&& action) {
        return menu->addAction(title, keys, this, std::forward<decltype(action)>(action));
    };
    const auto withProject = [this](void (ProjectTab::*action)()) {
        return [this, action] {
            if (ProjectTab* tab = currentProject())
                (tab->*action)();
        };
    };
    const auto withCanvas = [this](auto&& action) {
        return [this, action] {
            if (ProjectTab* tab = currentProject())
                action(tab->canvas());
        };
    };

    const auto addTools = [&](QMenu* outer, std::span<const PathTool> tools) {
        QMenu* inner = nullptr;
        const char* last = nullptr;
        for (const PathTool& tool : tools) {
            if (tool.menu && (!last || std::string_view(tool.menu) != last))
                inner = outer->addMenu(
                    QCoreApplication::translate("hobel::shell::PathTool", tool.menu));
            last = tool.menu;
            QMenu* menu = tool.menu ? inner : outer;
            const QString title = QCoreApplication::translate("hobel::shell::PathTool", tool.title);
            const auto keys = QKeySequence::fromString(QLatin1String(tool.keys));
            QAction* action = add(menu, title, keys, [this, &tool] {
                if (ProjectTab* tab = currentProject())
                    tab->usePathTool(tool);
            });
            m_path.emplace_back(action,
                                tool.clicks == PathTool::Clicks::None && !tool.isAboutSheet);
        }
    };

    QMenu* file = menuBar()->addMenu(tr("&File"));
    add(file, tr("&New Project..."), QKeySequence::New, [this] { askNew(); });
    add(file, tr("&Open Project..."), QKeySequence::Open, [this] { askOpen(); });
    add(file, tr("&Recover Unsaved..."), {}, [this] { lookForUnsaved(Unasked::No); });
    file->addSeparator();
    m_save = add(file, tr("&Save"), QKeySequence::Save, withProject(&ProjectTab::save));
    m_saveAs = add(file, tr("Save &As..."), QKeySequence::SaveAs, withProject(&ProjectTab::saveAs));
    file->addSeparator();
    m_import = add(file, tr("&Import..."), QKeySequence(Qt::CTRL | Qt::Key_I),
                   withProject(&ProjectTab::importFile));
    m_export = add(file, tr("&Export Sheet..."), QKeySequence(Qt::CTRL | Qt::Key_E),
                   withProject(&ProjectTab::exportSheet));
    m_exportSelected =
        add(file, tr("Export Se&lected..."), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_E),
            withProject(&ProjectTab::exportSelected));
    file->addSeparator();
    m_close = add(file, tr("&Close Project"), QKeySequence::Close, withProject(&ProjectTab::close));
    add(file, tr("&Quit"), QKeySequence::Quit, [this] { close(); })->setMenuRole(QAction::QuitRole);

    QMenu* edit = menuBar()->addMenu(tr("&Edit"));
    m_undo = add(edit, tr("&Undo"), QKeySequence::Undo, withProject(&ProjectTab::undo));
    m_redo = add(edit, tr("&Redo"), QKeySequence::Redo, withProject(&ProjectTab::redo));
    edit->addSeparator();
    const auto withClipboard = [this](auto&& action) {
        return [this, action] {
            if (ProjectTab* tab = currentProject())
                action(*tab, m_clipboard);
        };
    };
    using PasteTo = ProjectTab::PasteTo;
    m_cut = add(edit, tr("Cu&t"), QKeySequence::Cut,
                withClipboard([](ProjectTab& tab, Clipboard& on) { tab.cutSelected(on); }));
    m_copy = add(edit, tr("&Copy"), QKeySequence::Copy,
                 withClipboard([](ProjectTab& tab, Clipboard& on) { tab.copySelected(on); }));
    const auto addPaste = [&](const QString& title, const QKeySequence& keys, PasteTo to) {
        m_paste.push_back(add(edit, title, keys, withClipboard([to](ProjectTab& tab, Clipboard& from) {
                                  tab.paste(from, to);
                              })));
    };
    addPaste(tr("&Paste"), QKeySequence::Paste, PasteTo::ActiveLayer);
    addPaste(tr("Paste at Po&inter"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_V),
             PasteTo::Pointer);
    addPaste(tr("Paste to Its &Layers"), QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_V),
             PasteTo::ItsLayers);
    // Duplicate, the first of them, is where everybody looks for it.
    addTools(edit, arrangeTools().first(1));
    m_duplicate = m_path.back().first;
    connect(&m_clipboard, &Clipboard::changed, this, &MainWindow::showCurrent);
    m_delete = add(edit, tr("D&elete"), QKeySequence::Delete,
                   withCanvas([](Canvas& canvas) { canvas.removeSelected(); }));
    m_selectAll = add(edit, tr("Select &All"), QKeySequence::SelectAll,
                      withCanvas([](Canvas& canvas) { canvas.selectAll(); }));
    m_selectNone = add(edit, tr("Select &None"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_A),
                       withCanvas([](Canvas& canvas) { canvas.selectNone(); }));

    addDrawTools();

    // Not the bare keys: a list or a name that is being typed needs those itself.
    QMenu* arrange = menuBar()->addMenu(tr("&Arrange"));
    const auto reorder = [&](const QString& title, const QKeySequence& keys, const char* to) {
        m_arrange.push_back(add(arrange, title, keys, [this, to] {
            if (ProjectTab* tab = currentProject())
                tab->reorderSelected(text(to));
        }));
    };
    reorder(tr("Bring to &Front"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_PageUp), "front");
    reorder(tr("Bring For&ward"), QKeySequence(Qt::CTRL | Qt::Key_PageUp), "up");
    reorder(tr("Send Bac&kward"), QKeySequence(Qt::CTRL | Qt::Key_PageDown), "down");
    reorder(tr("Send to &Back"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_PageDown), "back");
    arrange->addSeparator();
    m_toLayer = arrange->addMenu(tr("Move to &Layer"));
    m_toLayer->setObjectName(text("toLayer"));
    connect(m_toLayer, &QMenu::aboutToShow, this, &MainWindow::listLayers);
    m_arrange.push_back(m_toLayer->menuAction());
    m_arrange.push_back(add(arrange, tr("Move to Layer &Above"),
                            QKeySequence(Qt::SHIFT | Qt::Key_PageUp),
                            withProject(&ProjectTab::moveSelectedUp)));
    m_arrange.push_back(add(arrange, tr("Move to Layer B&elow"),
                            QKeySequence(Qt::SHIFT | Qt::Key_PageDown),
                            withProject(&ProjectTab::moveSelectedDown)));

    arrange->addSeparator();
    addTools(arrange, arrangeTools().subspan(1));
    QMenu* transform = menuBar()->addMenu(tr("&Transform"));
    // The bar has it too.
    transform->addAction(m_transform);
    transform->addSeparator();
    addTools(transform, transformTools());
    addTools(menuBar()->addMenu(tr("&Shape")), shapeTools());
    QMenu* path = menuBar()->addMenu(tr("&Path"));
    addTools(path, pathTools());
    path->addSeparator();
    m_check = add(path, tr("Chec&k Sheet"), {}, withProject(&ProjectTab::checkSheet));

    QMenu* view = menuBar()->addMenu(tr("&View"));
    m_zoomIn = add(view, tr("Zoom &In"), QKeySequence::ZoomIn,
                   withCanvas([](Canvas& canvas) { canvas.zoomBy(kZoomStep); }));
    m_zoomOut = add(view, tr("Zoom &Out"), QKeySequence::ZoomOut,
                    withCanvas([](Canvas& canvas) { canvas.zoomBy(1.0 / kZoomStep); }));
    m_fit = add(view, tr("&Fit Sheet"), QKeySequence(Qt::CTRL | Qt::Key_0),
                withCanvas([](Canvas& canvas) { canvas.fitSheet(); }));
    view->addSeparator();
    m_snap = view->addAction(tr("&Snap to Objects"));
    m_snap->setShortcut(Qt::Key_F3);
    m_snap->setCheckable(true);
    m_snap->setChecked(QSettings().value(text("view/snap"), true).toBool());
    connect(m_snap, &QAction::toggled, this, [this](bool isSnapping) {
        QSettings().setValue(text("view/snap"), isSnapping);
        for (int i = 0; i < projectCount(); ++i)
            project(i)->canvas().setSnapping(isSnapping);
    });
}

void MainWindow::addDrawTools() {
    QMenu* menu = menuBar()->addMenu(tr("&Draw"));
    auto* bar = new QToolBar(tr("Tools"));
    bar->setObjectName(text("tools"));
    bar->setMovable(false);
    // It has a menu to hide the bar, and there is none to bring it back.
    bar->setContextMenuPolicy(Qt::PreventContextMenu);
    addToolBar(Qt::LeftToolBarArea, bar);
    auto* group = new QActionGroup(this);
    const auto add = [&](const QString& title, const Tool& tool, QMenu* in) {
        auto* action = new QAction(title, this);
        if (in)
            in->addAction(action);
        connect(action, &QAction::triggered, this, [this, tool] {
            if (ProjectTab* tab = currentProject())
                tab->useTool(tool);
        });
        action->setCheckable(true);
        group->addAction(action);
        bar->addAction(action);
        m_tools.push_back({action, tool});
        return action;
    };
    add(tr("&Select"), {}, menu);
    menu->addSeparator();
    for (const DrawTool& tool : drawTools())
        add(QCoreApplication::translate("hobel::shell::Drawing", tool.title),
            {Tool::Kind::Draw, &tool}, menu);
    menu->addSeparator();
    bar->addSeparator();
    add(tr("Sc&issors"), {Tool::Kind::Cut}, menu);
    // As in the programs for the same work. A line that is being typed in keeps its letters.
    add(tr("Edit &Nodes"), {Tool::Kind::Nodes}, menu)->setShortcut(Qt::Key_N);
    // The key that changes a name elsewhere.
    add(tr("Change S&hape"), {Tool::Kind::Shape}, menu)->setShortcut(Qt::Key_F2);
    m_transform = add(tr("Transform T&ool"), {Tool::Kind::Transform}, nullptr);
    m_transform->setShortcut(Qt::CTRL | Qt::Key_T);
    paintToolIcons();
}

void MainWindow::paintToolIcons() {
    for (const auto& [action, tool] : m_tools)
        action->setIcon(toolIcon(tool, palette().color(QPalette::ButtonText)));
}

void MainWindow::changeEvent(QEvent* event) {
    if (event->type() == QEvent::PaletteChange)
        paintToolIcons();
    QMainWindow::changeEvent(event);
}

void MainWindow::listLayers() {
    m_toLayer->clear();
    ProjectTab* tab = currentProject();
    const proto::ViewSheet* sheet = tab ? tab->shownSheet() : nullptr;
    if (!sheet)
        return;
    // As in the panel, topmost first.
    for (auto layer = sheet->layers.rbegin(); layer != sheet->layers.rend(); ++layer) {
        QString name = layer->name;
        name.replace(u'&', text("&&"));
        // Others may change the layers while the menu is open.
        QAction* action =
            m_toLayer->addAction(name, tab, [tab, id = layer->id, seen = tab->seen()] {
                tab->moveSelectedTo(id, seen);
            });
        action->setEnabled(!layer->locked);
    }
}

// ---- Tabs

int MainWindow::projectCount() const {
    return m_tabs->count();
}

ProjectTab* MainWindow::project(int index) const {
    return qobject_cast<ProjectTab*>(m_tabs->widget(index));
}

ProjectTab* MainWindow::currentProject() const {
    return qobject_cast<ProjectTab*>(m_tabs->currentWidget());
}

MainWindow::~MainWindow() {
    // It would still tell a window that is half gone.
    if (m_looking)
        m_looking->disconnect(this);
}

void MainWindow::openProject(const QString& path) {
    const auto found = proto::ProjectPath::of(path, proto::ProjectPath::For::Existing);
    const bool isMistakable = doc::isMistakable(path);
    if (!found || isMistakable) {
        auto* box =
            new QMessageBox(QMessageBox::Warning, tr("HobelCAM"), {}, QMessageBox::Ok, this);
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->setTextFormat(Qt::PlainText);
        box->setText(tr("%1 could not be opened.").arg(QFileInfo(path).fileName()) + text("\n\n") +
                     (isMistakable ? tr("A file or folder on this path has a name that is not "
                                        "UTF-8.\nGive it another name first.")
                                   : found.error().message));
        box->open();
        return;
    }
    const int index = indexOf(found.value());
    if (index < 0) {
        add(found.value(), proto::Mode::Open, {});
        return;
    }
    m_tabs->setCurrentIndex(index);
    if (ProjectTab* tab = project(index); tab->isLeaving())
        m_openAgain[tab] = path;
}

int MainWindow::indexOf(const proto::ProjectPath& path) const {
    for (int i = 0; i < m_tabs->count(); ++i)
        if (project(i)->client().path() == path.shared())
            return i;
    return -1;
}

void MainWindow::offerUnsaved() {
    lookForUnsaved(Unasked::Yes);
}

void MainWindow::lookForUnsaved(Unasked unasked) {
    if (m_unsaved) {
        m_unsaved->raise();
        m_unsaved->activateWindow();
        return;
    }
    if (unasked == Unasked::No)
        statusBar()->showMessage(tr("Looking for unsaved projects..."));
    if (m_looking) {
        // The one that began with the program. From now on somebody waits for it.
        if (unasked == Unasked::No)
            m_unasked = unasked;
        return;
    }
    m_unasked = unasked;
    // Only `hobel` can read what a crash left.
    m_looking = std::make_unique<QProcess>();
    m_looking->setProgram(m_hosts.program);
    m_looking->setArguments({text("unsaved"), text("--json")});
    m_looking->setStandardInputFile(QProcess::nullDevice());
    connect(
        m_looking.get(), &QProcess::finished, this, [this] { showUnsaved(); },
        Qt::QueuedConnection);
    connect(
        m_looking.get(), &QProcess::errorOccurred, this,
        [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart)
                showUnsaved();
        },
        Qt::QueuedConnection);
    m_looking->start();
}

void MainWindow::showUnsaved() {
    auto unsaved = readUnsaved(m_looking->readAllStandardOutput());
    m_looking.reset();
    const bool isAsked = m_unasked == Unasked::No;
    if (isAsked)
        statusBar()->clearMessage();
    // A tab asks for itself.
    if (unsaved)
        std::erase_if(unsaved->projects,
                      [this](const UnsavedProject& each) { return indexOf(each.path) >= 0; });
    // What cannot be recovered is no reason to disturb anybody at every start.
    if (!unsaved || (unsaved->projects.empty() && (!isAsked || unsaved->left.empty()))) {
        if (isAsked)
            statusBar()->showMessage(unsaved
                                         ? tr("There is nothing to recover.")
                                         : tr("It could not be found out what can be recovered."),
                                     kSaidFor);
        return;
    }
    m_unsaved = new UnsavedDialog(*unsaved, this);
    m_unsaved->setAttribute(Qt::WA_DeleteOnClose);
    connect(m_unsaved, &QDialog::accepted, this, [this] {
        for (const proto::ProjectPath& path : m_unsaved->chosen())
            if (indexOf(path) < 0)
                add(path, proto::Mode::Recover, {});
    });
    m_unsaved->open();
}

void MainWindow::openPassed(const QStringList& files, const QString& token) {
    // It was about to close, and is wanted again.
    m_isLeaving = false;
    for (const QString& file : files)
        openProject(file);
    if (!token.isEmpty())
        qputenv("XDG_ACTIVATION_TOKEN", token.toUtf8());
    // Already closed, if a message that belongs to no window keeps the program running.
    show();
    setWindowState(windowState() & ~Qt::WindowMinimized);
    raise();
    activateWindow();
}

void MainWindow::newProject(doc::Size workArea) {
    add(proto::ProjectPath::untitled(), proto::Mode::New,
        {{text("size"), QJsonArray{workArea.width, workArea.height}}});
}

ProjectTab* MainWindow::add(proto::ProjectPath path, proto::Mode mode, QJsonObject args) {
    auto* tab = new ProjectTab(m_hosts, std::move(path), mode, std::move(args));
    connect(tab, &ProjectTab::changed, this, [this, tab] {
        const int index = m_tabs->indexOf(tab);
        m_tabs->setTabText(index, tab->title().replace(u'&', text("&&")));
        m_tabs->setTabToolTip(index, tab->client().isUntitled()
                                         ? QString()
                                         : tab->client().shownPath().toHtmlEscaped());
        showCurrent();
    });
    connect(tab, &ProjectTab::closed, this, [this, tab] { remove(tab); });
    connect(tab, &ProjectTab::closeRefused, this, [this, tab] {
        m_isLeaving = false;
        m_openAgain.remove(tab);
    });
    connect(tab, &ProjectTab::said, this, [this, tab](const QString& message) {
        if (tab == currentProject())
            statusBar()->showMessage(message, kSaidFor);
    });
    connect(&tab->canvas(), &Canvas::pointerMoved, this, [this](geom::Vec2 point) {
        m_position->setText(tr("X %1   Y %2 mm").arg(coordinate(point.x), coordinate(point.y)));
    });
    connect(&tab->canvas(), &Canvas::pointerLeft, m_position, &QLabel::clear);
    tab->canvas().setSnapping(m_snap->isChecked());
    m_tabs->setCurrentIndex(m_tabs->addTab(tab, tab->title().replace(u'&', text("&&"))));
    showCurrent();
    return tab;
}

void MainWindow::remove(ProjectTab* tab) {
    m_tabs->removeTab(m_tabs->indexOf(tab));
    tab->deleteLater();
    if (const QString path = m_openAgain.take(tab); !path.isEmpty())
        openProject(path);
    showCurrent();
    if (m_isLeaving)
        closeNext();
}

void MainWindow::showCurrent() {
    const ProjectTab* tab = currentProject();
    const bool isReady = tab && tab->isReady();
    for (QAction* action :
         {m_save, m_saveAs, m_import, m_export, m_undo, m_redo, m_selectAll, m_selectNone, m_check})
        action->setEnabled(isReady);
    // What is selected is the object from before, and nobody has that in mind now.
    m_delete->setEnabled(isReady && !tab->isDrawing());
    m_cut->setEnabled(isReady && !tab->isDrawing() && tab->hasSelection());
    m_copy->setEnabled(isReady && tab->hasSelection());
    for (QAction* action : m_paste)
        action->setEnabled(isReady && m_clipboard.hasDrawing());
    for (QAction* action : {m_zoomIn, m_zoomOut, m_fit})
        action->setEnabled(isReady);
    for (const auto& [action, tool] : m_tools) {
        action->setEnabled(isReady);
        action->setChecked(tool.hasButtonOf(tab ? tab->tool() : Tool()));
    }
    m_exportSelected->setEnabled(tab && tab->hasSelection());
    const bool hasSelection = tab && tab->hasSelection();
    for (QAction* action : m_arrange)
        action->setEnabled(hasSelection);
    for (const auto& [action, needsSelection] : m_path)
        action->setEnabled(needsSelection ? hasSelection : isReady);
    m_close->setEnabled(tab != nullptr);
    m_pages->setCurrentIndex(tab ? 1 : 0);
    setWindowTitle(tab ? tr("%1 - HobelCAM").arg(tab->title()) : tr("HobelCAM"));
}

// ---- Asking

void MainWindow::askNew() {
    auto* dialog = new NewProjectDialog(lastWorkArea(), this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &QDialog::accepted, this, [this, dialog] {
        const doc::Size size = dialog->workArea();
        QSettings settings;
        settings.setValue(text("newProject/width"), size.width);
        settings.setValue(text("newProject/height"), size.height);
        newProject(size);
    });
    dialog->open();
}

void MainWindow::askOpen() {
    auto* dialog = new QFileDialog(this, tr("Open Project"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setFileMode(QFileDialog::ExistingFiles);
    dialog->setNameFilters({tr("HobelCAM projects (*.hbl)"), tr("All files (*)")});
    connect(dialog, &QFileDialog::filesSelected, this, [this](const QStringList& paths) {
        for (const QString& path : paths)
            openProject(path);
    });
    dialog->open();
}

// ---- Leaving

void MainWindow::closeEvent(QCloseEvent* event) {
    if (m_tabs->count() == 0) {
        QSettings().setValue(text("window/geometry"), saveGeometry());
        event->accept();
        return;
    }
    event->ignore();
    m_isLeaving = true;
    m_openAgain.clear();
    closeNext();
}

void MainWindow::closeNext() {
    if (ProjectTab* tab = currentProject())
        tab->close();
    else
        close();
}

} // namespace hobel::shell
