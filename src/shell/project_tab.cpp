// SPDX-License-Identifier: EUPL-1.2
#include "shell/project_tab.h"

#include "doc/system_path.h"
#include "geom/compare.h"
#include "geom/path.h"
#include "geom/tolerance.h"
#include "shell/canvas.h"
#include "shell/check_panel.h"
#include "shell/draw_panel.h"
#include "shell/import_dialog.h"
#include "shell/letter_maker.h"
#include "shell/lettering_box.h"
#include "shell/node_hand.h"
#include "shell/node_panel.h"
#include "shell/path_panel.h"
#include "shell/path_tools.h"
#include "shell/side_panel.h"
#include "shell/text_refusal.h"
#include "shell/transform_panel.h"
#include "shell/working_copy.h"

#include <QCoreApplication>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSettings>
#include <QSplitter>
#include <QStackedLayout>
#include <QTemporaryDir>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <ranges>
#include <set>
#include <utility>

namespace hobel::shell {
namespace {

constexpr qsizetype kMostNotes = 6;

QString text(const char* latin1) {
    return QString::fromLatin1(latin1);
}

const PathTool& transformTool(QStringView command) {
    return *std::ranges::find(transformTools(), command,
                              [](const PathTool& each) { return text(each.command); });
}

QString whyNot(const PathTool& tool) {
    return QCoreApplication::translate("hobel::shell::PathTool", tool.failed);
}

// Names and messages come from files and other programs, and must not be read as HTML.
QLabel* plainLabel() {
    auto* label = new QLabel;
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    return label;
}

// A line above the picture, with buttons at its end.
QWidget* strip(QLabel* label, const std::vector<QPushButton*>& buttons) {
    auto* widget = new QFrame;
    widget->setFrameShape(QFrame::StyledPanel);
    widget->setAutoFillBackground(true);
    auto* row = new QHBoxLayout(widget);
    row->addWidget(label, 1);
    for (QPushButton* button : buttons)
        row->addWidget(button);
    widget->hide();
    return widget;
}

const proto::RpcError* refusal(const ProjectClient::Outcome& outcome) {
    return std::get_if<proto::RpcError>(&outcome);
}

bool hasSheet(const proto::View& view, const doc::Id& id) {
    return std::ranges::find(view.sheets, id, &proto::ViewSheet::id) != view.sheets.end();
}

QString cutHint(Scissors::Cut::Kind kind) {
    using Kind = Scissors::Cut::Kind;
    switch (kind) {
    case Kind::Locked:
        return ProjectTab::tr("This outline is on a locked layer.");
    case Kind::NoMeeting:
        return ProjectTab::tr("This outline meets nothing, so there is no piece to cut off.");
    case Kind::AtMeeting:
        return ProjectTab::tr("Outlines meet here. Point at the piece that is to go.");
    case Kind::Object:
        return ProjectTab::tr("This outline meets others at its ends only, so all of it goes.");
    case Kind::Contour:
        // The picture does not say which of the two it is.
        return ProjectTab::tr("Nothing would be left of this outline. Ungroup the object, or break "
                              "it apart into outlines, to remove one of them.");
    case Kind::Nothing:
    case Kind::Piece:
        break;
    }
    return ProjectTab::tr("Click the piece of an outline that is to go. It reaches to where the "
                          "outline meets something on both sides.");
}

// Worked out from two views, so not to the last bit.
bool isSameBox(const geom::Bounds& a, const geom::Bounds& b) {
    return geom::isSame(a.min, b.min) && geom::isSame(a.max, b.max);
}

bool isSamePiece(const geom::Contour& a, const geom::Contour& b) {
    if (!isSameBox(a.bounds(), b.bounds()) || !geom::isSame(a.length(), b.length()))
        return false;
    // The two sides of a petal have both in common. A few places are enough to tell such pieces
    // apart, and an outline can have very many segments.
    constexpr std::size_t kPlaces = 8;
    const auto& segments = a.segments();
    const std::size_t step = segments.size() / kPlaces + 1;
    for (std::size_t i = segments.size() / 2 % step; i < segments.size(); i += step) {
        // The ends too, as two bevels can cross in their middles.
        for (const double t : {0.0, 0.5, 1.0}) {
            const geom::Vec2 place = segments[i].pointAt(t);
            const geom::ContourPlace there = geom::nearestPlace(b, place);
            if (!geom::isSame(b.segments()[there.segment].pointAt(there.t), place))
                return false;
        }
    }
    return true;
}

// How long closing waits for what is not finished before it asks.
constexpr std::chrono::milliseconds kPatience(1000);

// Whether it can only be done once the picture has everything before it.
bool needsPicture(auto kind) {
    using Kind = decltype(kind);
    return kind == Kind::Order || kind == Kind::Click || kind == Kind::Selected ||
           kind == Kind::Step;
}

// Whether it is a step to undo.
bool isEdit(auto kind) {
    using Kind = decltype(kind);
    return kind != Kind::History && kind != Kind::Choice && kind != Kind::File;
}

// How a project begins that has nothing to recover.
proto::Mode withoutRecovering(proto::Mode mode, const proto::ProjectPath& path) {
    if (mode != proto::Mode::Recover)
        return mode;
    return path.isUntitled() ? proto::Mode::New : proto::Mode::Open;
}

// Where doc::isMistakable(): what was chosen in a dialog cannot be told from something else.
proto::RpcError notToBeTold() {
    return proto::rpcError(
        text("invalid_path"),
        ProjectTab::tr("A file or folder on this path has a name that is not UTF-8."),
        ProjectTab::tr("Give it another name first."));
}

} // namespace

ProjectTab::ProjectTab(Hosts hosts, proto::ProjectPath path, proto::Mode mode, QJsonObject args,
                       QWidget* parent)
    : QWidget(parent), m_hosts(std::move(hosts)), m_path(std::move(path)),
      m_mode(withoutRecovering(mode, m_path)), m_args(std::move(args)), m_tried(mode),
      m_pages(new QStackedLayout(this)), m_page(new QWidget), m_message(plainLabel()),
      m_details(plainLabel()), m_progress(new QProgressBar), m_again(new QPushButton),
      m_leave(new QPushButton), m_work(new QWidget), m_stop(new QPushButton),
      m_noteText(plainLabel()), m_canvas(new Canvas), m_letterMaker(new LetterMaker(this)),
      m_panel(new SidePanel), m_below(new QVBoxLayout) {
    m_message->setAlignment(Qt::AlignCenter);
    m_message->setObjectName(text("message"));
    m_details->setAlignment(Qt::AlignCenter);
    m_details->setObjectName(text("details"));
    m_details->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_progress->setMaximumWidth(300);
    m_again->setObjectName(text("again"));
    m_leave->setObjectName(text("leave"));
    auto* buttons = new QHBoxLayout;
    buttons->addStretch();
    buttons->addWidget(m_again);
    buttons->addWidget(m_leave);
    buttons->addStretch();
    auto* column = new QVBoxLayout(m_page);
    column->addStretch();
    column->addWidget(m_message);
    column->addWidget(m_details);
    column->addWidget(m_progress, 0, Qt::AlignHCenter);
    column->addLayout(buttons);
    column->addStretch();
    m_pages->addWidget(m_page);

    auto* silence = plainLabel();
    silence->setText(tr("This project is not answering."));
    auto* wait = new QPushButton(tr("Wait"));
    m_silent = strip(silence, {wait, m_stop});
    m_silent->setObjectName(text("silent"));
    m_stop->setObjectName(text("stop"));
    auto* seen = new QPushButton(tr("OK"));
    m_notes = strip(m_noteText, {seen});
    m_notes->setObjectName(text("notes"));
    auto* sides = new QSplitter;
    sides->addWidget(m_canvas);
    sides->addWidget(m_panel);
    sides->setStretchFactor(0, 1);
    sides->setStretchFactor(1, 0);
    sides->setChildrenCollapsible(false);
    auto* work = new QVBoxLayout(m_work);
    work->setContentsMargins(0, 0, 0, 0);
    work->setSpacing(0);
    work->addWidget(m_silent);
    work->addWidget(m_notes);
    work->addWidget(sides, 1);
    work->addLayout(m_below);
    m_pages->addWidget(m_work);

    connect(seen, &QPushButton::clicked, m_notes, &QWidget::hide);
    connect(wait, &QPushButton::clicked, this, [this] { m_client->waitLonger(); });
    connect(m_stop, &QPushButton::clicked, this, [this] { m_client->stop(); });
    connect(m_again, &QPushButton::clicked, this, [this] { start(m_next); });
    connect(m_leave, &QPushButton::clicked, this, &ProjectTab::close);
    connect(m_panel, &SidePanel::sheetAsked, this, &ProjectTab::showSheet);
    connect(m_panel, &SidePanel::editAsked, this, &ProjectTab::edit);
    connect(m_panel, &SidePanel::stepAsked, this,
            [this](const std::function<std::optional<PanelEdit>()>& make) {
                if (!takesOrders())
                    return;
                m_canvas->leaveGesture();
                inTurn({Waiting::Kind::Step, [this, make] {
                            if (const std::optional<PanelEdit> edit = make())
                                carryOutEdit(*edit);
                        }});
            });
    connect(m_canvas, &Canvas::moveAsked, this,
            [this](const std::vector<doc::Id>& ids, geom::Vec2 by) {
                // The mouse has hold of what can be seen. The keys are about what is selected.
                if (m_canvas->isNudging() && m_nudged)
                    return aboutAim(m_nudged, [this, by](const Chosen& chosen, const Coming&) {
                        m_copy->move(chosen.ids, by);
                    });
                inTurn({Waiting::Kind::Edit, [this, ids, by] { m_copy->move(ids, by); }});
            });
    connect(m_canvas, &Canvas::chosen, this, [this] { ++m_choice; });
    m_canvas->setAwaiting([this] { return isReady() && !m_coming.expired(); });
    connect(m_canvas, &Canvas::pullAsked, this,
            [this](const std::vector<doc::Id>& ids, const Pull& pull, const geom::Bounds& box) {
                if (m_transformPanel)
                    m_transformPanel->forgetTyped();
                const auto act = [this, ids, pull] {
                    const PathTool& tool = transformTool(pull.command());
                    m_copy->pull(ids, pull.command(), pull.args(), pull.transform(), whyNot(tool),
                                 whenDone(tool));
                };
                if (!m_isPullEarly && !m_copy->isBehind())
                    return inTurn({Waiting::Kind::Edit, act});
                inTurn({Waiting::Kind::Order, [this, act, box] {
                            if (m_transformer.isEmpty() || !isSameBox(box, m_transformer.box()))
                                return giveUpThis(tr("What was done before has changed the size or "
                                                     "place meanwhile. Pull at the handle again."));
                            act();
                        }});
            });
    // What is pulled then is about a picture that something on its way can change.
    connect(m_canvas, &Canvas::gestureBegan, this, [this] {
        m_isPullEarly = m_copy && m_copy->isBehind();
        m_nudged = m_canvas->isNudging() && !m_coming.expired() ? takeAim() : nullptr;
    });
    connect(m_canvas, &Canvas::pulled, this, [this] {
        if (m_transformPanel)
            m_transformPanel->follow(m_canvas->pull(), m_canvas->pulledPoint());
    });
    connect(m_canvas, &Canvas::referenceAsked, this, [this](geom::Vec2 point) {
        if (!m_transformPanel)
            return;
        m_entered.reset();
        m_transformer.put(point);
        m_canvas->setReference(m_transformer.point());
    });
    connect(m_canvas, &Canvas::removeAsked, this, &ProjectTab::removeObjects);
    connect(m_canvas, &Canvas::openAsked, this, [this] {
        // Beside other work the second click is only a click.
        if (!m_pathPanel && (m_shapePanel || tool() == Tool{}))
            useTool({Tool::Kind::Shape});
    });
    connect(m_canvas, &Canvas::drawingChanged, this, &ProjectTab::showDrawing);
    connect(m_canvas, &Canvas::drawAsked, this, &ProjectTab::draw);
    connect(m_letterMaker, &LetterMaker::made, m_canvas, &Canvas::setLetters);
    connect(m_canvas, &Canvas::textMissed, this, [this] {
        if (m_drawPanel && m_drawPanel->lettering())
            m_drawPanel->lettering()->setFocusToText();
    });
    connect(m_canvas, &Canvas::drawBlocked, this, [this] { emit said(whyNotDrawn()); });
    connect(m_canvas, &Canvas::drawingLeft, this, [this] { useTool({}); });
    connect(m_canvas, &Canvas::pointedAt, this, [this](geom::Vec2 point) {
        // What was clicked stays marked until it is gone.
        if (m_cutPanel && isReady() && !m_copy->isBehind())
            showCut(point, m_canvas->reach());
        else if (isAtCorners())
            showCorner(point);
    });
    connect(m_canvas, &Canvas::pointedNowhere, this, [this] {
        if (m_cutPanel && !m_copy->isBehind())
            m_canvas->setPiece({});
        else if (isAtCorners())
            showCorner({});
    });
    connect(m_canvas, &Canvas::picked, this, [this](geom::Vec2 point) {
        if (m_transformPanel) {
            m_entered.reset();
            m_transformer.put(point);
            pickReference(false);
        } else {
            m_cutPanel ? cut(point) : pickCorner(point);
        }
    });
    connect(m_canvas, &Canvas::pickingLeft, this, [this] {
        if (m_transformPanel)
            pickReference(false);
        else
            m_cutPanel ? useTool({}) : letGoOfSide();
    });
    connect(m_canvas, &Canvas::numberBegun, this, [this](const QString& typed) {
        if (m_drawPanel)
            m_drawPanel->beginNumber(typed);
    });
    m_patience.setSingleShot(true);
    connect(&m_patience, &QTimer::timeout, this, &ProjectTab::askToCloseWithout);
    connect(m_canvas, &Canvas::released, this, &ProjectTab::closeInTurn);
    start(m_tried);
}

ProjectTab::~ProjectTab() = default;

void ProjectTab::start(proto::Mode mode) {
    if (m_client && m_client->state() != ProjectClient::State::Ended)
        return;
    m_isLeaving = false;
    m_isTooLate = false;
    m_hasNotes = false;
    m_conflict.reset();
    m_imported.reset();
    m_broken.clear();
    m_nudged.reset();
    m_copied.clear();
    m_waiting.clear();
    m_unanswered.clear();
    m_patience.stop();
    closePathPanel();
    closeCheckPanel();
    if (const QStringList kept = keepTyped(); !kept.isEmpty())
        emit said(kept.join(u' '));
    if (const Drawing* drawing = m_canvas->drawing(); !drawing || !drawing->hasWork())
        leaveTool();
    m_canvas->forgetDrawn();
    m_nextSheet.clear();
    m_tried = mode;
    m_copy.reset();
    m_client.reset();
    m_isAskingAboutLine = false;
    m_client = std::make_unique<ProjectClient>(m_hosts.registry, m_path, mode, m_hosts.program,
                                               m_hosts.times);
    ProjectClient* client = m_client.get();
    connect(client, &ProjectClient::stateChanged, this, &ProjectTab::showState,
            Qt::QueuedConnection);
    m_undos.clear();
    m_followedTo = 0;
    connect(client, &ProjectClient::undone, this,
            [this](qint64 revision) { m_undos.push_back({revision, m_choice}); });
    // Queued, and by then there can be another client.
    connect(
        client, &ProjectClient::unoccupied, this,
        [this] {
            if (!m_waiting.empty() || m_closeWaits)
                carryOutWaiting();
        },
        Qt::QueuedConnection);
    m_copy = std::make_unique<WorkingCopy>(*client);
    WorkingCopy* copy = m_copy.get();
    connect(copy, &WorkingCopy::changed, this, &ProjectTab::showView);
    connect(copy, &WorkingCopy::refused, this, [this](const QString& message) {
        // The strip shows what was to become of the shape.
        m_numbered = {};
        QString kept;
        if (std::exchange(m_isShapeLost, false)) {
            m_lostWords.clear(); // They come back with the rest.
            const bool isInFields = m_shapePanel && m_shapePanel->takeBack();
            if (!m_shapePanel) {
                m_typing.takeBack();
                for (const QString& words : m_typing.takeWords()) {
                    keepWords(words);
                    kept = u' ' + tr("The changed text is kept for the text tool.");
                }
            }
            if (!isInFields && !(m_shapePanel ? m_shapePanel->waiting() : m_typing).isEmpty())
                kept += u' ' + shapeWaits(false);
        }
        leaveOut();
        sayRefused(message + kept);
    });
    connect(copy, &WorkingCopy::stepRefused, this, &ProjectTab::leaveOut);
    connect(m_canvas, &Canvas::gestureBegan, copy, &WorkingCopy::begin);
    connect(m_canvas, &Canvas::gestureEnded, copy, &WorkingCopy::end);
    connect(m_canvas, &Canvas::selectAsked, copy, &WorkingCopy::select);
    connect(client, &ProjectClient::fileChanged, this, [this] {
        // To find it again after a crash.
        if (!m_client->isUntitled())
            if (const auto path = proto::ProjectPath::of(m_client->shownPath(),
                                                         proto::ProjectPath::For::Existing)) {
                // Found under the old name, as the program ended when the file had been written
                // and the recovery data had not followed yet.
                if (m_tried == proto::Mode::Recover && !m_hasNotes && m_movedFrom.isEmpty() &&
                    path.value().key() != m_path.key())
                    m_movedFrom = m_path.isUntitled() ? tr("Untitled")
                                                      : QFileInfo(m_path.file()).completeBaseName();
                m_path = path.value();
                m_mode = proto::Mode::Open;
                m_args = {};
            }
        emit changed();
    });
    connect(client, &ProjectClient::silentChanged, this, [this] {
        m_stop->setText(m_client->canStop() ? tr("Stop This Project") : tr("Disconnect"));
        m_stop->setToolTip(m_client->canStop()
                               ? tr("It can be reopened with every change that was finished.")
                               : tr("Another program started this project. It may go on "
                                    "running without this window."));
        m_silent->setVisible(m_client->isSilent());
    });
    connect(client, &ProjectClient::progress, this,
            [this](double fraction, const QString& message) {
                m_progress->setRange(0, fraction < 0.0 ? 0 : 1000);
                m_progress->setValue(static_cast<int>(1000.0 * fraction));
                m_details->setText(message);
            });
    client->start(mode == proto::Mode::Recover ? QJsonObject() : m_args);
    showState();
}

// ---- What is seen

QString ProjectTab::nameOfFile() const {
    return m_client->isUntitled() ? tr("Untitled")
                                  : QFileInfo(m_client->shownPath()).completeBaseName();
}

QString ProjectTab::title() const {
    return m_client->hasUnsaved() ? nameOfFile() + u'*' : nameOfFile();
}

void ProjectTab::showState() {
    using State = ProjectClient::State;
    switch (m_client->state()) {
    case State::Finding:
    case State::Loading:
        m_message->setText(m_tried == proto::Mode::Recover ? tr("Recovering %1").arg(nameOfFile())
                                                           : tr("Opening %1").arg(nameOfFile()));
        m_details->clear();
        m_progress->setRange(0, 0);
        m_progress->show();
        m_again->hide();
        m_leave->setText(tr("Cancel"));
        m_leave->show();
        m_pages->setCurrentWidget(m_page);
        break;
    case State::Ready: // the first view shows it
    case State::Closing:
        break;
    case State::Ended:
        m_patience.stop();
        m_closeWaits = false;
        while (!m_questions.empty()) {
            delete m_questions.front();
            m_questions.pop_front();
        }
        delete m_importing;
        delete m_pathPanel;
        delete m_checkPanel;
        // Only what waited when the person chose to close without it. More may have come since.
        const bool isClosed = m_client->end() == ProjectClient::End::Closed;
        const bool isWithout = isClosed && m_leavesOut;
        const auto isWork = [](const Waiting& each) {
            return isEdit(each.kind) || each.kind == Waiting::Kind::History ||
                   each.kind == Waiting::Kind::File;
        };
        const bool isAnyWork = std::ranges::any_of(m_waiting, isWork);
        const bool hasWaited = std::ranges::any_of(m_waiting, [&](const Waiting& each) {
            return isWork(each) && !(isWithout && each.isLeftOut);
        });
        // Neither the button nor the last arrow key comes up in time.
        const bool isChanging = m_canvas->isChanging();
        if (isChanging) {
            m_canvas->letGo();
            m_canvas->leaveGesture();
        }
        // What was drawn and written is there to be placed again, unless the person has closed the
        // project without waiting for it. Nobody knows whether the host still did what it has not
        // answered. Placed twice is better than lost.
        for (const auto& [number, each] : std::exchange(m_unanswered, {}))
            if (!(isWithout && each.isLeftOut))
                each.giveUp();
        for (const Waiting& each : std::exchange(m_waiting, {}))
            if (each.giveUp && !(isWithout && each.isLeftOut))
                each.giveUp();
        const bool isUnanswered = m_copy && m_copy->giveUp(!isWithout);
        // The host had already agreed to close. Then only the person can say whether that is well,
        // unless all of it was to be thrown away.
        m_isTooLate = isClosed && !m_hasDiscarded &&
                      (hasWaited || isUnanswered || isChanging || m_panel->isNaming());
        const QStringList words = std::exchange(m_lostWords, {});
        const bool isMissing = std::exchange(m_isMissing, false) || isUnanswered || isChanging ||
                               m_panel->isNaming() || (isClosed && isShapeTyped());
        QStringList left;
        if (isAnyWork && !m_isTooLate)
            left += tr("What was still waiting to be done was left out.");
        if (!isWithout || m_isTooLate) {
            for (const QString& each : words)
                keepWords(each);
            if (isMissing && !m_isTooLate)
                left += tr("What you did last may be missing. Look at it when the project is open "
                           "again.");
            if (!isClosed)
                left += keepTyped();
            if (!m_unplaced.empty())
                left += tr("Shapes that may not have been drawn come back with their tool, one "
                           "after the other.");
        }
        if (!left.isEmpty())
            emit said(left.join(u' '));
        // Begun after the host was asked, which has closed the project by now.
        if (!isClosed || !askAboutHalfDone([this] { emit closed(); })) {
            keepTyped();
            if (const Drawing* drawing = m_canvas->drawing(); !drawing || !drawing->hasWork())
                leaveTool();
            showEnd();
        }
        // No answer comes any more, and "Exporting..." would be a promise.
        for (const QString& name : std::exchange(m_exporting, {}))
            emit said(tr("%1 was not exported.").arg(name));
        break;
    }
    emit changed();
}

// Where the host that found nothing under the old path says the project went.
ProjectTab::Moved ProjectTab::movedTo() const {
    using proto::ProjectPath;
    const QJsonObject& told = m_client->error().data;
    if (!m_mayHaveMoved || !told.contains(text("moved_to")))
        return {};
    QStringList files{told.value(text("moved_to")).toString()};
    for (const QJsonValue& file : told.value(text("also_moved_to")).toArray())
        files << file.toString();
    const auto there = [](const QString& file) -> std::optional<ProjectPath> {
        const auto path = ProjectPath::of(file, ProjectPath::For::Existing);
        return path ? std::optional(path.value()) : std::nullopt;
    };
    if (m_movesTo.isEmpty()) {
        // Somebody else saved it. Which one that was, only the times of the files tell.
        for (const QString& file : files)
            if (auto path = there(file))
                return {true, std::move(path)};
        return {true, {}};
    }
    // This window asked for a name. A trace of another one is from an earlier crash.
    const auto asked = there(m_movesTo);
    for (const QString& file : files) {
        auto path = there(file);
        if (asked && path && asked->key() == path->key())
            return {true, std::move(path)};
        // The disk that it is on may have been taken out. Without it the two paths cannot be
        // resolved, and links or upper case may make them differ, so the name has to do.
        if (!asked && !path &&
            QFileInfo(file).fileName().compare(QFileInfo(m_movesTo).fileName(),
                                               Qt::CaseInsensitive) == 0)
            return {true, {}};
    }
    return {};
}

void ProjectTab::showEnd() {
    using End = ProjectClient::End;
    using proto::Mode;
    const End end = m_client->end();
    if (end == End::Closed) {
        emit closed();
        return;
    }
    const doc::Error& error = m_client->error();
    const bool wasRecovering = m_tried == Mode::Recover;
    // A host that stopped while it brought the project back has said nothing new about that.
    if (end != End::Failed && (m_client->mayHaveMoved() || !wasRecovering || m_client->view())) {
        m_mayHaveMoved = m_client->mayHaveMoved();
        m_movesTo = m_client->movesTo();
    }
    if (end == End::Failed && wasRecovering && error.code == u"not_found" && !m_isLeaving) {
        // It stopped just after a save-as, and what is under the old path is older. Only if this
        // window has seen one begin: such a trace can also be from another day.
        const Moved moved = movedTo();
        if (moved.path) {
            m_movedFrom = nameOfFile();
            m_path = *moved.path;
            m_mode = Mode::Open;
            m_args = {};
            start(Mode::Recover);
            return;
        }
        // It stopped before anything was changed, or somebody saved it meanwhile.
        if (!moved.isSo && (m_mode == Mode::Open || !m_args.isEmpty())) {
            start(m_mode);
            return;
        }
    }
    m_silent->hide();
    m_notes->hide();
    m_progress->hide();
    m_leave->setText(tr("Close"));
    m_leave->show();
    bool canGoOn = true;
    if (end != End::Failed) {
        m_message->setText(end == End::Stopped ? tr("This project was stopped.")
                                               : tr("This project stopped working."));
        m_details->setText(tr("Reopen it to go on after the last change that was finished."));
        m_again->setText(tr("Reopen"));
        m_next = Mode::Recover;
    } else if (error.code == u"recovery_required") {
        m_message->setText(
            tr("%1 has changes from before a crash that are not in its file.").arg(nameOfFile()));
        m_details->setText(tr("Recover them to look at them. If you do not want them, close the "
                              "project then without saving."));
        m_again->setText(tr("Recover"));
        m_next = Mode::Recover;
    } else {
        m_message->setText(wasRecovering
                               ? tr("The changes to %1 could not be recovered.").arg(nameOfFile())
                               : tr("%1 could not be opened.").arg(nameOfFile()));
        m_details->setText(error.hint.isEmpty() ? error.message
                                                : error.message + u'\n' + error.hint);
        // The host has put them aside, so that they are no longer in the way.
        const bool isAside = wasRecovering && error.code == u"damaged";
        m_again->setText(isAside ? tr("Open the Saved File") : tr("Try Again"));
        m_next = isAside ? m_mode : m_tried;
        canGoOn = !isAside || m_mode == Mode::Open;
    }
    m_again->setVisible(canGoOn);
    m_pages->setCurrentWidget(m_page);
    if (m_isLeaving)
        refuseClose();
}

void ProjectTab::showNotes() {
    // Once, and not again when closing it was refused.
    if (std::exchange(m_hasNotes, true))
        return;
    QStringList lines;
    if (const QString before = std::exchange(m_movedFrom, {}); !before.isEmpty())
        lines << tr("%1 was saved as %2 before the project stopped. This is %2.")
                     .arg(before, nameOfFile());
    if (m_client->isRecovered() && m_client->hasUnsaved())
        lines << tr("The changes that were not saved are back. Save the project to keep them.");
    if (!m_client->interrupted().isEmpty())
        lines << tr("%1 was running when the project stopped. It changed nothing.")
                     .arg(m_client->interrupted());
    if (!m_client->readOnly().isEmpty())
        lines << m_client->readOnly();
    const QJsonArray& notes = m_client->notes();
    const qsizetype shown = std::min(notes.size(), kMostNotes);
    for (qsizetype i = 0; i < shown; ++i)
        lines << notes[i][text("message")].toString();
    if (shown < notes.size())
        lines << tr("And %n more.", nullptr, static_cast<int>(notes.size() - shown));
    m_noteText->setText(lines.join(u'\n'));
    m_notes->setVisible(!lines.isEmpty());
}

void ProjectTab::showView() {
    // That leads to here again.
    if (followCopies())
        return;
    showNotes();
    if (hasSheet(*m_copy->view(), m_nextSheet))
        showSheet(std::exchange(m_nextSheet, {}));
    else
        showSheet(m_canvas->sheet());
    if (m_pages->currentWidget() != m_work) {
        m_pages->setCurrentWidget(m_work);
        m_canvas->setFocus();
    }
    if (m_conflict && m_client->view()->revision >= m_conflict->revision) {
        m_hasLeftOut = std::exchange(m_conflict, std::nullopt)->hasLeftOut;
        sayRefused(tr("Someone else changed the project meanwhile. Look at it, then try again."));
    }
    if (m_imported && m_client->view()->revision >= m_imported->revision)
        showImported();
    while (!m_broken.empty() && m_client->view()->revision >= m_broken.front().revision)
        showBroken();
    if (m_hadSelection != hasSelection()) {
        m_hadSelection = !m_hadSelection;
        emit changed();
    }
    carryOutWaiting();
}

void ProjectTab::showSheet(const doc::Id& sheet) {
    // Before the view and the selection are read, as this can change both.
    if (sheet != m_canvas->sheet())
        m_canvas->leaveGesture();
    const proto::ViewPtr view = m_copy->view();
    const doc::Id shown = hasSheet(*view, sheet) ? sheet : view->sheets.front().id;
    m_canvas->show(view, shown, m_copy->selection());
    m_panel->show(view, shown);
    showPanels();
}

// ---- What waits

bool ProjectTab::isHeldUp(const Waiting& next) const {
    using Kind = Waiting::Kind;
    const Kind kind = next.kind;
    if (!next.awaited.isOver())
        return true;
    if (needsPicture(kind) && m_copy->isBehind())
        return true;
    // The client takes nothing then. The host may yet refuse to close. What a choice is about is
    // still as it is shown, and the host is not asked.
    if (m_client->state() == ProjectClient::State::Closing && kind != Kind::Choice)
        return true;
    // Whether there are nodes at all, the host has yet to say.
    return (kind == Kind::Order || kind == Kind::Choice) && !m_nodesOf.isEmpty() && !m_asked.paths;
}

void ProjectTab::inTurn(Waiting next) {
    using Kind = Waiting::Kind;
    if (m_waiting.empty() && !m_isCarryingOut && !isHeldUp(next))
        return next.act();
    // Others may change what it is about before its turn comes.
    if (next.kind == Kind::Edit || next.kind == Kind::Step)
        next.act = [this, seen = m_copy->seen(), act = std::move(next.act)] {
            m_copy->asSeen(seen, act);
        };
    m_waiting.push_back(std::move(next));
}

void ProjectTab::carryOutWaiting() {
    // What one of them does leads to here again, before it is done.
    if (m_isCarryingOut)
        return;
    m_isCarryingOut = true;
    while (!m_waiting.empty() && !isHeldUp(m_waiting.front())) {
        const Waiting next = std::move(m_waiting.front());
        m_waiting.pop_front();
        next.act();
    }
    m_isCarryingOut = false;
    if (!m_waiting.empty())
        return;
    // It does not ask as long as something waits.
    closeInTurn();
    showShape();
}

bool ProjectTab::dropWaiting(Waiting::Kind kind) {
    return std::erase_if(m_waiting, [kind](const Waiting& each) { return each.kind == kind; }) > 0;
}

void ProjectTab::giveUp(Waiting::Kind kind) {
    const auto first = std::ranges::find(m_waiting, kind, &Waiting::kind);
    if (first == m_waiting.end())
        return;
    m_hasLeftOut = false;
    // What was meant for what one of them was to select would take what is selected now instead.
    bool isForNothing = false;
    std::deque<Waiting> left(m_waiting.begin(), first);
    for (auto each = first; each != m_waiting.end(); ++each) {
        if (each->kind == kind) {
            isForNothing = isForNothing || each->selects;
            continue;
        }
        if (each->kind == Waiting::Kind::History ||
            (isForNothing && each->kind == Waiting::Kind::Selected))
            m_hasLeftOut = true;
        else
            left.push_back(std::move(*each));
    }
    m_waiting = std::move(left);
    sayRefused(tr("What was still waiting to be done was left out."));
}

bool ProjectTab::dropHistoryOfThis() {
    // Of the steps that wait behind it, those that would be there to undo, and to redo. A Redo
    // behind an Undo that is dropped would have brought back this one, so it goes with it.
    int made = 0;
    int undone = 0;
    int dropped = 0;
    return std::erase_if(m_waiting, [&](const Waiting& each) {
               if (isEdit(each.kind)) {
                   ++made;
                   undone = 0;
                   dropped = 0;
               }
               if (each.kind != Waiting::Kind::History)
                   return false;
               if (each.isRedo && dropped > 0) {
                   --dropped;
                   return true;
               }
               int& from = each.isRedo ? undone : made;
               int& to = each.isRedo ? made : undone;
               if (from == 0) {
                   dropped += each.isRedo ? 0 : 1;
                   return true;
               }
               --from;
               ++to;
               return false;
           }) > 0;
}

void ProjectTab::giveUpThis(const QString& why) {
    m_hasLeftOut = dropHistoryOfThis();
    sayRefused(why);
}

void ProjectTab::clickInTurn(const geom::Contour& piece, std::function<void()> act) {
    // Clicked once more because nothing seemed to happen. The first one does it.
    for (const Waiting& each : std::views::reverse(m_waiting)) {
        if (each.kind != Waiting::Kind::Click)
            break;
        if (each.piece && isSamePiece(*each.piece, piece))
            return;
    }
    Waiting next{Waiting::Kind::Click, std::move(act)};
    next.piece = piece;
    inTurn(std::move(next));
}

void ProjectTab::leaveOut() {
    // Undo would take back something else than the person meant. A click is only carried out if
    // the picture still has what was clicked, and the others do not depend on what was before.
    // A Paste of what may not come now. First, as its Copy can be among the others.
    const bool hadPaste =
        std::erase_if(m_waiting, [](const Waiting& each) { return !each.awaited.isOver(); }) > 0;
    const bool hadHistory = dropWaiting(Waiting::Kind::History);
    const bool hadSelected = dropWaiting(Waiting::Kind::Selected);
    m_hasLeftOut = dropWaiting(Waiting::Kind::Order) || hadSelected || hadHistory || hadPaste;
}

void ProjectTab::sayRefused(const QString& message) {
    emit said(m_hasLeftOut ? message + u' ' + tr("What was to follow was left out too.") : message);
}

// ---- What the panel asks for

bool ProjectTab::takesOrders() const {
    return isReady() || m_client->state() == ProjectClient::State::Closing;
}

bool ProjectTab::isWaiting() const {
    return m_copy->isBehind() || m_client->state() == ProjectClient::State::Closing;
}

void ProjectTab::edit(const PanelEdit& edit) {
    if (!takesOrders())
        return;
    if (edit.question.isEmpty())
        return send(edit);
    ask(edit.question, {edit.answer}, [this, edit](std::optional<qsizetype> answer) {
        if (!answer || !takesOrders())
            return;
        if (edit.isStillSo && !edit.isStillSo(*m_client->view()))
            emit said(tr("Another program changed this meanwhile.") + u' ' + edit.failed);
        else
            send(edit);
    });
}

void ProjectTab::send(const PanelEdit& edit) {
    m_canvas->leaveGesture();
    // Taken back or refused, the panel shows what the person did, and the host has something else.
    inTurn({Waiting::Kind::Edit, [this, edit] { carryOutEdit(edit); },
            [this] { showSheet(m_canvas->sheet()); }});
}

void ProjectTab::carryOutEdit(const PanelEdit& edit) {
    const auto reply =
        [this, edit](const ProjectClient::Outcome& outcome) {
            const auto* error = refusal(outcome);
            if (error) {
                sayRefused(
                    (error->code() == u"items_changed" || error->code() == u"revision_conflict"
                         ? tr("Another program changed this meanwhile.")
                         : error->message) +
                    u' ' + edit.failed);
                showSheet(m_canvas->sheet());
            } else if (!edit.showsSheet.isEmpty()) {
                // The view with it comes later than the reply.
                m_nextSheet = std::get<QJsonObject>(outcome)
                                  .value(text("value"))
                                  .toObject()
                                  .value(edit.showsSheet)
                                  .toString();
                showView();
            }
        };
    m_copy->run(edit.command, edit.args, reply, [controls = edit.controls] { return controls; });
}

// ---- What is done with the selection

bool ProjectTab::hasSelection() const {
    return isReady() && m_copy && !m_copy->selection()->isEmpty();
}

bool ProjectTab::canTakeSelected() const {
    return hasSelection() || (isReady() && !m_coming.expired());
}

const proto::ViewSheet* ProjectTab::shownSheet() const {
    return isReady() ? sheetInSight() : nullptr;
}

const proto::ViewSheet* ProjectTab::sheetInSight() const {
    if (!m_copy || !m_copy->view())
        return nullptr;
    const auto& sheets = m_copy->view()->sheets;
    const auto shown = std::ranges::find(sheets, m_canvas->sheet(), &proto::ViewSheet::id);
    return shown == sheets.end() ? nullptr : &*shown;
}

std::vector<doc::Id> ProjectTab::takeSelected() {
    // Also while the host is asked to close: what is ordered then waits for its answer.
    if (!takesOrders() || !m_copy || m_copy->selection()->isEmpty())
        return {};
    std::vector<doc::Id> ids = m_canvas->takeSelected();
    if (ids.empty())
        emit said(tr("What is selected is on another sheet, or on a hidden or locked layer."));
    return ids;
}

ProjectTab::Selection ProjectTab::selection() const {
    return {*m_copy->selection(), m_choice};
}

IdSet ProjectTab::stillThere(const IdSet& ids) const {
    IdSet there;
    for (const proto::ViewSheet& sheet : m_copy->view()->sheets)
        for (const proto::ViewLayer& layer : sheet.layers)
            for (const proto::DrawablePtr& each : layer.drawables)
                if (ids.contains(each->id))
                    there.insert(each->id);
    return there;
}

bool ProjectTab::isStill(const Selection& now, const Selection& before) const {
    if (now.choice != before.choice)
        return false;
    return now.ids == before.ids || stillThere(now.ids) == stillThere(before.ids);
}

std::shared_ptr<ProjectTab::Aim> ProjectTab::takeAim() {
    std::erase_if(m_aims, [](const auto& each) { return each.expired(); });
    auto aim = std::make_shared<Aim>(selection(), m_canvas->sheet());
    m_aims.push_back(aim);
    return aim;
}

ProjectTab::Chosen ProjectTab::chosenBy(const Aim& aim) const {
    Chosen chosen{{}, aim.what};
    const auto& sheets = m_copy->view()->sheets;
    const auto sheet = std::ranges::find(sheets, aim.sheet, &proto::ViewSheet::id);
    if (sheet == sheets.end())
        return chosen;
    for (const proto::ViewLayer& layer : sheet->layers)
        for (const proto::DrawablePtr& each : layer.drawables) {
            if (!aim.what.ids.contains(each->id))
                continue;
            if (layer.visible && !layer.locked)
                chosen.ids.push_back(each->id);
            else
                ++chosen.leftOut;
        }
    return chosen;
}

ProjectTab::Coming ProjectTab::coming() {
    Coming one = m_coming.lock();
    if (one)
        return one;
    // Whoever lets go of the last one can be in the middle of something, so that is told later.
    auto over = qScopeGuard([tab = QPointer(this)] {
        if (tab)
            QMetaObject::invokeMethod(tab, &ProjectTab::changed, Qt::QueuedConnection);
    });
    m_coming = one = std::make_shared<decltype(over)>(std::move(over));
    emit changed(); // now there is something to give orders about
    return one;
}

ProjectTab::Coming ProjectTab::comingOf(const PathTool& tool) {
    return tool.selects == PathTool::Selects::TheSame ? nullptr : coming();
}

void ProjectTab::aboutSelected(AboutSelected act, const PathTool* tool, Waiting::Kind kind) {
    // What the arrow keys did comes first.
    m_canvas->leaveGesture();
    if (!m_coming.expired()) {
        const auto aim = takeAim();
        return aboutAim(aim, std::move(act), tool ? comingOf(*tool) : nullptr);
    }
    if (takeSelected().empty())
        return;
    // Something else that is selected while this waits stays so.
    const Coming coming = tool ? comingOf(*tool) : nullptr;
    inTurn({.kind = kind,
            .act = [act = std::move(act), chosen = chosenBy(*takeAim()),
                    coming] { act(chosen, coming); },
            .selects = coming != nullptr});
}

void ProjectTab::aboutAim(std::shared_ptr<Aim> aim, AboutSelected act, Coming coming) {
    inTurn({Waiting::Kind::Selected,
            [this, aim = std::move(aim), act = std::move(act), coming = std::move(coming)] {
                const Chosen chosen = chosenBy(*aim);
                if (chosen.ids.empty())
                    return cameToNothing();
                act(chosen, coming);
            }});
}

void ProjectTab::removeSelected() {
    // The canvas only knows what is selected already, not that something is about to be. While
    // nodes are edited, Delete is about the chosen ones.
    if (isReady() && !m_nodePanel && !m_coming.expired())
        removeObjects();
    else
        m_canvas->removeSelected();
}

void ProjectTab::removeObjects() {
    aboutSelected([this](const Chosen& chosen, const Coming&) { m_copy->remove(chosen.ids); });
}

void ProjectTab::reorderSelected(const QString& to) {
    aboutSelected(
        [this, to](const Chosen& chosen, const Coming&) { m_copy->reorder(chosen.ids, to); });
}

void ProjectTab::moveSelectedTo(const doc::Id& layer, std::int64_t seen) {
    aboutSelected([this, layer, seen](const Chosen& chosen, const Coming&) {
        m_copy->moveToLayer(chosen.ids, layer, seen);
    });
}

std::int64_t ProjectTab::seen() const {
    return m_copy ? m_copy->seen() : 0;
}

void ProjectTab::moveSelectedUp() {
    moveSelectedBy(1);
}

void ProjectTab::moveSelectedDown() {
    moveSelectedBy(-1);
}

void ProjectTab::moveSelectedBy(int layers) {
    // Which layer that is depends on what waits.
    aboutSelected([this, layers, sheet = m_canvas->sheet()](
                      const Chosen& chosen, const Coming&) { moveBy(chosen.ids, layers, sheet); },
                  nullptr, Waiting::Kind::Step);
}

void ProjectTab::moveBy(const std::vector<doc::Id>& ids, int layers, const doc::Id& on) {
    const auto& sheets = m_copy->view()->sheets;
    const auto sheet = std::ranges::find(sheets, on, &proto::ViewSheet::id);
    if (sheet == sheets.end())
        return;
    const IdSet chosen(ids.begin(), ids.end());
    const std::vector<proto::ViewLayer>& all = sheet->layers;
    const auto holdsOne = [&](const proto::ViewLayer& layer) {
        return std::ranges::any_of(layer.drawables, [&](const proto::DrawablePtr& drawable) {
            return chosen.contains(drawable->id);
        });
    };
    // Something before it has deleted them.
    if (std::ranges::none_of(all, holdsOne))
        return;
    std::ptrdiff_t next = 0;
    if (layers > 0)
        next = all.rend() - std::find_if(all.rbegin(), all.rend(), holdsOne);
    else
        next = std::ranges::find_if(all, holdsOne) - all.begin() - 1;
    if (next < 0 || next >= std::ssize(all)) {
        emit said(layers > 0 ? tr("There is no layer above.") : tr("There is no layer below."));
        return;
    }
    const doc::Id layer = all[static_cast<std::size_t>(next)].id;
    m_copy->moveToLayer(ids, layer, seen());
}

// ---- Paths

void ProjectTab::usePathTool(const PathTool& tool) {
    const bool takesClicks = tool.clicks != PathTool::Clicks::None;
    // One that asks for numbers does nothing yet, so nothing is lost if its strip does not open.
    if ((tool.fields.empty() ? !takesOrders() : !isReady()) ||
        (!takesClicks && !tool.isAboutSheet && m_coming.expired() && takeSelected().empty()))
        return;
    m_canvas->leaveGesture();
    if (tool.fields.empty()) {
        runPathTool(tool, fixedArguments(tool));
        return;
    }
    useTool({});
    closePathPanel();
    m_pathPanel = new PathPanel(*m_client, tool);
    m_pathPanel->setObjectName(text("pathPanel"));
    m_below->insertWidget(0, m_pathPanel);
    m_pathPanel->show(); // now, so that it can have the keyboard
    connect(m_pathPanel, &PathPanel::placesFound, m_canvas, &Canvas::setPlaces);
    connect(m_pathPanel, &PathPanel::closed, this, [this] {
        closePathPanel();
        m_canvas->setFocus();
    });
    connect(m_pathPanel, &PathPanel::escaped, this, [this] {
        if (m_corners.kept())
            return letGoOfSide();
        closePathPanel();
        m_canvas->setFocus();
    });
    if (takesClicks) {
        connect(m_pathPanel, &PathPanel::argsChanged, m_canvas, &Canvas::pointAgain);
        m_pathPanel->setHint(cornerHint(tool, false));
        m_canvas->setPointing(true);
    }
    connect(m_pathPanel, &PathPanel::applied, this, [this, &tool](const QJsonObject& args) {
        closePathPanel();
        m_canvas->setFocus();
        runPathTool(tool, args);
    });
    m_pathObjects.clear();
    showPanels();
    m_pathPanel->setFocusToFirst();
}

void ProjectTab::runPathTool(const PathTool& tool, QJsonObject args) {
    const QString failed = QCoreApplication::translate("hobel::shell::PathTool", tool.failed);
    if (tool.isAboutSheet) {
        const auto shared = toolArguments(tool, args, {m_canvas->sheet()});
        const auto reply = [this, &tool, failed, aim = takeAim(),
                            coming = comingOf(tool)](const ProjectClient::Outcome& outcome) {
            if (const auto* error = refusal(outcome))
                return sayRefused(error->message + u' ' + failed);
            pathDone(tool, aim->what, std::get<QJsonObject>(outcome));
            showView(); // the one with the line may have come first
        };
        // It looks at the sheet as it is by then, so there is nothing to guard against.
        inTurn({Waiting::Kind::Edit, [this, command = text(tool.command), args = *shared, reply] {
                    m_copy->run(command, args, reply);
                }});
        return;
    }
    // Which of them cuts depends on their order, and what waits before this can change that. If it
    // is refused, another one would cut than the one that was meant.
    const bool hasCutters = args.contains(text("cutters"));
    const auto act = [this, &tool, failed, args, hasCutters](const Chosen& chosen,
                                                             const Coming& coming) {
        std::optional<QJsonObject> all = args;
        if (hasCutters)
            all = pathArguments(args, fromTheBack(chosen.ids));
        if (!all)
            return cameToNothing();
        // The strip of a tool that has one says before what is left out.
        const int leftOut = tool.fields.empty() ? chosen.leftOut : 0;
        m_copy->change(chosen.ids, text(tool.command), *all, failed,
                       [this, &tool, before = chosen.all, leftOut, coming](
                           const QJsonObject& result) { pathDone(tool, before, result, leftOut); });
    };
    aboutSelected(act, &tool, hasCutters ? Waiting::Kind::Order : Waiting::Kind::Edit);
}

std::vector<doc::Id> ProjectTab::fromTheBack(std::vector<doc::Id> ids) const {
    QHash<doc::Id, int> places;
    for (const proto::ViewSheet& sheet : m_copy->view()->sheets)
        for (const proto::ViewLayer& layer : sheet.layers)
            for (const proto::DrawablePtr& drawable : layer.drawables)
                places.insert(drawable->id, static_cast<int>(places.size()) + 1);
    // Those that are gone come first. The host refuses the whole then.
    std::ranges::stable_sort(ids, {}, [&](const doc::Id& id) { return places.value(id); });
    return ids;
}

void ProjectTab::pathDone(const PathTool& tool, const Selection& before, const QJsonObject& result,
                          int leftOut) {
    const QJsonObject value = result.value(text("value")).toObject();
    QString message = pathResult(tool, result);
    if (!changedAnything(result))
        message = pathNothing(tool, value);
    if (const QString left = pathLeft(value); !left.isEmpty())
        message += u' ' + left;
    if (const QString out = leftOutText(leftOut); !out.isEmpty())
        message += (message.isEmpty() ? QString() : text(" ")) + out;
    // That something was turned can be seen.
    if (!message.isEmpty())
        emit said(message);
    QJsonArray made = value.value(text("ids")).toArray();
    if (value.contains(text("id")))
        made.append(value.value(text("id")));
    Broken broken{result.value(text("revision")).toInteger(), before.ids, before, coming()};
    if (tool.selects == PathTool::Selects::WhatIsLeft && changedAnything(result)) {
        // By the result, as an Undo can have brought them back when the window shows it.
        for (const QJsonValue& id : result.value(text("deleted")).toArray())
            broken.ids.remove(id.toString());
        broken.isCutShort = result.value(text("truncated")).toBool();
        m_broken.push_back(std::move(broken));
        return;
    }
    // Nothing rather than a part of them, if there are too many for one result.
    if (tool.selects == PathTool::Selects::TheSame ||
        tool.selects == PathTool::Selects::WhatIsLeft || made.isEmpty() ||
        value.contains(text("ids_total")))
        return;
    if (tool.selects == PathTool::Selects::OnlyWhatIsNew)
        broken.ids.clear();
    for (const QJsonValue& id : made)
        broken.ids.insert(id.toString());
    m_broken.push_back(std::move(broken));
}

void ProjectTab::showBroken() {
    // What follows leads to showView() again.
    Broken broken = std::move(m_broken.front());
    m_broken.pop_front();
    // Some can be gone again in the same picture, by an Undo or another program.
    IdSet there = stillThere(broken.ids);
    // Only the picture right after it knows all that were deleted. In a later one some can be back.
    if (broken.isCutShort && m_client->view()->revision != broken.revision) {
        there.clear();
        leaveOut();
        sayRefused(tr("There are too many objects to select what is left of them."));
    }
    if (broken.known)
        there.unite(newSince(*broken.known));
    broken.ids = std::move(there);
    for (const auto& each : m_aims)
        if (const auto aim = each.lock(); aim && isStill(aim->what, broken.before))
            aim->what.ids = broken.ids;
    // What was made after it was ordered about these too.
    for (Broken& later : m_broken)
        if (isStill(later.before, broken.before))
            later.before.ids = broken.ids;
    // Unless something else was selected meanwhile.
    if (broken.ids != broken.before.ids && isStill(selection(), broken.before))
        m_canvas->selectOnly(broken.ids);
}

void ProjectTab::closePathPanel() {
    if (!m_pathPanel)
        return;
    // Later, as it may be the one that asks for it.
    m_pathPanel->hide();
    m_pathPanel->disconnect(this);
    m_pathPanel->deleteLater();
    m_pathPanel = nullptr;
    m_canvas->setPlaces({});
    m_canvas->setPointing(false);
    giveUp(Waiting::Kind::Click);
    m_corners = {}; // it keeps a view
}

void ProjectTab::showPanels() {
    showDrawing();
    if (m_checkPanel) {
        if (m_canvas->sheet() != m_checkedSheet)
            closeCheckPanel();
        else
            m_checkPanel->setShown(m_client->view()->revision);
    }
    showTransformer();
    showShape();
    showNodes();
    if (!m_pathPanel)
        return;
    // Only a change of these can change what it would do.
    const std::int64_t revision = m_client->view()->revision;
    std::vector<doc::Id> ids = m_pathPanel->tool().isAboutSheet
                                   ? std::vector<doc::Id>{m_canvas->sheet()}
                                   : m_canvas->selectedHere();
    const int leftOut =
        m_pathPanel->tool().isAboutSheet ? 0 : chosenBy({selection(), m_canvas->sheet()}).leftOut;
    if (ids == m_pathObjects && leftOut == m_pathLeftOut && revision == m_pathSeen)
        return;
    m_pathObjects = ids;
    m_pathLeftOut = leftOut;
    m_pathSeen = revision;
    m_pathPanel->take(std::move(ids), leftOut);
}

// ---- Single corners

bool ProjectTab::isAtCorners() const {
    return m_pathPanel && m_pathPanel->tool().clicks != PathTool::Clicks::None && takesOrders();
}

CornerPicker::Look ProjectTab::showCorner(std::optional<geom::Vec2> point,
                                          const NextClick* waited) {
    const PathTool& tool = m_pathPanel->tool();
    const bool wasHeld = m_corners.kept().has_value();
    m_corners.check(m_canvas->index(), m_copy->isBehind() || m_copy->isAhead());
    if (wasHeld && !m_corners.kept())
        emit said(tr("The side that was clicked first has changed. Click it again."));
    CornerPicker::Look look;
    if (point)
        look = m_corners.at(m_canvas->index(), *point, waited ? waited->reach : m_canvas->reach(),
                            tool, waited ? waited->args : m_pathPanel->args());
    m_canvas->setTakesClick(look.isPick());
    const auto first = m_corners.kept();
    m_canvas->setHolding(first.has_value());
    // What was clicked stays marked until it is done.
    if (m_copy->isBehind())
        return look;
    Canvas::Marks marks;
    if (first)
        marks.sides.push_back(*first);
    if (look.side)
        marks.sides.push_back(*look.side);
    marks.corner = look.corner;
    m_canvas->setMarks(std::move(marks));
    m_canvas->setPiece(look.cut);
    m_pathPanel->setHint(cornerHint(tool, first.has_value(), look));
    return look;
}

void ProjectTab::pickCorner(geom::Vec2 point) {
    if (!isAtCorners())
        return;
    const CornerPicker::Look look = showCorner(point);
    // Only what cuts waits. A side can be kept at once.
    if (!look.cut || !isWaiting())
        return carryOut(look, point);
    const NextClick next{.sheet = m_canvas->sheet(),
                         .point = point,
                         .reach = m_canvas->reach(),
                         .piece = *look.cut,
                         .first = m_corners.keptAt(),
                         .firstReach = m_corners.keptWithin(),
                         .args = m_pathPanel->args()};
    clickInTurn(*look.cut, [this, next] { pickNext(next); });
    m_corners.letGo();
    m_canvas->setHolding(false);
}

void ProjectTab::pickNext(const NextClick& next) {
    if (!isAtCorners() || next.sheet != m_canvas->sheet())
        return giveUpThis(tr("Another sheet is shown by now. The corner was left as it was."));
    // The first side of the next corner may have been clicked since.
    CornerPicker since = m_corners;
    if (next.first)
        m_corners.keep(m_canvas->index(), *next.first, next.firstReach);
    // The number may have been changed since, for the next corner.
    const CornerPicker::Look now = showCorner(next.point, &next);
    if (now.cut && isSamePiece(*now.cut, next.piece))
        carryOut(now, next.point);
    else
        giveUpThis(tr("What was clicked has changed meanwhile. The corner was left as it was."));
    since.expectChange();
    m_corners = std::move(since);
    m_canvas->pointAgain();
}

void ProjectTab::carryOut(const CornerPicker::Look& look, geom::Vec2 point) {
    using Kind = CornerPicker::Look::Kind;
    const PathTool& tool = m_pathPanel->tool();
    switch (look.kind) {
    case Kind::Nothing:
        return;
    case Kind::Side:
        m_corners.keep(m_canvas->index(), point, m_canvas->reach(),
                       m_copy->isBehind() || m_copy->isAhead());
        showCorner(point);
        return;
    case Kind::Same:
        emit said(tr("This is the same side."));
        return;
    case Kind::Locked:
    case Kind::Apart:
    case Kind::Open:
    case Kind::Crossed:
    case Kind::Left:
        emit said(cornerHint(tool, m_corners.kept().has_value(), look));
        return;
    case Kind::Corner:
        break;
    }
    if (!look.cut) { // there is no number to cut it with
        QString why;
        m_pathPanel->args(&why);
        return giveUpThis(why);
    }
    m_pathPanel->remember();
    // Before the picture changes, as the side goes with what it is a side of.
    m_corners.letGo();
    m_canvas->setHolding(false);
    m_copy->change({look.object}, text(tool.command), look.args,
                   QCoreApplication::translate("hobel::shell::PathTool", tool.failed),
                   [this, &tool, before = selection()](const QJsonObject& result) {
                       pathDone(tool, before, result);
                   });
}

void ProjectTab::letGoOfSide() {
    m_corners.letGo();
    m_canvas->pointAgain();
}

// ---- Drawing

Tool ProjectTab::tool() const {
    if (m_nodePanel)
        return {Tool::Kind::Nodes};
    if (m_transformPanel)
        return {Tool::Kind::Transform};
    if (m_shapePanel)
        return {Tool::Kind::Shape};
    if (m_canvas->isPicking())
        return {Tool::Kind::Cut};
    const Drawing* drawing = m_canvas->drawing();
    return drawing ? Tool{Tool::Kind::Draw, &drawing->tool()} : Tool{};
}

void ProjectTab::useTool(const Tool& tool) {
    takeTool(tool, false);
}

void ProjectTab::takeTool(const Tool& tool, bool isShapeGivenUp) {
    if (m_transformPanel && tool.kind == Tool::Kind::Transform)
        m_transformPanel->setFocusToFirst();
    if (m_shapePanel && tool.kind == Tool::Kind::Shape)
        goToNumbers();
    // The button of the text tool leaves the way that was chosen to place it.
    if (tool.hasButtonOf(this->tool()) || (tool != Tool{} && !isReady()))
        return;
    if (m_shapePanel) {
        // Words are kept even so, as they can be long.
        QStringList told;
        // About the others the strip has not heard since what became of them.
        const bool isOnlyShown = m_shapePanel->waiting().isEmpty();
        if (closeShapePanel(!isShapeGivenUp))
            told += tr("The changed text is kept for the text tool.");
        if (!m_typing.isEmpty())
            told += shapeWaits(isOnlyShown);
        if (!told.isEmpty())
            emit said(told.join(u' '));
    }
    leaveTool();
    if (tool != Tool{})
        closePathPanel();
    if (tool.kind == Tool::Kind::Cut) {
        beginToCut();
    } else if (tool.kind == Tool::Kind::Transform) {
        beginToTransform();
    } else if (tool.kind == Tool::Kind::Shape) {
        beginToChangeShape();
    } else if (tool.kind == Tool::Kind::Nodes) {
        beginToEditNodes();
    } else if (tool.kind == Tool::Kind::Draw) {
        m_drawPanel = new DrawPanel(*tool.draw);
        m_drawPanel->setObjectName(text("drawPanel"));
        m_below->insertWidget(0, m_drawPanel);
        connect(m_drawPanel, &DrawPanel::typed, m_canvas, &Canvas::typeNumber);
        connect(m_drawPanel, &DrawPanel::takenBack, m_canvas, &Canvas::takeBackNumber);
        connect(m_drawPanel, &DrawPanel::pointAsked, m_canvas, &Canvas::addPoint);
        connect(m_drawPanel, &DrawPanel::finishAsked, m_canvas, &Canvas::finishDrawing);
        connect(m_drawPanel, &DrawPanel::escaped, this, [this] {
            m_canvas->setFocus();
            m_canvas->escapeDrawing();
        });
        connect(m_drawPanel, &DrawPanel::closed, this, [this] { useTool({}); });
        connect(m_drawPanel, &DrawPanel::placeAsked, this, &ProjectTab::placeText);
        m_canvas->setDrawTool(tool.draw, rememberedNumbers(*tool.draw));
        if (LetteringBox* box = m_drawPanel->lettering()) {
            if (m_unsentText.trimmed().isEmpty() && !m_refusedTexts.isEmpty()) {
                m_unsentText = m_refusedTexts.takeFirst();
                emit said(tr("Here is the text that was refused before."));
            }
            box->showText(m_unsentText);
            const auto write = [this, box] { m_canvas->write(box->lettering()); };
            connect(box, &LetteringBox::changed, m_canvas, write);
            write();
        }
        bringBackUnplaced();
        m_drawPanel->show(); // now, so that it can have the keyboard
    }
    m_canvas->setFocus();
    if (m_drawPanel && m_drawPanel->lettering())
        m_drawPanel->lettering()->setFocusToText();
    if (m_transformPanel && !m_transformer.isEmpty())
        m_transformPanel->setFocusToFirst();
    emit changed();
}

void ProjectTab::placeText(bool isAlong) {
    // The other one begins with what was chosen here.
    const Drawing& drawing = *m_canvas->drawing();
    rememberNumbers(drawing.tool(), drawing.numbers());
    LetteringBox::remember(drawing.lettering());
    leaveTool();
    useTool({Tool::Kind::Draw, &textTool(isAlong)});
}

void ProjectTab::leaveTool() {
    if (m_drawPanel && m_drawPanel->lettering())
        m_unsentText = m_canvas->drawing()->lettering().text;
    m_canvas->setDrawTool(nullptr);
    m_canvas->setPicking(false);
    giveUp(Waiting::Kind::Click);
    m_scissors = {}; // it keeps a view
    // Later, as it may be the one that asks for it.
    if (m_cutPanel) {
        m_cutPanel->hide();
        m_cutPanel->deleteLater();
        m_cutPanel = nullptr;
    }
    if (m_nodePanel) {
        giveUp(Waiting::Kind::Order);
        dropWaiting(Waiting::Kind::Choice);
        m_nodeHand.reset();
        m_nodePanel->hide();
        m_nodePanel->disconnect(this);
        m_nodePanel->deleteLater();
        m_nodePanel = nullptr;
        m_asked = {};
        m_nodesOf.clear();
    }
    if (m_transformPanel) {
        m_transformPanel->hide();
        m_transformPanel->disconnect(this);
        m_transformPanel->deleteLater();
        m_transformPanel = nullptr;
        m_transformer = {};
        giveUp(Waiting::Kind::Order);
        m_canvas->setReference({});
        m_canvas->setBox({});
    }
    closeShapePanel(true);
    if (!m_drawPanel)
        return;
    m_drawPanel->hide();
    m_drawPanel->disconnect(this);
    m_drawPanel->disconnect(m_canvas);
    m_letterMaker->forget();
    m_askedLine = {}; // the next drawing does not know the answer
    m_drawPanel->deleteLater();
    m_drawPanel = nullptr;
}

const proto::ViewLayer* ProjectTab::activeLayer() const {
    // What is drawn while the host is asked to close waits for its answer.
    const proto::ViewSheet* sheet = takesOrders() ? sheetInSight() : nullptr;
    if (!sheet)
        return nullptr;
    const auto layer = std::ranges::find(sheet->layers, sheet->activeLayer, &proto::ViewLayer::id);
    return layer == sheet->layers.end() ? nullptr : &*layer;
}

QString ProjectTab::whyNotDrawn() const {
    const proto::ViewLayer* layer = activeLayer();
    if (!layer)
        return tr("There is no layer to draw on.");
    if (layer->locked)
        return tr("The layer %1 is locked. Unlock it or choose another one.").arg(layer->name);
    if (!layer->visible)
        return tr("The layer %1 is hidden. Show it or choose another one.").arg(layer->name);
    return {};
}

bool ProjectTab::isDrawing() const {
    return m_canvas->drawing() && m_canvas->drawing()->isBegun();
}

void ProjectTab::showDrawing() {
    if (m_wasDrawing != isDrawing()) {
        m_wasDrawing = !m_wasDrawing;
        emit changed();
    }
    if (!m_drawPanel || !m_canvas->drawing())
        return;
    const QString blocked = whyNotDrawn();
    m_canvas->setCanDraw(blocked.isEmpty());
    m_drawPanel->take(*m_canvas->drawing(), blocked);
    if (!m_drawPanel->lettering())
        return;
    askAboutLine();
    if (const auto wanted = m_canvas->drawing()->lettersWanted())
        m_letterMaker->request(*wanted);
    else if (!m_canvas->drawing()->hasText())
        m_letterMaker->forget();
}

void ProjectTab::askAboutLine() {
    const auto& line = m_canvas->drawing()->line();
    // One at a time, or a mouse on its way over many lines would ask about each while the host is
    // busy.
    if (!line || m_isAskingAboutLine || !m_client || !m_client->view())
        return;
    const AskedLine now{line->drawable->id, m_client->view()->revision};
    if (m_askedLine == now)
        return;
    m_askedLine = now;
    m_isAskingAboutLine = true;
    m_client->command(text("query.get"), {{text("object"), now.object}},
                      [this, object = now.object](const ProjectClient::Outcome& outcome) {
                          m_isAskingAboutLine = false;
                          const Drawing* drawing = m_canvas->drawing();
                          if (!drawing || !m_drawPanel)
                              return;
                          // One that is gone is no line any more, and the next view says so.
                          if (const auto* reply = std::get_if<QJsonObject>(&outcome)) {
                              const QJsonValue found =
                                  reply->value(text("value")).toObject().value(text("object"));
                              if (found.toObject().value(text("kind")) == text("group"))
                                  m_canvas->setGroup(object);
                              else if (drawing->group() == object)
                                  m_canvas->setGroup(std::nullopt);
                          }
                          showDrawing(); // it may be another line by now
                      });
}

bool ProjectTab::keepWords(const QString& words) {
    const Drawing* drawing = m_canvas->drawing();
    const bool isWriting = drawing && drawing->tool().isText();
    if (words.isEmpty())
        return true;
    if (isWriting ? drawing->hasText() : !m_unsentText.trimmed().isEmpty()) {
        m_refusedTexts.append(words);
        return false;
    }
    if (isWriting) {
        Lettering lettering = drawing->lettering();
        lettering.text = words;
        m_canvas->write(lettering);
    } else {
        m_unsentText = words;
    }
    return true;
}

// Not when the box is emptied by hand: that is how a text is thrown away.
void ProjectTab::bringBackRefused() {
    const Drawing* drawing = m_canvas->drawing();
    if (m_refusedTexts.isEmpty() || !drawing || !drawing->tool().isText() || drawing->hasText())
        return;
    keepWords(m_refusedTexts.takeFirst());
    emit said(tr("Here is the text that was refused before."));
}

void ProjectTab::bringBackUnplaced() {
    const Drawing* drawing = m_canvas->drawing();
    if (!drawing)
        return;
    const auto next = std::ranges::find(m_unplaced, &drawing->tool(),
                                        [](const Drawing& each) { return &each.tool(); });
    if (next == m_unplaced.end() || !m_canvas->bringBack(*next))
        return;
    m_unplaced.erase(next);
    emit said(tr("Here is a shape that may not have been drawn. Finish it, or press Escape."));
}

void ProjectTab::draw(const DrawCall& call, int number) {
    const proto::ViewLayer* layer = activeLayer();
    if (!layer) {
        m_canvas->drawn(number, std::nullopt);
        return;
    }
    const Drawing& drawing = *m_canvas->drawing();
    rememberNumbers(drawing.tool(), drawing.numbers());
    if (m_drawPanel && m_drawPanel->lettering()) {
        LetteringBox::remember(drawing.lettering());
        // For the next one.
        m_drawPanel->lettering()->setFocusToText();
    }
    QJsonObject args = call.args;
    args.insert(text("on"), layer->id);
    // What is selected by the time its turn comes, unless anyone selects something else.
    const auto aim = takeAim();
    // Another tool or another sheet may be there by then.
    const auto isNotDrawn = [this, number, words = args.value(text("text")).toString()] {
        const std::optional<Drawing> sent = m_canvas->sentDrawing(number);
        if (m_canvas->drawn(number, std::nullopt))
            return true;
        if (words.isEmpty() && m_client->state() == ProjectClient::State::Ended) {
            // Nobody has seen why, so it is not simply done again.
            if (sent)
                m_unplaced.push_back(*sent);
            else
                m_isMissing = true;
        }
        return keepWords(words);
    };
    const auto reply = [this, number, isNotDrawn, aim,
                        coming = coming()](const ProjectClient::Outcome& outcome) {
        m_unanswered.erase(number);
        if (const auto* error = refusal(outcome)) {
            const bool isThere = isNotDrawn();
            // Only the host knows that a line is in a group.
            const QString what =
                error->code() == u"not_a_path"
                    ? tr("This line is in a group. Ungroup it to write along the line.")
                    : refusalText(error->code(), error->message, error->data);
            const QString kept =
                isThere
                    ? QString()
                    : u' ' + tr("Its text is kept and comes back after the one that is there now.");
            sayRefused(what + u' ' + tr("Nothing was drawn.") + kept);
            return;
        }
        const QJsonObject& result = std::get<QJsonObject>(outcome);
        const std::int64_t revision = result.value(text("revision")).toInteger();
        m_canvas->drawn(number, revision);
        m_broken.push_back({revision,
                            {result.value(text("value")).toObject().value(text("id")).toString()},
                            aim->what,
                            coming});
        // The view with it comes later than the reply, or was here first.
        if (m_client->view())
            showView();
        bringBackRefused();
        bringBackUnplaced();
    };
    inTurn({Waiting::Kind::Edit,
            [this, number, command = call.command, args, reply, isNotDrawn] {
                m_unanswered.insert_or_assign(number, Unanswered{isNotDrawn});
                m_copy->run(command, args, reply);
            },
            isNotDrawn});
}

// ---- Cutting pieces off

void ProjectTab::beginToCut() {
    m_cutHint = plainLabel();
    m_cutHint->setObjectName(text("hint"));
    m_cutHint->setText(cutHint(Scissors::Cut::Kind::Nothing));
    auto* close = new QPushButton(tr("Close"));
    // A click leaves the keyboard over the picture.
    close->setFocusPolicy(Qt::TabFocus);
    connect(close, &QPushButton::clicked, this, [this] { useTool({}); });
    m_cutPanel = strip(m_cutHint, {close});
    m_cutPanel->setObjectName(text("cutPanel"));
    m_below->insertWidget(0, m_cutPanel);
    m_cutPanel->show();
    m_canvas->setPicking(true);
}

Scissors::Cut ProjectTab::cutAt(geom::Vec2 point, double reach) {
    return m_scissors.at(m_canvas->view(), m_canvas->index(), point, reach);
}

Scissors::Cut ProjectTab::showCut(geom::Vec2 point, double reach) {
    Scissors::Cut cut = cutAt(point, reach);
    m_cutHint->setText(cutHint(cut.kind));
    m_canvas->setPiece(cut.piece);
    return cut;
}

void ProjectTab::cut(geom::Vec2 point) {
    if (!m_cutPanel || !takesOrders())
        return;
    if (!isWaiting())
        return carryOut(showCut(point, m_canvas->reach()), point, m_canvas->reach());
    // What was clicked before stays marked, so this one is not.
    if (const Scissors::Cut cut = cutAt(point, m_canvas->reach()); cut.piece)
        clickInTurn(*cut.piece, [this, next = NextClick{.sheet = m_canvas->sheet(),
                                                        .point = point,
                                                        .reach = m_canvas->reach(),
                                                        .piece = *cut.piece}] { cutNext(next); });
    else if (isReady() || cut.kind != Scissors::Cut::Kind::Object)
        carryOut(cut, point, m_canvas->reach());
    else
        inTurn({Waiting::Kind::Edit,
                [this, cut, point, reach = m_canvas->reach()] { carryOut(cut, point, reach); }});
}

void ProjectTab::cutNext(const NextClick& next) {
    if (next.sheet != m_canvas->sheet())
        return giveUpThis(tr("Another sheet is shown by now. Nothing was cut."));
    const Scissors::Cut now = showCut(next.point, next.reach);
    if (now.piece && isSamePiece(*now.piece, next.piece))
        carryOut(now, next.point, next.reach);
    else
        giveUpThis(tr("What was clicked has changed meanwhile. Nothing was cut."));
}

void ProjectTab::carryOut(const Scissors::Cut& cut, geom::Vec2 point, double reach) {
    using Kind = Scissors::Cut::Kind;
    if (cut.kind == Kind::Object)
        return m_copy->remove({cut.objects.front()});
    if (cut.kind != Kind::Piece) {
        emit said(cut.kind == Kind::Nothing ? tr("There is no outline here.") : cutHint(cut.kind));
        return;
    }
    // The command looks for the outline once more, by the same rule. What is locked or hidden
    // decides about that too, so the layers count, next after what is cut.
    std::vector<doc::Id> counted = cut.objects;
    for (const proto::ViewLayer& layer : shownSheet()->layers)
        counted.insert(counted.begin() + 1, layer.id);
    m_copy->changeAt(counted, text("path.trim"),
                     {{text("sheet"), m_canvas->sheet()},
                      {text("at"), QJsonArray{point.x, point.y}},
                      {text("radius"), reach}},
                     tr("Nothing was cut."));
}

// ---- The numbers that a shape was drawn with

void ProjectTab::beginToChangeShape() {
    m_shapePanel = new ShapePanel;
    m_shapePanel->setObjectName(text("shapePanel"));
    m_shapePanel->setWaiting(std::exchange(m_typing, {}));
    m_below->insertWidget(0, m_shapePanel);
    m_shapePanel->show(); // now, so that it can have the keyboard
    connect(m_shapePanel, &ShapePanel::asked, this, &ProjectTab::changeShape);
    // Only these two say that the person is done with the shape that the strip shows.
    connect(m_shapePanel, &ShapePanel::escaped, this, [this] { takeTool({}, true); });
    connect(m_shapePanel, &ShapePanel::closed, this, [this] { takeTool({}, true); });
    connect(m_shapePanel, &ShapePanel::putOff, this, &ProjectTab::sayPutOff);
    m_goesToNumbers = true;
    showShape();
}

QString ProjectTab::shapeWaits(bool isSureToBeThere) const {
    const QString waits = tr("What you have typed about the shape is not applied yet. It is there "
                             "again when you select the shape with Change Shape.");
    // The view does not tell which of these it is.
    return isSureToBeThere ? waits
                           : waits + u' ' +
                                 tr("If it is deleted or of another kind now, use Undo or Redo "
                                    "first. If it is in a group, ungroup it first.");
}

void ProjectTab::sayPutOff(const doc::Id& shape) {
    if (m_canvas->selectedHere() == std::vector{shape}) {
        // The host refuses to tell the numbers of a shape that is gone, and the picture without it
        // may come later.
        if (!m_numbered.revision) {
            emit said(shapeWaits(false));
            return;
        }
        emit said(tr("What you had typed is about another kind of shape than this is now. It is "
                     "there again when Undo or Redo makes it the old one."));
        return;
    }
    const auto isShape = [&](const proto::DrawablePtr& each) { return each->id == shape; };
    const proto::ViewPtr view = m_client->view();
    bool isThere = !view;
    if (view)
        for (const proto::ViewSheet& sheet : view->sheets)
            for (const proto::ViewLayer& layer : sheet.layers)
                isThere = isThere || std::ranges::any_of(layer.drawables, isShape);
    emit said(shapeWaits(isThere));
}

void ProjectTab::showShape() {
    if (!m_shapePanel)
        return;
    const std::vector<doc::Id> ids = m_canvas->selectedHere();
    const auto showNone = [this](const QString& why) {
        m_numbered = {};
        // Or it would go on to a button.
        if (m_shapePanel->isAncestorOf(window()->focusWidget()))
            m_canvas->setFocus();
        m_shapePanel->take(std::nullopt, why);
    };
    if (ids.empty())
        return showNone(tr("Click a shape to change the numbers it was drawn with."));
    if (ids.size() > 1)
        return showNone(tr("Only one shape can be changed at a time."));
    const std::int64_t view = m_client->view()->revision;
    if (m_numbered.object == ids.front() && m_numbered.view == view)
        return;
    if (!m_copy->isBehind() && m_waiting.empty())
        return askForNumbers(ids.front());
    // Its numbers may not be the same after that. Those of another shape must not stay.
    if (m_shapePanel->shape() && m_shapePanel->shape()->id() != ids.front())
        showNone(tr("Something before this is still being worked out."));
}

void ProjectTab::askForNumbers(const doc::Id& object) {
    m_numbered = {object, m_client->view()->revision, {}};
    m_client->command(
        text("query.get"), {{text("object"), object}},
        [this, object, view = m_numbered.view](const ProjectClient::Outcome& outcome) {
            if (!m_shapePanel || m_numbered.object != object || m_numbered.view != view)
                return;
            QString why;
            std::optional<ShapeNumbers> numbers;
            if (const proto::RpcError* error = refusal(outcome)) {
                why = error->message;
            } else {
                const QJsonObject& reply = std::get<QJsonObject>(outcome);
                m_numbered.revision = reply.value(text("revision")).toInteger();
                numbers = ShapeNumbers::of(
                    reply.value(text("value")).toObject().value(text("object")).toObject(), why);
            }
            const bool hadKeyboard = m_shapePanel->isAncestorOf(window()->focusWidget());
            if (!numbers && hadKeyboard)
                m_canvas->setFocus();
            m_shapePanel->take(std::move(numbers), why);
            if (std::exchange(m_goesToNumbers, false) && m_shapePanel->shape())
                m_shapePanel->setFocusToFirst();
        });
}

void ProjectTab::goToNumbers() {
    m_goesToNumbers = !m_numbered.revision;
    if (!m_goesToNumbers && m_shapePanel->shape())
        m_shapePanel->setFocusToFirst();
}

void ProjectTab::changeShape() {
    if (!takesOrders())
        return;
    const auto call = m_shapePanel->call();
    if (!call)
        return;
    // What the arrow keys did comes first.
    const std::vector<doc::Id> ids = takeSelected();
    const doc::Id object = m_shapePanel->shape()->id();
    // The numbers are worked out from how it is turned and scaled, so that must be known.
    if (!isReady() || ids != std::vector{object} || m_numbered.object != object ||
        !m_numbered.revision || m_numbered.view != m_client->view()->revision ||
        m_copy->isBehind() || !m_waiting.empty())
        return emit said(tr("Something before this is still being worked out. Try it again."));
    QJsonObject args = call->args;
    args.insert(text("object"), object);
    QStringList words;
    if (m_shapePanel->isTextChanged())
        words += m_shapePanel->words();
    const auto lost = [this, words] {
        m_isShapeLost = true;
        m_lostWords += words;
    };
    m_shapePanel->follow(*call);
    m_copy->asSeen(*m_numbered.revision, [&] {
        m_copy->changeAt({object}, call->command, args, tr("Nothing was changed."), lost);
    });
}

// ---- Moving, turning and sizing by numbers

void ProjectTab::beginToTransform() {
    m_entered.reset();
    m_transformer = {};
    m_transformer.choose(TransformPanel::remembered());
    m_transformPanel = new TransformPanel(m_transformer);
    m_transformPanel->setObjectName(text("transformPanel"));
    m_below->insertWidget(0, m_transformPanel);
    m_transformPanel->show(); // now, so that it can have the keyboard
    connect(m_transformPanel, &TransformPanel::asked, this, &ProjectTab::transform);
    connect(m_transformPanel, &TransformPanel::pickAsked, this, &ProjectTab::pickReference);
    m_canvas->setProportional(m_transformPanel->isProportional());
    connect(m_transformPanel, &TransformPanel::proportionalChanged, m_canvas,
            &Canvas::setProportional);
    connect(m_transformPanel, &TransformPanel::anchorAsked, this, [this](Anchor anchor) {
        m_entered.reset();
        m_transformer.choose(anchor);
        pickReference(false);
    });
    connect(m_transformPanel, &TransformPanel::escaped, this,
            [this] { m_canvas->isPicking() ? pickReference(false) : useTool({}); });
    connect(m_transformPanel, &TransformPanel::closed, this, [this] { useTool({}); });
    showTransformer();
}

void ProjectTab::showTransformer() {
    if (!m_transformPanel)
        return;
    const std::vector<doc::Id> ids = m_canvas->selectedHere();
    std::vector<SheetIndex::Object> objects =
        m_canvas->index().objects(IdSet(ids.begin(), ids.end()));
    bool areOthers = false;
    const auto by = std::exchange(m_followed, std::nullopt);
    std::erase_if(m_waitedAbout, [](const auto& each) { return each.expired(); });
    for (const auto& each : m_waitedAbout)
        if (const auto about = each.lock())
            by ? about->follow(objects, *by) : void(about->take(objects));
    if (by)
        m_transformer.follow(std::move(objects), *by);
    else
        areOthers = m_transformer.take(std::move(objects));
    if (areOthers)
        giveUp(Waiting::Kind::Order);
    // Or it would go on to a list or a button, and change that.
    if (m_transformer.isEmpty() && m_transformPanel->isAncestorOf(window()->focusWidget()))
        m_canvas->setFocus();
    m_canvas->setReference(m_transformer.point());
    m_canvas->setBox(m_transformer.isEmpty() ? std::nullopt : std::optional(m_transformer.box()));
    m_transformPanel->refresh(areOthers);
    // What a handle does goes on.
    if (m_canvas->pull() || m_canvas->pulledPoint())
        m_transformPanel->follow(m_canvas->pull(), m_canvas->pulledPoint());
    if (m_transformer.isEmpty() && m_canvas->isPicking())
        pickReference(false);
}

void ProjectTab::pickReference(bool isPicking) {
    m_canvas->setPicking(isPicking, true);
    m_canvas->setReference(m_transformer.point());
    m_transformPanel->setPicking(isPicking);
    m_transformPanel->refresh(false);
}

void ProjectTab::transform(const TransformOrder& order) {
    // What the arrow keys did comes first.
    if (takeSelected().empty())
        return;
    // About the point that is shown now, also if the person chooses another one before its turn.
    std::shared_ptr<Transformer> about = m_entered.lock();
    if (!about) {
        about = std::make_shared<Transformer>(m_transformer);
        m_entered = about;
        m_waitedAbout.push_back(about);
    }
    const Coming copies = order.kind == TransformOrder::Kind::CopyBy ? coming() : nullptr;
    inTurn({.kind = Waiting::Kind::Order,
            .act = [this, order, about, copies] { carryOut(order, *about); },
            .selects = copies != nullptr});
}

void ProjectTab::carryOut(const TransformOrder& order, const Transformer& about) {
    // Without ending what the person is doing by now. That is about the picture after this.
    const std::vector<doc::Id> ids = m_canvas->selectedHere();
    if (about.isTooFar(order)) {
        leaveOut();
        sayRefused(TransformPanel::whyTooFar());
        return;
    }
    const auto call = about.call(order);
    if (ids.empty() || !call)
        return cameToNothing();
    if (call->by)
        return m_copy->move(ids, *call->by);
    if (order.kind == TransformOrder::Kind::CopyBy)
        return copyBy(ids, *call, {order.x.value_or(0.0), order.y.value_or(0.0)});
    const PathTool& tool = transformTool(call->command);
    m_copy->change(ids, call->command, call->args, whyNot(tool), whenDone(tool));
}

std::function<void(const QJsonObject& result)> ProjectTab::whenDone(const PathTool& tool) {
    return [this, &tool, before = selection()](const QJsonObject& result) {
        pathDone(tool, before, result);
    };
}

void ProjectTab::copyBy(const std::vector<doc::Id>& ids, const Transformer::Call& call,
                        geom::Vec2 by) {
    m_copy->change(ids, call.command, call.args, tr("Nothing was copied."),
                   [this, by, from = selection(), coming = coming()](const QJsonObject& result) {
                       // What was undone cannot come back after this.
                       std::erase_if(m_copied, [](const Copied& each) {
                           return each.state == Copied::State::Expected;
                       });
                       Copied copied{from, {}, by, coming};
                       const QJsonObject value = result.value(text("value")).toObject();
                       // Too many for one result.
                       if (value.contains(text("ids_total"))) {
                           emit said(tr("There are too many copies to select them. What was copied "
                                        "is still selected."));
                           return;
                       }
                       for (const QJsonValue& id : value.value(text("ids")).toArray())
                           copied.made.insert(id.toString());
                       if (!copied.made.isEmpty())
                           m_copied.push_back(std::move(copied));
                   });
}

bool ProjectTab::followCopies() {
    if (!isReady())
        return false;
    // Among several steps that came at once, something else than an Undo can have taken the copies.
    // Then the original is not what the person was working on, and the next Delete would take it.
    const std::int64_t revision = m_copy->view()->revision;
    const std::int64_t steps = revision - std::exchange(m_followedTo, revision);
    std::set<std::int64_t> undone;
    std::int64_t choiceAtUndo = 0;
    std::erase_if(m_undos, [&](const Undone& each) {
        if (each.revision > revision)
            return false;
        undone.insert(each.revision);
        choiceAtUndo = std::max(choiceAtUndo, each.choice);
        return true;
    });
    const auto undos = std::int64_t(undone.size());
    const bool wasUndone = undos > 0 && undos == steps;
    if (m_copied.empty())
        return false;
    // One of each stands for all of them.
    IdSet looked;
    for (const Copied& each : m_copied)
        looked.insert(*each.made.begin());
    IdSet there;
    for (const proto::ViewSheet& sheet : m_copy->view()->sheets)
        for (const proto::ViewLayer& layer : sheet.layers)
            for (const proto::DrawablePtr& object : layer.drawables)
                if (looked.contains(object->id))
                    there.insert(object->id);
    // What is selected goes along with them, and what the orders that wait are about.
    const IdSet before = *m_copy->selection();
    IdSet now = before;
    geom::Vec2 by;
    const auto follow = [&](const auto& isMeant, const IdSet& to, geom::Vec2 way) {
        for (const auto& each : m_aims)
            if (const auto aim = each.lock(); aim && isMeant(aim->what))
                aim->what.ids = to;
        // And what was made after them, but is not in the picture yet.
        for (Broken& each : m_broken)
            if (isMeant(each.before))
                each.before.ids = to;
        if (!isMeant({now, m_choice}))
            return false;
        now = to;
        by = by + way;
        return true;
    };
    // Several steps may have come at once.
    for (Copied& each : m_copied | std::views::reverse) {
        if (each.state != Copied::State::There || there.contains(*each.made.begin()))
            continue;
        // What is deleted must not lead to the original, or the next Delete takes that too.
        each.state = wasUndone ? Copied::State::Expected : Copied::State::Deleted;
        if (!wasUndone)
            continue;
        // The copies may have been chosen by hand since, but not after the Undo.
        const auto isMeant = [&](const Selection& what) {
            return what.ids == each.made && what.choice <= choiceAtUndo;
        };
        // A Redo leads from there to the copies again.
        if (follow(isMeant, each.from.ids, geom::Vec2{} - each.by))
            each.from.choice = m_choice;
    }
    for (Copied& each : m_copied) {
        if (each.state == Copied::State::There || !there.contains(*each.made.begin()))
            continue;
        const bool isBack =
            std::exchange(each.state, Copied::State::There) == Copied::State::Deleted;
        each.coming.reset();
        if (!isBack)
            follow([&](const Selection& what) { return what == each.from; }, each.made, each.by);
    }
    if (now == before)
        return false;
    m_followed = by;
    m_copy->select({now.begin(), now.end()});
    m_followed.reset();
    return true;
}

void ProjectTab::cameToNothing() {
    // It may have become so by what was done before it. No need to say so, but for an Undo.
    m_hasLeftOut = dropHistoryOfThis();
    if (m_hasLeftOut)
        sayRefused(tr("Nothing was changed."));
}

// ---- Nodes

void ProjectTab::beginToEditNodes() {
    m_asked = {};
    WorkingCopy* copy = m_copy.get();
    m_nodeHand = std::make_unique<NodeHand>(
        *m_canvas,
        [this](std::function<void()> what) { inTurn({Waiting::Kind::Order, std::move(what)}); },
        [this](std::function<void()> what) { inTurn({Waiting::Kind::Choice, std::move(what)}); },
        // While the project is about to close, the nodes are where they are seen until something
        // is done with them.
        [this] { return m_copy->isBehind() || (isWaiting() && !m_waiting.empty()); });
    m_nodePanel = new NodePanel;
    m_nodePanel->setObjectName(text("nodePanel"));
    m_below->insertWidget(0, m_nodePanel);
    m_nodePanel->show();
    NodeHand* hand = m_nodeHand.get();
    connect(hand, &NodeHand::began, copy, &WorkingCopy::begin);
    connect(hand, &NodeHand::ended, copy, &WorkingCopy::end);
    connect(hand, &NodeHand::changed, this, &ProjectTab::showNodePanel);
    connect(hand, &NodeHand::edited, this, [this](const NodeEdits& edits) {
        const auto act = [this, edits] {
            m_copy->reshape(edits, tr("The nodes were not changed."));
        };
        if (isReady())
            return act();
        // Begun before the project was to be closed. What is begun later waits by itself.
        inTurn({Waiting::Kind::Edit, act, [this] { showNodes(); }});
    });
    connect(hand, &NodeHand::cutAsked, copy,
            [copy](const NodeEdits& cuts) { copy->reshape(cuts, tr("Nothing was cut.")); });
    connect(hand, &NodeHand::left, this, [this] { useTool({}); });
    connect(hand, &NodeHand::cameToNothing, this, &ProjectTab::cameToNothing);
    connect(hand, &NodeHand::hasGone, this, [this] {
        giveUpThis(tr("What was dragged has changed meanwhile. It was left as it was."));
    });
    connect(hand, &NodeHand::notMoved, m_nodePanel, &NodePanel::takeBack);
    connect(m_nodePanel, &NodePanel::asked, hand, &NodeHand::act);
    connect(m_nodePanel, &NodePanel::moveAsked, hand, &NodeHand::moveTo);
    connect(m_nodePanel, &NodePanel::cutAsked, hand, &NodeHand::cut);
    connect(m_nodePanel, &NodePanel::escaped, this, [this] {
        m_canvas->setFocus();
        showNodePanel();
    });
    connect(m_nodePanel, &NodePanel::keyboardLeft, m_canvas, qOverload<>(&QWidget::setFocus));
    connect(m_nodePanel, &NodePanel::closed, this, [this] { useTool({}); });
    showNodes();
}

void ProjectTab::showNodes() {
    if (!m_nodePanel)
        return;
    const std::vector<doc::Id> ids = m_canvas->selectedHere();
    const IdSet all(ids.begin(), ids.end());
    std::vector<proto::DrawablePtr> objects;
    IdSet nodesOf;
    m_noNodes.clear();
    if (all.isEmpty()) {
        m_noNodes = tr("Click the outline that is to be changed.");
    } else if (ids.size() > NodeEditors::kMost) {
        m_noNodes = tr("The nodes of at most %1 objects can be changed at once. Select fewer, or "
                       "click the one that is to be changed.")
                        .arg(NodeEditors::kMost);
    } else {
        // Of those that stay when others are gone it is known.
        if (!m_asked.objects.contains(all))
            askWhichArePaths(all);
        if (m_asked.paths)
            for (const SheetIndex::Object& object : m_canvas->index().objects(all & *m_asked.paths))
                objects.push_back(object.drawable);
        if (!m_asked.paths || !objects.empty())
            nodesOf = all;
        else if (all.size() == 1)
            m_noNodes = tr("This is a group. Ungroup it to change the nodes of what is in it.");
        else
            m_noNodes =
                tr("These are groups. Ungroup them to change the nodes of what is in them.");
    }
    changeNodesOf(nodesOf);
    m_nodeHand->take(objects);
    showNodePanel();
}

void ProjectTab::changeNodesOf(const IdSet& objects) {
    const IdSet before = std::exchange(m_nodesOf, objects);
    // Some of them can be gone because they have no nodes left. What waits is for the others then.
    if (before == objects || (!objects.isEmpty() && before.contains(objects) &&
                              m_canvas->index().objects(before - objects).empty()))
        return;
    // What waits is about the nodes of those before.
    giveUp(Waiting::Kind::Order);
    dropWaiting(Waiting::Kind::Choice);
}

void ProjectTab::showNodePanel() {
    if (m_nodePanel)
        m_nodePanel->refresh(m_nodeHand->nodes(), m_noNodes);
}

void ProjectTab::askWhichArePaths(const IdSet& objects) {
    m_asked = {objects, std::nullopt};
    const auto sent = m_client->command(
        text("query.list"),
        {{text("objects"), QStringList(objects.begin(), objects.end()).join(u' ')}},
        [this, objects](const ProjectClient::Outcome& outcome) {
            if (m_asked.objects != objects)
                return;
            if (refusal(outcome)) {
                // One is gone, for example. If the picture shows that already, it is asked
                // about the others, and else once it does.
                m_asked = {};
                changeNodesOf({});
                const std::vector<doc::Id> ids = m_canvas->selectedHere();
                if (IdSet(ids.begin(), ids.end()) != objects)
                    showNodes();
            } else {
                IdSet paths;
                const QJsonObject value =
                    std::get<QJsonObject>(outcome).value(text("value")).toObject();
                for (const QJsonValue& each : value.value(text("objects")).toArray())
                    if (each[text("kind")] != text("group"))
                        paths.insert(each[text("id")].toString());
                m_asked.paths = std::move(paths);
                showNodes();
            }
            // What was done to its nodes meanwhile.
            carryOutWaiting();
        });
    // No answer comes then, and nothing may wait for one.
    if (sent == 0)
        m_asked = {};
}

void ProjectTab::checkSheet() {
    // First, as the view may go with it.
    m_canvas->leaveGesture();
    const proto::ViewSheet* sheet = shownSheet();
    if (!sheet)
        return;
    m_checkedSheet = sheet->id;
    if (!m_checkPanel) {
        m_checkPanel = new CheckPanel(*m_client);
        m_checkPanel->setObjectName(text("checkPanel"));
        m_below->addWidget(m_checkPanel);
        m_checkPanel->show();
        connect(m_checkPanel, &CheckPanel::checkAsked, this, &ProjectTab::checkSheet);
        connect(m_checkPanel, &CheckPanel::zoomAsked, m_canvas, &Canvas::lookCloser);
        connect(m_checkPanel, &CheckPanel::closed, this, [this] {
            closeCheckPanel();
            m_canvas->setFocus();
        });
        connect(m_checkPanel, &CheckPanel::chosen, this,
                [this](const IdSet& objects, const std::vector<geom::Vec2>& places) {
                    ++m_choice;
                    m_canvas->selectOnly(objects);
                    m_canvas->setPlaces(places);
                    if (!places.empty())
                        m_canvas->show(places.front());
                });
    }
    m_canvas->setPlaces({});
    m_checkPanel->check(m_checkedSheet);
    m_checkPanel->setShown(m_client->view()->revision);
}

void ProjectTab::closeCheckPanel() {
    if (!m_checkPanel)
        return;
    m_checkPanel->hide();
    m_checkPanel->disconnect(this);
    m_checkPanel->deleteLater();
    m_checkPanel = nullptr;
    m_canvas->setPlaces({});
}

// ---- Importing

void ProjectTab::importFile() {
    if (!isReady())
        return;
    m_canvas->leaveGesture();
    const QString folder = text("import/folder");
    auto* dialog = new QFileDialog(this, tr("Import"), QSettings().value(folder).toString());
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setFileMode(QFileDialog::ExistingFile);
    dialog->setNameFilters({tr("Drawings (*.svg *.dxf *.dwg *.pdf *.ai *.eps *.ps *.cdr *.wmf)"),
                            tr("All files (*)")});
    connect(dialog, &QFileDialog::fileSelected, this, [this, folder](const QString& path) {
        QSettings().setValue(folder, QFileInfo(path).absolutePath());
        askImport(path);
    });
    dialog->open();
}

void ProjectTab::askImport(const QString& path) {
    if (doc::isMistakable(path)) {
        tell(tr("%1 could not be imported.").arg(QFileInfo(path).fileName()), notToBeTold());
        return;
    }
    // It goes on by itself, and what waits would come after what is imported.
    inTurn({Waiting::Kind::File, [this, path] { openImport(path); }});
}

void ProjectTab::openImport(const QString& path) {
    const proto::ViewSheet* sheet = shownSheet();
    if (!sheet)
        return;
    delete m_importing;
    m_importing = new ImportDialog(*m_client, path, sheet->id, sheet->size, this);
    m_importing->setAttribute(Qt::WA_DeleteOnClose);
    connect(m_importing, &ImportDialog::imported, this,
            [this](const QJsonObject& result, const proto::ViewPtr& before) {
                const QJsonObject value = result.value(text("value")).toObject();
                Imported imported;
                imported.revision = result.value(text("revision")).toInteger();
                m_copy->wasRun(imported.revision);
                imported.total = value.value(text("total")).toInteger();
                imported.before = before;
                for (const QJsonValue& id : value.value(text("ids")).toArray())
                    imported.ids.insert(id.toString());
                for (const char* corner : {"min", "max"})
                    if (const QJsonArray at = value.value(text(corner)).toArray(); at.size() == 2)
                        imported.bounds.include(geom::Vec2{at[0].toDouble(), at[1].toDouble()});
                m_imported = std::move(imported);
                emit said(
                    tr("%n object(s) imported.", nullptr, static_cast<int>(m_imported->total)));
                // The view with them comes later than the reply, or was here first.
                if (m_client->view())
                    showView();
            });
    m_importing->open();
}

IdSet ProjectTab::newSince(const proto::View& before) const {
    IdSet known;
    for (const proto::ViewSheet& sheet : before.sheets)
        for (const proto::ViewLayer& layer : sheet.layers)
            for (const proto::DrawablePtr& drawable : layer.drawables)
                known.insert(drawable->id);
    IdSet ids;
    if (const proto::ViewSheet* sheet = shownSheet())
        for (const proto::ViewLayer& layer : sheet->layers)
            for (const proto::DrawablePtr& drawable : layer.drawables)
                if (!known.contains(drawable->id))
                    ids.insert(drawable->id);
    return ids;
}

void ProjectTab::showImported() {
    // What follows leads to showView() again.
    Imported done = *std::exchange(m_imported, std::nullopt);
    if (std::cmp_greater(done.total, done.ids.size()))
        done.ids.unite(newSince(*done.before));
    m_canvas->selectOnly(done.ids);
    m_canvas->reveal(done.bounds);
    m_canvas->setFocus();
}

// ---- Exporting

void ProjectTab::exportSheet() {
    m_canvas->leaveGesture(); // first, as the view may go with it
    const proto::ViewSheet* sheet = shownSheet();
    if (!isReady() || !sheet)
        return;
    askExport({tr("Export Sheet"), {{text("sheet"), sheet->id}}}, nameToExport());
}

void ProjectTab::exportSelected() {
    m_canvas->leaveGesture(); // first, as the view may go with it
    const proto::ViewSheet* sheet = shownSheet();
    if (!isReady() || !sheet || !hasSelection())
        return;
    // What is hidden or locked too, as nothing happens to it. And now, not once the name is
    // chosen: others can change what is selected meanwhile.
    const Taken taken = takenBy({selection(), sheet->id});
    if (taken.ids.empty()) {
        emit said(tr("What is selected is on another sheet."));
        return;
    }
    askExport(
        {tr("Export Selected"), {{text("sheet"), sheet->id}, {text("objects"), taken.objects}}},
        nameToExport());
}

ProjectTab::Taken ProjectTab::takenBy(const Aim& aim) const {
    Taken taken;
    QStringList ids;
    bool isAll = true;
    for (const proto::ViewSheet& sheet : m_copy->view()->sheets) {
        if (sheet.id != aim.sheet)
            continue;
        for (const proto::ViewLayer& layer : sheet.layers)
            for (const proto::DrawablePtr& drawable : layer.drawables) {
                if (!aim.what.ids.contains(drawable->id)) {
                    isAll = false;
                    continue;
                }
                ids << drawable->id;
                taken.ids.push_back(drawable->id);
                if (layer.locked)
                    taken.locked = layer.name;
            }
    }
    // Naming each of very many would not fit into one message.
    taken.objects = isAll ? text("sheet=") + aim.sheet : ids.join(u' ');
    return taken;
}

QString ProjectTab::nameToExport() const {
    QString name = nameOfFile();
    if (m_client->view()->sheets.size() > 1)
        name += text(" - ") + shownSheet()->name;
    // What some system does not take in the name of a file.
    static const QRegularExpression kNotInNames(text("[\\x00-\\x1f/\\\\:*?\"<>|]"));
    return name.replace(kNotInNames, text("_"));
}

void ProjectTab::askExport(Export wanted, const QString& name) {
    // Who has to choose a name first is not closing yet.
    if (m_closeWaits)
        stayOpen();
    const QString kFolder = text("export/folder");
    const QString kFormat = text("export/format");
    const QString svg = tr("SVG drawings (*.svg)");
    const QString dxf = tr("DXF drawings (*.dxf)");
    auto* dialog = new QFileDialog(this, wanted.what, QSettings().value(kFolder).toString());
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setAcceptMode(QFileDialog::AcceptSave);
    dialog->setNameFilters({svg, dxf});
    // The host knows for certain whether there is a file, and then this window asks.
    dialog->setOption(QFileDialog::DontConfirmOverwrite);
    if (QSettings().value(kFormat).toString() == u"dxf")
        dialog->selectNameFilter(dxf);
    dialog->selectFile(name);
    connect(dialog, &QFileDialog::accepted, this, [=, this, wanted = std::move(wanted)] {
        if (dialog->selectedFiles().isEmpty())
            return;
        QString path = dialog->selectedFiles().constFirst();
        const auto endsWith = [&](const char* format) {
            return path.endsWith(u'.' + text(format), Qt::CaseInsensitive);
        };
        // The name decides, and the list only for one that does not say it.
        if (!endsWith("svg") && !endsWith("dxf"))
            path += dialog->selectedNameFilter() == dxf ? text(".dxf") : text(".svg");
        if (doc::isMistakable(path)) {
            tell(tr("%1 was not exported.").arg(QFileInfo(path).fileName()), notToBeTold());
            return;
        }
        QSettings().setValue(kFolder, QFileInfo(path).absolutePath());
        QSettings().setValue(kFormat, endsWith("dxf") ? text("dxf") : text("svg"));
        exportTo(path, false, wanted);
    });
    dialog->open();
}

void ProjectTab::exportTo(const QString& path, bool overwrite, const Export& wanted) {
    QJsonObject args = wanted.args;
    args.insert(text("file"), path);
    args.insert(text("overwrite"), overwrite);
    const QString name = QFileInfo(path).fileName();
    // While its name was being chosen.
    if (m_client->state() == ProjectClient::State::Ended) {
        emit said(tr("%1 was not exported.").arg(name));
        return;
    }
    emit said(tr("Exporting %1...").arg(name));
    m_exporting << name;
    const auto reply = [=, this](const ProjectClient::Outcome& outcome) {
        const auto* error = std::get_if<proto::RpcError>(&outcome);
        // What is asked about is not given up yet, and the host can end before the answer.
        const bool isAsked = error && error->code() == u"already_exists";
        if (!isAsked)
            m_exporting.removeOne(name);
        if (error)
            stayOpen(*error);
        if (!error) {
            exported(path, std::get<QJsonObject>(outcome).value(text("value")).toObject());
        } else if (isAsked) {
            ask(tr("There is a file named %1 already.").arg(name),
                {tr("Choose Another Name..."), tr("Overwrite")},
                [=, this](std::optional<qsizetype> answer) {
                    m_exporting.removeOne(name);
                    if (answer == 0)
                        askExport(wanted, QFileInfo(path).completeBaseName());
                    else if (answer)
                        exportTo(path, true, wanted);
                });
        } else {
            tell(tr("%1 was not exported.").arg(name), *error);
        }
    };
    inTurn({Waiting::Kind::File,
            [this, args, reply] { m_client->command(text("project.export"), args, reply); }});
}

void ProjectTab::exported(const QString& path, const QJsonObject& value) {
    const QString done = tr("%n object(s) exported to %1.", nullptr,
                            static_cast<int>(value.value(text("total")).toInteger()))
                             .arg(QFileInfo(path).fileName());
    emit said(done);
    tellMore(done, tr("Not exactly as in the project:"), value);
}

void ProjectTab::tellMore(const QString& done, const QString& about, const QJsonObject& value) {
    const QJsonArray notes = value.value(text("notes")).toArray();
    if (notes.isEmpty())
        return;
    // Or the box goes away unread.
    if (isWaitedFor())
        stayOpen();
    // A box with more would be higher than the screen.
    constexpr qsizetype kMostLines = 12;
    QStringList lines;
    for (qsizetype i = 0; i < std::min(notes.size(), kMostLines); ++i)
        lines << notes[i][text("message")].toString();
    if (const qint64 more = value.value(text("notes_total")).toInteger() - lines.size(); more > 0)
        lines << tr("And %1 more.").arg(more);
    auto* box =
        new QMessageBox(QMessageBox::Information, tr("HobelCAM"), {}, QMessageBox::Ok, this);
    box->setAttribute(Qt::WA_DeleteOnClose);
    // The names of kinds of objects in it come from a file.
    box->setTextFormat(Qt::PlainText);
    box->setText(done + text("\n\n") + about + u'\n' + lines.join(u'\n'));
    box->open();
}

// ---- The clipboard

// A drawing goes between the window and the host in a file, as it can be larger than a message.
// It is in a folder that nobody else can read, and is gone as soon as it was read.

void ProjectTab::copySelected(Clipboard& clipboard) {
    takeTo(clipboard, false);
}

void ProjectTab::cutSelected(Clipboard& clipboard) {
    takeTo(clipboard, true);
}

void ProjectTab::takeTo(Clipboard& clipboard, bool isCut) {
    m_canvas->leaveGesture(); // first, as the view may go with it
    if (!shownSheet() || !canTakeSelected())
        return;
    const bool isLater = !m_coming.expired();
    const auto aim = takeAim();
    if (!isLater && takenBy(*aim).ids.empty()) {
        emit said(tr("What is selected is on another sheet."));
        return;
    }
    const QString failed = isCut ? tr("Nothing was cut.") : tr("Nothing was copied.");
    const auto folder = std::make_shared<QTemporaryDir>();
    if (!folder->isValid()) {
        emit said(folder->errorString() + u' ' + failed);
        return;
    }
    const QString file = folder->filePath(text("drawing.svg"));
    // Gives what went wrong. The clipboard keeps what it has until then.
    const auto put = [folder, coming = clipboard.coming(),
                      to = &clipboard](const QString& written) -> std::optional<QString> {
        QFile drawing(written);
        if (!drawing.open(QIODevice::ReadOnly))
            return drawing.errorString();
        to->put(drawing.readAll(), coming);
        drawing.remove();
        return std::nullopt;
    };
    const auto done = [this, isCut, file, put](const QJsonObject& result) {
        if (const auto problem = put(file)) {
            leaveOut();
            return sayRefused(
                *problem + u' ' +
                (isCut ? tr("What was cut is not on the clipboard. Undo brings it back.")
                       : tr("Nothing was copied.")));
        }
        const int total = result.value(text("value")).toObject().value(text("total")).toInt();
        emit said(isCut ? tr("%n object(s) cut.", nullptr, total)
                        : tr("%n object(s) copied.", nullptr, total));
    };
    // What is selected now, unless something before it is still going to select what it makes.
    const auto act = [this, isCut, isLater, aim, failed, file, put, done,
                      now = isLater ? Taken() : takenBy(*aim)] {
        const Taken taken = isLater ? takenBy(*aim) : now;
        if (taken.ids.empty())
            return cameToNothing();
        if (isCut) {
            // The host refuses it too, but does not know which name the person sees.
            if (!taken.locked.isNull()) {
                leaveOut();
                return sayRefused(tr("The layer \"%1\" is locked.").arg(taken.locked) + u' ' +
                                  failed);
            }
            // The answer to the cut is lost if the host ends before it comes, and then nothing
            // else would have the objects. So they are on the clipboard before the cut is sent:
            // one command goes after the other. What the cut gives counts, as somebody can have
            // changed them in between. A preview and no copy, since it is refused where the cut
            // is, and then the clipboard keeps what it has.
            m_copy->change(taken.ids, text("svg.cut"), {{text("file"), file}}, failed, done,
                           [put, file](const ProjectClient::Outcome& outcome) {
                               // If this failed, the cut says so.
                               if (!refusal(outcome))
                                   put(file);
                           });
            return;
        }
        m_client->command(text("svg.copy"),
                          {{text("objects"), taken.objects}, {text("file"), file}},
                          [this, failed, done](const ProjectClient::Outcome& outcome) {
                              if (const auto* error = refusal(outcome)) {
                                  leaveOut();
                                  return sayRefused(error->message + u' ' + failed);
                              }
                              done(std::get<QJsonObject>(outcome));
                          });
    };
    inTurn({isLater ? Waiting::Kind::Selected
            : isCut ? Waiting::Kind::Edit
                    : Waiting::Kind::File,
            act});
}

void ProjectTab::paste(Clipboard& clipboard, PasteTo to) {
    m_canvas->leaveGesture(); // first, as the view may go with it
    const proto::ViewLayer* layer = isReady() ? activeLayer() : nullptr;
    if (!layer)
        return;
    QJsonObject args{{text("on"), layer->id}};
    if (to == PasteTo::ItsLayers)
        args.insert(text("to_its_layers"), true);
    if (to == PasteTo::Pointer) {
        const geom::Vec2 at = m_canvas->placeToPut();
        args.insert(text("centre"), QJsonArray{at.x, at.y});
    }
    // What is there by now, even if something else comes to the clipboard before its turn.
    const Clipboard::Awaited awaited = clipboard.awaited();
    const std::optional<QByteArray> svg =
        awaited.isOver() ? std::optional(clipboard.drawing()) : std::nullopt;
    if (!awaited.isOver())
        clipboard.whenOver(awaited, this, [this] {
            if (!m_waiting.empty() || m_closeWaits)
                carryOutWaiting();
        });
    const auto aim = takeAim();
    // Undone later, what it selected would be gone. What is selected now would be taken for it.
    const auto takenBack = [this, aim] {
        if (!isStill(selection(), aim->what))
            return;
        ++m_choice;
        m_canvas->selectOnly({});
    };
    // An order after this one is about what is pasted, and never about what is selected now.
    const auto act = [this, args, aim, coming = coming(), awaited, svg]() mutable {
        const auto fail = [this](const QString& why) {
            leaveOut();
            sayRefused(why + u' ' + tr("Nothing was pasted."));
        };
        const std::optional<QByteArray> drawn = svg ? svg : awaited.drawing();
        if (!drawn)
            return fail(tr("What was to be pasted did not reach the clipboard."));
        const QByteArray& drawing = *drawn;
        if (drawing.isEmpty())
            return fail(tr("There is no drawing on the clipboard."));
        const auto folder = std::make_shared<QTemporaryDir>();
        QFile file(folder->filePath(text("drawing.svg")));
        if (!folder->isValid() || !file.open(QIODevice::WriteOnly) ||
            file.write(drawing) != drawing.size() || !file.flush())
            return fail(folder->isValid() ? file.errorString() : folder->errorString());
        file.close();
        args.insert(text("file"), file.fileName());
        const auto reply = [this, aim, coming, folder,
                            before = m_client->view()](const ProjectClient::Outcome& outcome) {
            if (const auto* error = refusal(outcome))
                return sayRefused(error->message + u' ' + tr("Nothing was pasted."));
            const QJsonObject& result = std::get<QJsonObject>(outcome);
            const QJsonObject value = result.value(text("value")).toObject();
            Broken made{result.value(text("revision")).toInteger(), {}, aim->what, coming};
            for (const QJsonValue& id : value.value(text("ids")).toArray())
                made.ids.insert(id.toString());
            if (std::cmp_greater(value.value(text("total")).toInteger(), made.ids.size()))
                made.known = before;
            m_broken.push_back(std::move(made));
            pasted(value);
            // The view with it comes later than the reply, or was here first.
            if (m_client->view())
                showView();
        };
        m_copy->run(text("svg.paste"), args, reply);
    };
    inTurn({.kind = Waiting::Kind::Edit,
            .act = act,
            .takenBack = takenBack,
            .awaited = awaited,
            .selects = true});
}

void ProjectTab::pasted(const QJsonObject& value) {
    QString done = tr("%n object(s) pasted.", nullptr, value.value(text("total")).toInt());
    QStringList hidden;
    for (const QJsonValue& layer : value.value(text("layers")).toArray())
        if (!layer[text("visible")].toBool())
            hidden << u'"' + layer[text("name")].toString() + u'"';
    if (hidden.size() == 1)
        done += u' ' + tr("The layer %1 is hidden, so what was pasted on it cannot be seen.")
                           .arg(hidden.first());
    else if (!hidden.isEmpty())
        done += u' ' + tr("These layers are hidden, so what was pasted on them cannot be seen: %1.")
                           .arg(hidden.join(text(", ")));
    const QJsonArray notes = value.value(text("notes")).toArray();
    if (notes.size() == 1) {
        emit said(done + u' ' + notes.first()[text("message")].toString());
        return;
    }
    emit said(done);
    tellMore(done, tr("Not exactly as in the SVG:"), value);
}

// ---- Undo

// What the arrow keys are doing is part of the project from the person's side, so before each
// of the following it is sent.

void ProjectTab::undo() {
    // To the person the last point is what was done last.
    if (m_canvas->takeBackPoint())
        return;
    // Or the first side for a corner. One with a click that waits is not kept any more.
    if (m_corners.kept())
        return letGoOfSide();
    m_canvas->leaveGesture();
    // Or what waits, which the host does not know of yet.
    const auto behind =
        std::ranges::find_if(m_waiting.rbegin(), m_waiting.rend(),
                             [](const auto& w) { return w.kind != Waiting::Kind::Choice; });
    // A step may yet come to nothing, and then it is about the one before.
    if (behind != m_waiting.rend() && isEdit(behind->kind) && behind->kind != Waiting::Kind::Step) {
        const Waiting last = std::move(*behind);
        m_waiting.erase(std::next(behind).base());
        if (last.giveUp)
            last.giveUp();
        if (last.takenBack)
            last.takenBack();
        return;
    }
    inTurn({Waiting::Kind::History, [this, choice = m_choice, seen = m_client->seenNow()] {
                m_copy->undo(
                    [this, choice](const ProjectClient::Outcome& outcome) {
                        // It is known by now, but not when it was given.
                        if (const auto* result = std::get_if<QJsonObject>(&outcome))
                            for (Undone& each : m_undos)
                                if (each.revision == result->value(text("revision")).toInteger())
                                    each.choice = choice;
                        historyReply(outcome, tr("Nothing to undo."));
                    },
                    seen);
            }});
}

void ProjectTab::redo() {
    m_canvas->leaveGesture();
    // As after every other edit, also if it is one that still waits. Keeping a side is none.
    const auto last = std::ranges::find_if(m_waiting.rbegin(), m_waiting.rend(), [](const auto& w) {
        return isEdit(w.kind) || w.kind == Waiting::Kind::History;
    });
    if (last != m_waiting.rend() && isEdit(last->kind) && last->kind != Waiting::Kind::Step) {
        emit said(tr("Nothing to redo."));
        return;
    }
    inTurn({Waiting::Kind::History,
            [this, seen = m_client->seenNow()] {
                m_copy->redo(
                    [this](const auto& outcome) { historyReply(outcome, tr("Nothing to redo.")); },
                    seen);
            },
            {},
            true});
}

void ProjectTab::historyReply(const ProjectClient::Outcome& outcome, const QString& nothing) {
    const proto::RpcError* error = refusal(outcome);
    if (!error)
        return;
    if (error->code() == u"no_history") {
        emit said(nothing);
    } else if (error->code() == u"revision_conflict") {
        // Only once the change can be seen.
        m_conflict = Conflict{error->data.value(text("revision")).toInteger(), m_hasLeftOut};
        if (m_client->view())
            showView();
    } else {
        sayRefused(error->message);
    }
}

// ---- Questions

QMessageBox* ProjectTab::ask(const QString& question, const QStringList& buttons,
                             Answered answered) {
    auto* box = new QMessageBox(QMessageBox::Question, tr("HobelCAM"), {}, {}, this);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setTextFormat(Qt::PlainText);
    box->setText(question);
    QList<QAbstractButton*> all;
    for (const QString& button : buttons)
        all << box->addButton(button, QMessageBox::AcceptRole);
    QPushButton* cancel = box->addButton(QMessageBox::Cancel);
    box->setEscapeButton(cancel);
    box->setDefaultButton(static_cast<QPushButton*>(all.front()));
    connect(box, &QMessageBox::finished, this,
            [this, box, all, answered = std::move(answered)](int) {
                const qsizetype index = all.indexOf(box->clickedButton());
                std::erase(m_questions, box);
                answered(index < 0 ? std::nullopt : std::optional<qsizetype>(index));
                // close() may have waited for it.
                if (!m_waiting.empty() || m_closeWaits)
                    carryOutWaiting();
                askNext();
            });
    m_questions.emplace_back(box);
    askNext();
    return box;
}

void ProjectTab::askNext() {
    if (!m_questions.empty() && !m_questions.front()->isVisible())
        m_questions.front()->open();
}

void ProjectTab::withdraw(QPointer<QMessageBox>& question) {
    // One that has just been answered goes away by itself.
    if (question && std::erase(m_questions, question) > 0)
        delete question;
    question.clear();
    askNext();
}

// Whether something else than close() asks. Closing ahead of the answer would leave out what it is
// about.
bool ProjectTab::isAskedFirst() const {
    return !m_questions.empty() && m_questions.front() != m_unfinished;
}

void ProjectTab::tell(const QString& what, const proto::RpcError& error) {
    QString details = error.message;
    if (!error.hint().isEmpty())
        details += u'\n' + error.hint();
    auto* box = new QMessageBox(QMessageBox::Warning, tr("HobelCAM"), {}, QMessageBox::Ok, this);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setTextFormat(Qt::PlainText);
    box->setText(what + text("\n\n") + details);
    box->open();
}

// ---- Saving

void ProjectTab::save() {
    if (!isReady())
        return;
    m_canvas->leaveGesture();
    if (m_client->isUntitled())
        askPath({});
    else
        saveHere(false, {});
}

void ProjectTab::saveAs() {
    if (!isReady())
        return;
    m_canvas->leaveGesture();
    askPath({});
}

void ProjectTab::askPath(Saved done) {
    if (m_closeWaits)
        stayOpen();
    auto* dialog = new QFileDialog(this, tr("Save Project As"));
    if (done)
        m_savingAs = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setAcceptMode(QFileDialog::AcceptSave);
    dialog->setNameFilter(tr("HobelCAM projects (*.hbl)"));
    dialog->setDefaultSuffix(text("hbl"));
    // The host knows for certain whether there is a file, and then this window asks.
    dialog->setOption(QFileDialog::DontConfirmOverwrite);
    dialog->selectFile(m_client->isUntitled() ? tr("Untitled") + text(".hbl")
                                              : m_client->shownPath());
    connect(dialog, &QFileDialog::finished, this, [this, dialog, done = std::move(done)](int is) {
        if (is == QDialog::Accepted && !dialog->selectedFiles().isEmpty())
            saveTo(dialog->selectedFiles().constFirst(), false, done);
        else if (done)
            done(false);
    });
    dialog->open();
}

void ProjectTab::saveTo(const QString& path, bool overwrite, Saved done) {
    if (doc::isMistakable(path)) {
        saveRefused(notToBeTold(), path, std::move(done));
        return;
    }
    const auto reply = [this, path, done = std::move(done)](const ProjectClient::Outcome& outcome) {
        if (const auto* error = refusal(outcome))
            saveRefused(*error, path, done);
        else
            saved(outcome, done);
    };
    inTurn({Waiting::Kind::File, [this, path, overwrite, reply] {
                m_client->command(text("project.save-as"),
                                  {{text("path"), path}, {text("overwrite"), overwrite}}, reply);
            }});
}

void ProjectTab::saveHere(bool overwrite, Saved done) {
    const auto reply = [this, done = std::move(done)](const ProjectClient::Outcome& outcome) {
        if (const auto* error = refusal(outcome))
            saveRefused(*error, {}, done);
        else
            saved(outcome, done);
    };
    inTurn({Waiting::Kind::File, [this, overwrite, reply] {
                m_client->command(
                    text("project.save"),
                    {{text("path"), m_client->path()}, {text("overwrite"), overwrite}}, reply);
            }});
}

void ProjectTab::saved(const ProjectClient::Outcome& outcome, const Saved& done) {
    // On a tab that is closing, the message would go with it.
    tellNotes(outcome, done || m_isLeaving ? nullptr : this);
    if (done)
        done(true);
}

// What the person should know about the file that was written. Without `on` it stays when the tab
// and the window close, as this is said only once.
void ProjectTab::tellNotes(const ProjectClient::Outcome& outcome, QWidget* on) {
    const auto* reply = std::get_if<QJsonObject>(&outcome);
    if (!reply)
        return;
    const QJsonObject value = reply->value(text("value")).toObject();
    QStringList lines;
    for (const QJsonValue& note : value.value(text("notes")).toArray())
        lines << note[text("message")].toString();
    if (lines.isEmpty())
        return;
    auto* box = new QMessageBox(QMessageBox::Warning, tr("HobelCAM"), {}, QMessageBox::Ok, on);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setTextFormat(Qt::PlainText);
    // The name can be a new one, of which the window has not heard yet.
    const QString path = value.value(text("path")).toString(m_client->shownPath());
    box->setText(QFileInfo(path).fileName() + text("\n\n") + lines.join(u'\n'));
    if (on)
        box->open();
    else
        box->show();
}

// `path` is where it was to go, or empty for its own file.
void ProjectTab::saveRefused(const proto::RpcError& error, const QString& path, Saved done) {
    // One that is not a step of closing itself.
    if (!done)
        stayOpen(error);
    const QString code = error.code();
    QString question;
    if (code == u"already_exists") {
        question = tr("There is a file named %1 already.")
                       .arg(QFileInfo(path.isEmpty() ? m_client->shownPath() : path).fileName());
    } else if (code == u"file_changed") {
        const QString reason = error.data.value(text("reason")).toString();
        const QString name = QFileInfo(m_client->shownPath()).fileName();
        question = reason == u"missing"
                       ? tr("%1 was removed or moved by another program.").arg(name)
                   : reason == u"unreadable" ? tr("%1 cannot be read any more.").arg(name)
                                             : tr("%1 was changed by another program.").arg(name);
    } else if (code == u"no_path") {
        askPath(std::move(done));
        return;
    } else {
        tell(tr("The project was not saved."), error);
        if (done)
            done(false);
        return;
    }
    ask(question, {tr("Save As..."), tr("Overwrite")},
        [this, path, done = std::move(done)](std::optional<qsizetype> answer) {
            if (!answer) {
                if (done)
                    done(false);
            } else if (*answer == 0) {
                askPath(done);
            } else if (path.isEmpty()) {
                saveHere(true, done);
            } else {
                saveTo(path, true, done);
            }
        });
}

// ---- Closing

void ProjectTab::close() {
    if (m_isLeaving)
        return;
    m_isLeaving = true;
    m_leavesOut = false;
    m_changedWhileAsked.invalidate();
    m_othersCame.invalidate();
    m_toldOf = 0;
    m_leftHalfDone.reset();
    m_disconnect = {};
    if (m_importing)
        m_importing->close();
    switch (m_client->state()) {
    case ProjectClient::State::Ended: {
        const auto end = [this] {
            QMetaObject::invokeMethod(this, &ProjectTab::closed, Qt::QueuedConnection);
        };
        if (!askAboutHalfDone(end))
            end();
        break;
    }
    case ProjectClient::State::Ready:
        if (!m_canvas->isHeld())
            m_canvas->leaveGesture();
        m_patience.start(kPatience);
        m_closeWaits = true;
        closeInTurn();
        break;
    default:
        // The host may be further than is known here, with changes nobody has seen yet: those it
        // has recovered, or those of an agent. Only a new project has nothing to lose.
        const auto next = [this] {
            tryClose(false, m_client->state() != ProjectClient::State::Ready &&
                                m_tried == proto::Mode::New);
        };
        if (!askAboutHalfDone(next))
            next();
        break;
    }
}

// The host closes ahead of what it has not done yet, and then that is lost.
bool ProjectTab::isCloseHeldUp() const {
    return !m_waiting.empty() || m_isCarryingOut || m_client->isOccupied() || isAskedFirst() ||
           m_canvas->isHeld();
}

QString ProjectTab::halfDone() const {
    // Also about shapes that are deleted by now, as the window cannot tell them from those in a
    // group.
    const bool isOfOthers = (m_shapePanel ? m_shapePanel->waiting() : m_typing).isAnyButWords();
    const bool isText = m_shapePanel && !m_shapePanel->waitingWords().isEmpty();
    QStringList all;
    if (isText)
        all += tr("The text you have changed in %1 is not applied yet.").arg(nameOfFile());
    if (isOfOthers || (!isText && isShapeTyped()))
        all += tr("What you have typed about a shape in %1 is not applied yet.").arg(nameOfFile());
    // It can wait beside something else, and then the person must hear of both.
    if (const QString other = halfDrawn(); !other.isEmpty())
        all += other;
    return all.join(u' ');
}

QString ProjectTab::halfDrawn() const {
    const Drawing* drawing = m_canvas->drawing();
    // What was written stays for the next time if the tool is left.
    if (drawing && drawing->tool().isText() ? drawing->hasText()
                                            : !m_unsentText.trimmed().isEmpty())
        return tr("The text you have written in %1 is not placed yet.").arg(nameOfFile());
    if (drawing && drawing->hasWork())
        return tr("What you are drawing in %1 is not finished.").arg(nameOfFile());
    if (!m_refusedTexts.isEmpty())
        return tr("A text in %1 was refused and is not placed yet.").arg(nameOfFile());
    if (!m_unplaced.empty())
        return tr("A shape you have drawn in %1 may not be in it yet.").arg(nameOfFile());
    return {};
}

QJsonArray ProjectTab::halfDoneParts() const {
    QJsonArray parts{m_unsentText, m_refusedTexts.size(), qint64(m_unplaced.size())};
    parts.append(m_shapePanel ? m_shapePanel->parts() : m_typing.parts());
    if (const Drawing* drawing = m_canvas->drawing()) {
        parts.append(static_cast<int>(drawing->tool().shape));
        parts.append(drawing->lettering().text);
        parts.append(qint64(drawing->pointCount()));
        parts.append(drawing->isEndSet());
    }
    return parts;
}

// Saving does not keep it, so this is a question of its own.
bool ProjectTab::askAboutHalfDone(std::function<void()> next) {
    QStringList left;
    if (m_isTooLate)
        left += tr("What you did last in %1 came too late, as it was already being closed.")
                    .arg(nameOfFile());
    if (const QString what = m_leftHalfDone == halfDoneParts() ? QString() : halfDone();
        !what.isEmpty())
        left += what;
    if (left.empty())
        return false;
    m_closeWaits = false;
    m_patience.stop();
    withdraw(m_unfinished);
    m_closing = ask(left.join(u' ') + u' ' + tr("Close without it?"), {tr("Close Without It")},
                    [this, next = std::move(next)](std::optional<qsizetype> answer) {
                        if (!answer) {
                            bringBackRefused();
                            bringBackUnplaced();
                            refuseClose();
                            if (m_client->state() == ProjectClient::State::Ended &&
                                m_client->end() == ProjectClient::End::Closed)
                                start(m_mode);
                            return;
                        }
                        m_leftHalfDone = halfDoneParts();
                        next();
                    });
    m_closing->setDefaultButton(QMessageBox::Cancel);
    return true;
}

// Whether more than the words of a text is typed about any shape and not applied.
bool ProjectTab::isShapeTyped() const {
    return m_shapePanel ? m_shapePanel->isAnyButWords() : m_typing.isAnyButWords();
}

// Its words go to the text tool, those of the text it shows first. They can be placed there also if
// their text is gone. False if there are none.
bool ProjectTab::closeShapePanel(bool isAllKept) {
    if (!m_shapePanel)
        return false;
    QStringList words = m_shapePanel->waitingWords();
    words.removeIf([](const QString& each) { return each.trimmed().isEmpty(); });
    const bool areSentKept = m_shapePanel->areSentWordsKept();
    m_typing = m_shapePanel->leave(isAllKept);
    // If they are refused, they would be kept once more beside the newer ones.
    if (areSentKept)
        m_typing.sent->typed = m_typing.sent->typed.withoutWords();
    m_shapePanel->hide();
    m_shapePanel->disconnect(this);
    m_shapePanel->deleteLater();
    m_shapePanel = nullptr;
    m_numbered = {};
    m_goesToNumbers = false;
    for (const QString& each : words)
        keepWords(each);
    return !words.isEmpty();
}

// The project has ended. What was typed waits until it is open again, and what the host has not
// answered with it: typed twice is better than lost. Returns what to tell the person.
QStringList ProjectTab::keepTyped() {
    QStringList told;
    if (closeShapePanel(true))
        told += tr("The changed text is kept for the text tool.");
    if (std::exchange(m_isShapeLost, false))
        m_typing.takeBack();
    m_typing.sent.reset();
    m_typing.takeWords();
    if (!m_typing.isEmpty())
        told += shapeWaits(false);
    return told;
}

// Also after what was given since close(), or it would be lost without a question.
void ProjectTab::closeInTurn() {
    if (!m_closeWaits || isCloseHeldUp())
        return;
    // These can send something, or lead to here again.
    m_canvas->leaveGesture();
    m_panel->finishNaming();
    if (!m_closeWaits || isCloseHeldUp())
        return;
    const auto goOn = [this] {
        m_closeWaits = true;
        m_patience.start(kPatience);
    };
    if (askAboutHalfDone(goOn))
        return;
    m_closeWaits = false;
    m_patience.stop();
    withdraw(m_unfinished);
    tryClose(false, false);
}

void ProjectTab::refuseClose() {
    m_isLeaving = false;
    m_closeWaits = false;
    emit closeRefused();
    // What was given while the host was asked to close.
    if (!m_waiting.empty())
        carryOutWaiting();
}

// Whether close() has not begun or lets what came before it finish. Not after "Close Without
// Waiting": then it goes on, and may be asking something by now.
bool ProjectTab::isWaitedFor() const {
    return !m_isLeaving || m_closeWaits;
}

// Closing is over if a save or an export from before it has failed: the person has to learn of
// it, and what is asked then may take the place of a question of close(). Not if it only came to
// nothing because the host closes the project: that was not to be waited for.
void ProjectTab::stayOpen(const proto::RpcError& why) {
    if (why.code() == u"cancelled" && m_client->state() == ProjectClient::State::Closing)
        return;
    stayOpen();
}

void ProjectTab::stayOpen() {
    // The window may be closing one project after the other, with this one still to come.
    if (!m_isLeaving) {
        emit closeRefused();
        return;
    }
    m_patience.stop();
    withdraw(m_unfinished);
    withdraw(m_closing);
    delete m_savingAs;
    refuseClose();
}

// It can take minutes, or the host does not answer at all. The question goes away by itself if it
// is finished after all.
void ProjectTab::askToCloseWithout() {
    // The question would take the release, and nothing would ever end the drag.
    if (m_canvas->isHeld()) {
        m_canvas->letGo(); // this leads to closeInTurn()
        if (m_closeWaits)
            m_patience.start(kPatience);
        return;
    }
    m_unfinished =
        ask(tr("What you asked for last is not finished yet. Close %1 without waiting for it?")
                .arg(nameOfFile()),
            {tr("Close Without Waiting")}, [this](std::optional<qsizetype> answer) {
                m_closeWaits = false;
                m_leavesOut = answer.has_value();
                if (!m_leavesOut)
                    return refuseClose();
                for (Waiting& each : m_waiting)
                    each.isLeftOut = true;
                for (auto& [number, each] : m_unanswered)
                    each.isLeftOut = true;
                if (m_copy)
                    m_copy->leaveOutUnanswered();
                const auto next = [this] { tryClose(false, false); };
                if (!askAboutHalfDone(next))
                    next();
            });
    m_unfinished->setDefaultButton(QMessageBox::Cancel);
}

void ProjectTab::tryClose(bool save, bool discard, std::optional<std::int64_t> ifRevision) {
    m_hasDiscarded = discard;
    QJsonObject args{
        {text("save"), save}, {text("discard"), discard}, {text("disconnect"), m_disconnect}};
    if (save)
        args.insert(text("path"), m_client->path());
    m_client->close(
        args,
        [this](const auto& outcome) {
            if (const auto* error = refusal(outcome))
                closeAsked(*error);
        },
        ifRevision, [this](const auto& outcome) { tellNotes(outcome, nullptr); });
}

void ProjectTab::closeAsked(const proto::RpcError& error) {
    // stayOpen() was faster, and its question is the one that matters.
    if (!m_isLeaving)
        return;
    // Given while the host was asked. What is answered now would otherwise leave it out.
    if (!std::ranges::all_of(
            m_waiting, [this](const Waiting& each) { return m_leavesOut && each.isLeftOut; })) {
        m_closeWaits = true;
        m_patience.start(kPatience);
        return carryOutWaiting();
    }
    if (askAboutHalfDone([this] { tryClose(false, false); }))
        return;
    const QString code = error.code();
    if (code == u"revision_conflict") {
        m_changedWhileAsked.start();
        return tryClose(false, false);
    }
    // Saves in a step of its own, so that what stands in its way can be asked.
    const Saved thenClose = [this](bool isSaved) {
        if (!m_isLeaving)
            return;
        if (isSaved)
            tryClose(false, false);
        else
            refuseClose();
    };
    const bool isAttached = code == u"clients_attached";
    if (!isAttached && code != u"unsaved_changes") {
        saveRefused(error, {}, thenClose);
        return;
    }
    const bool hasUnsaved = error.data.value(text("unsaved")).toBool();
    // Its picture came after one question and before the next.
    if (m_toldOf > 0 && m_client->seen() > m_toldOf)
        m_changedWhileAsked.start();
    // The host names others only if they have not been agreed to be disconnected.
    const auto question = [this, hasUnsaved] {
        QStringList lines;
        const bool isShared = !m_client->others().empty();
        if (isShared) {
            lines << tr("Other programs are working on %1:").arg(nameOfFile());
            for (const ProjectClient::Other& other : m_client->others()) {
                const QString who = other.role == u"cli" ? tr("the command line") : tr("an agent");
                lines << (other.command.isEmpty() ? tr("- %1").arg(who)
                                                  : tr("- %1, running %2").arg(who, other.command));
            }
            lines << QString();
        }
        if (m_changedWhileAsked.isValid())
            lines << tr("%1 has been changed since this was first asked.").arg(nameOfFile())
                  << QString();
        lines << (hasUnsaved ? tr("Save the changes to %1 before closing?").arg(nameOfFile())
                  : isShared ? tr("Close it for them too?")
                             : tr("Close %1?").arg(nameOfFile()));
        if (hasUnsaved && isShared)
            lines << tr("Without saving, what they do until it is closed is lost too.");
        return lines.join(u'\n');
    };
    m_closing =
        ask(question(),
            hasUnsaved ? QStringList{tr("Save"), tr("Don't Save")} : QStringList{tr("Close")},
            [this, hasUnsaved, thenClose](std::optional<qsizetype> answer) {
                if (!answer)
                    return refuseClose();
                // Those that the question named, at the end.
                for (const ProjectClient::Other& other : m_client->others())
                    if (!m_disconnect.contains(qint64(other.number)))
                        m_disconnect.append(qint64(other.number));
                // The question says that what these still do is lost too. Otherwise the person
                // throws away what it has told of, and nothing else.
                const bool isShared = !m_client->others().empty();
                const auto isJustSaid = [](const QElapsedTimer& since) {
                    return since.isValid() && !since.hasExpired(kPatience.count());
                };
                if (!hasUnsaved)
                    tryClose(false, false);
                // The change came when the button was about to be pressed. Whoever made it is gone,
                // so nothing but the text of the question has told of it.
                // The same goes for what the text has just begun to say about others.
                else if (*answer == 1 && isJustSaid(isShared ? m_othersCame : m_changedWhileAsked))
                    tryClose(false, false);
                else if (*answer == 1)
                    tryClose(false, true, isShared ? std::nullopt : std::optional(m_toldOf));
                else if (m_client->isUntitled())
                    askPath(thenClose);
                else
                    tryClose(true, false);
            });
    const bool wasShared = std::exchange(m_isShared, !m_client->others().empty());
    // One question after another says something new here too. What the last one said already has
    // no new second, or somebody busy would keep the project from being closed.
    if (!m_isShared)
        m_othersCame.invalidate();
    else if (!wasShared && m_toldOf > 0)
        m_othersCame.start();
    connect(m_client.get(), &ProjectClient::othersChanged, m_closing,
            [this, box = m_closing.get(), question] {
                if (!std::exchange(m_isShared, !m_client->others().empty()) && m_isShared)
                    m_othersCame.start();
                box->setText(question());
            });
    m_toldOf = m_client->seen();
    connect(m_client.get(), &ProjectClient::viewChanged, m_closing,
            [this, box = m_closing.get(), question] {
                if (m_client->view()->revision <= m_toldOf)
                    return;
                m_toldOf = m_client->view()->revision;
                m_changedWhileAsked.start();
                box->setText(question());
            });
}

} // namespace hobel::shell
