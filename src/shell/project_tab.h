// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/bounds.h"
#include "shell/clipboard.h"
#include "shell/corner_picker.h"
#include "shell/project_client.h"
#include "shell/scissors.h"
#include "shell/shape_panel.h"
#include "shell/sheet_index.h"
#include "shell/tool.h"
#include "shell/transformer.h"

#include <QElapsedTimer>
#include <QPointer>
#include <QTimer>
#include <QWidget>

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>

class QFileDialog;
class QLabel;
class QMessageBox;
class QProgressBar;
class QPushButton;
class QStackedLayout;
class QVBoxLayout;

namespace hobel::shell {

class Canvas;
class CheckPanel;
class DrawPanel;
class ImportDialog;
class LetterMaker;
class PathPanel;
class NodeHand;
class NodePanel;
class SidePanel;
class TransformPanel;
struct DrawCall;
struct PanelEdit;
struct PathTool;
class WorkingCopy;

// How to reach hosts. The same for all tabs.
struct Hosts {
    proto::Registry registry;
    QString program; // hobel
    ClientTimes times;
};

// One project in the window: its picture, or why there is none, and the questions about it.
class ProjectTab : public QWidget {
    Q_OBJECT
public:
    // To recover it needs no arguments.
    ProjectTab(Hosts hosts, proto::ProjectPath path, proto::Mode mode, QJsonObject args,
               QWidget* parent = nullptr);
    ~ProjectTab() override;

    // For the tab and the window, with a sign for unsaved changes.
    QString title() const;
    const ProjectClient& client() const { return *m_client; }
    Canvas& canvas() { return *m_canvas; }
    bool isReady() const { return m_client->state() == ProjectClient::State::Ready; }
    // Whether something that was ordered has yet to be sent.
    bool hasWaiting() const { return !m_waiting.empty(); }

    void save();   // asks for a path if it has none
    void saveAs(); // always asks
    void importFile(); // asks which one
    // Of the sheet that is shown. Both ask where to.
    void exportSheet();
    void exportSelected();
    // The selected objects of the sheet that is shown. The clipboard must live longer.
    void copySelected(Clipboard& clipboard);
    void cutSelected(Clipboard& clipboard);
    enum class PasteTo { ActiveLayer, Pointer, ItsLayers };
    void paste(Clipboard& clipboard, PasteTo to);
    void undo();
    void redo();
    // Null while there is no picture.
    const proto::ViewSheet* shownSheet() const;
    const proto::ViewSheet* sheetInSight() const; // also if nothing can be done with it now
    bool hasSelection() const;
    // Or something is about to be, which the next order then waits for.
    bool canTakeSelected() const;
    bool isDrawing() const; // something is begun and not finished yet
    // The selected objects of the sheet that is shown. `to` as arrange.reorder takes it.
    void reorderSelected(const QString& to);
    void removeSelected(); // or the chosen nodes, while nodes are edited
    void moveSelectedTo(const doc::Id& layer, std::int64_t seen);
    std::int64_t seen() const; // the revision that the person can have seen
    // The next layer above all that hold one of them, or below.
    void moveSelectedUp();
    void moveSelectedDown();
    // One of those in path_tools.h, with the selected objects. Most ask something first.
    void usePathTool(const PathTool& tool);
    void checkSheet();
    void useTool(const Tool& tool);
    Tool tool() const;
    bool isLeaving() const { return m_isLeaving; }
    // Asks what has to be asked. Then closed(), or closeRefused() if the person changed
    // their mind or it could not be saved.
    void close();

signals:
    void changed(); // title or state
    void closed();
    void closeRefused(); // or not to be closed now, though nobody has asked yet
    // One line that is of use for a moment.
    void said(const QString& message);

private:
    // Called with whether it was saved.
    using Saved = std::function<void(bool)>;

    void start(proto::Mode mode); // what is half done stays
    void showState();
    void showView();
    void showSheet(const doc::Id& sheet); // or the first one if it is not there
    // Empty, and the person told why, if there is none that can be changed.
    std::vector<doc::Id> takeSelected();
    // What was selected, and by which choice of the person. What the window selects in its place
    // counts as the same choice. The same objects chosen once more are another one.
    struct Selection {
        IdSet ids;
        std::int64_t choice = 0;
        bool operator==(const Selection&) const = default;
    };
    Selection selection() const;
    // Whether one is the other, but for what is gone since. That leaves it without a choice.
    bool isStill(const Selection& now, const Selection& before) const;
    IdSet stillThere(const IdSet& ids) const;
    // What an order is about. The ids are those that it can change.
    struct Chosen {
        std::vector<doc::Id> ids;
        Selection all;
        int leftOut = 0; // as their layer is hidden or locked
    };
    // What was selected when an order was given. What a tool before it selects later takes the
    // place of that here too, but nothing that anyone selects otherwise.
    struct Aim {
        Selection what;
        doc::Id sheet;
    };
    // While a tool that selects what it makes has not come so far. Whoever holds it is one.
    using Coming = std::shared_ptr<const void>;
    std::shared_ptr<Aim> takeAim();
    void removeObjects();
    Chosen chosenBy(const Aim& aim) const;
    Coming coming();
    Coming comingOf(const PathTool& tool); // or null, if it selects nothing new
    // What the person does while something before it still has to be worked out waits for that, and
    // is then done in the order it was asked for.
    struct Waiting {
        enum class Kind {
            Order,    // of a tool, about what comes of the one before it
            Click,    // of a tool, about something in the picture
            Selected, // about what something before it is going to select
            Step,     // by so many places, from where the picture has things
            Edit,     // any other one
            History,  // undo or redo
            Choice,   // of nodes, which is no step to undo
            File      // saves or reads and changes nothing that Undo is about
        };
        Kind kind;
        std::function<void()> act;
        std::function<void()> giveUp = {}; // called if it is dropped
        bool isRedo = false;               // of the kind History
        bool isLeftOut = false;            // by "Close Without Waiting"
        std::optional<geom::Contour> piece = {}; // of the kind Click: what it is about
        std::function<void()> takenBack = {};    // called if Undo takes it back
        // Only once this is over. Until then it keeps its place.
        Clipboard::Awaited awaited = {};
        bool selects = false; // something new, which orders behind it can be about
    };
    // Lets an order about what is selected take its turn. `act` keeps the last argument until
    // its tool has selected something.
    using AboutSelected = std::function<void(const Chosen& chosen, const Coming& coming)>;
    void aboutSelected(AboutSelected act, const PathTool* tool = nullptr,
                       Waiting::Kind kind = Waiting::Kind::Edit);
    // The same for what was selected at another moment.
    void aboutAim(std::shared_ptr<Aim> aim, AboutSelected act, Coming coming = {});
    void moveSelectedBy(int layers);
    void moveBy(const std::vector<doc::Id>& ids, int layers, const doc::Id& sheet);
    void edit(const PanelEdit& edit);
    void carryOutEdit(const PanelEdit& edit);
    void send(const PanelEdit& edit);
    void showEnd();
    void askImport(const QString& path);
    void openImport(const QString& path);
    void showImported();
    IdSet newSince(const proto::View& before) const; // on the sheet that is shown
    struct Export {
        QString what; // for the person
        QJsonObject args;
    };
    // Those on the sheet, also what is hidden or locked, and how a command takes them.
    struct Taken {
        std::vector<doc::Id> ids;
        QString objects;
        QString locked; // the name of a layer that holds one of them and is
    };
    Taken takenBy(const Aim& aim) const;
    void takeTo(Clipboard& clipboard, bool isCut);
    void pasted(const QJsonObject& value);
    void askExport(Export wanted, const QString& name);
    void exportTo(const QString& path, bool overwrite, const Export& wanted);
    void exported(const QString& path, const QJsonObject& value);
    // What a command has to say about what it did. `about` stands above it.
    void tellMore(const QString& done, const QString& about, const QJsonObject& value);
    void runPathTool(const PathTool& tool, QJsonObject args);
    // `leftOut` is to be said with it.
    void pathDone(const PathTool& tool, const Selection& before, const QJsonObject& result,
                  int leftOut = 0);
    std::vector<doc::Id> fromTheBack(std::vector<doc::Id> ids) const; // as the picture has them now
    void draw(const DrawCall& call, int number);
    const proto::ViewLayer* activeLayer() const; // or null, also while the host is asked to close
    QString whyNotDrawn() const;                 // empty if it can be
    void showDrawing();
    void takeTool(const Tool& tool, bool isShapeGivenUp);
    void leaveTool();
    void placeText(bool isAlong); // at a point, or along a line
    void beginToCut();
    Scissors::Cut cutAt(geom::Vec2 point, double reach); // what a click there would do
    Scissors::Cut showCut(geom::Vec2 point, double reach);
    void cut(geom::Vec2 point);
    void carryOut(const Scissors::Cut& cut, geom::Vec2 point, double reach);
    void beginToTransform();
    void showTransformer();
    void pickReference(bool isPicking);
    void transform(const TransformOrder& order);
    void beginToChangeShape();
    void showShape(); // the numbers of the selected object
    void askForNumbers(const doc::Id& object);
    void askAboutLine();                  // that a text is to go along
    // Of a text that was refused. False if there are newer ones, and these have to wait.
    bool keepWords(const QString& words);
    void bringBackRefused(); // if there is room for it by now
    void bringBackUnplaced();
    bool takesOrders() const; // or lets them wait, as while the host is asked to close
    // Whether an order about what is shown has to wait: for the picture, or for the host's answer
    // to whether the project can be closed.
    bool isWaiting() const;
    void changeShape();
    void goToNumbers(); // with the keyboard, as soon as they are there
    void beginToEditNodes();
    void showNodes(); // of the selected object, if it has any to change
    void changeNodesOf(const IdSet& objects);
    void showNodePanel();
    void askWhichArePaths(const IdSet& objects);
    void carryOut(const TransformOrder& order, const Transformer& about);
    void copyBy(const std::vector<doc::Id>& ids, const Transformer::Call& call, geom::Vec2 by);
    // What follows one of these tools once the host has done it to what is selected now.
    std::function<void(const QJsonObject& result)> whenDone(const PathTool& tool);
    // For the strip of a tool that a single corner can be clicked for.
    bool isAtCorners() const;
    struct NextClick;
    // The pointer is there. A click that waited goes by the numbers and the zoom it was made with.
    CornerPicker::Look showCorner(std::optional<geom::Vec2> point,
                                  const NextClick* waited = nullptr);
    void pickCorner(geom::Vec2 point);
    void carryOut(const CornerPicker::Look& look, geom::Vec2 point);
    void letGoOfSide();
    void cutNext(const NextClick& next);
    void pickNext(const NextClick& next);
    void inTurn(Waiting next);            // at once if nothing is in its way
    void carryOutWaiting();               // as far as it can be
    bool isHeldUp(const Waiting& next) const; // by what has yet to come from the host
    bool dropWaiting(Waiting::Kind kind); // whether there was one
    // All of the kind, with every Undo behind the first one, as that may be about it.
    void giveUp(Waiting::Kind kind);
    // Every Undo and Redo that is about the one whose turn it is, or about something before it.
    // One about a step in between stays. Whether there was one to drop.
    bool dropHistoryOfThis();
    // The one whose turn it is, for this reason.
    void giveUpThis(const QString& why);
    void cameToNothing(); // the one whose turn it is
    void clickInTurn(const geom::Contour& piece, std::function<void()> act);
    void leaveOut(); // what cannot follow something that was refused
    void sayRefused(const QString& message);
    void showBroken();
    void showPanels(); // what the panels below the picture need to know of it
    void closePathPanel();
    void closeCheckPanel();
    void showNotes();
    void historyReply(const ProjectClient::Outcome& outcome, const QString& nothing);
    void askPath(Saved done);
    void saveTo(const QString& path, bool overwrite, Saved done);
    void saveHere(bool overwrite, Saved done);
    void saveRefused(const proto::RpcError& error, const QString& path, Saved done);
    void saved(const ProjectClient::Outcome& outcome, const Saved& done);
    void tellNotes(const ProjectClient::Outcome& outcome, QWidget* on);
    // Refused with `ifRevision` once the project has a newer one, and then asked about again.
    void tryClose(bool save, bool discard, std::optional<std::int64_t> ifRevision = {});
    void closeAsked(const proto::RpcError& error);
    void refuseClose();
    bool isCloseHeldUp() const; // by what has yet to be done
    void closeInTurn();         // or not yet
    // What the person has begun and the project knows nothing of, in words, or nothing.
    QString halfDone() const;
    QString halfDrawn() const; // the part of it that is not about a shape in the project
    // All that halfDone() is about, to see whether something has come to it.
    QJsonArray halfDoneParts() const;
    // Asks whether to close without it, and then does `next`. False if there is nothing to ask.
    bool askAboutHalfDone(std::function<void()> next);
    bool isShapeTyped() const;
    bool closeShapePanel(bool isAllKept); // or only the words of the shape that it shows
    QStringList keepTyped();
    QString shapeWaits(bool isSureToBeThere) const;
    void sayPutOff(const doc::Id& shape);
    bool isWaitedFor() const;
    void stayOpen(const proto::RpcError& why);
    void stayOpen();
    void askToCloseWithout();
    // Opens a question that leaves the other tabs alone. `answered` gets the number of the
    // button, or nothing for Cancel. The first one is the one for the return key.
    using Answered = std::function<void(std::optional<qsizetype>)>;
    // One after the other, if something is being asked already.
    QMessageBox* ask(const QString& question, const QStringList& buttons, Answered answered);
    void askNext();
    bool isAskedFirst() const;
    void withdraw(QPointer<QMessageBox>& question);
    void tell(const QString& what, const proto::RpcError& error);
    QString nameOfFile() const;
    QString nameToExport() const; // without the ending
    struct Moved {
        bool isSo = false;
        std::optional<proto::ProjectPath> path = {}; // nothing if it is not there now
    };
    Moved movedTo() const;

    Hosts m_hosts;
    // How to open it when there is nothing to recover.
    proto::ProjectPath m_path;
    bool m_mayHaveMoved = false; // when it stopped, see ProjectClient
    QString m_movesTo;           // the same
    QString m_movedFrom;         // the name before, until the person has been told of the new one
    proto::Mode m_mode; // how to begin without recovering
    QJsonObject m_args;
    proto::Mode m_tried;          // by the client there is
    proto::Mode m_next = m_tried; // what the button on the page does
    std::unique_ptr<ProjectClient> m_client;
    std::unique_ptr<WorkingCopy> m_copy; // of the client
    doc::Id m_nextSheet;                 // to be shown as soon as it is there
    bool m_hadSelection = false;         // when changed() was sent
    bool m_wasDrawing = false;           // then too
    bool m_isLeaving = false;            // close() has begun
    bool m_closeWaits = false;           // it lets everything else have its turn first
    std::optional<QJsonArray> m_leftHalfDone; // or without this, as it was then
    QElapsedTimer m_changedWhileAsked;   // valid if the project was, since close()
    QElapsedTimer m_othersCame; // valid if they did since close(), or a question named them anew
    bool m_isShared = false;             // that question names others
    bool m_hasDiscarded = false;         // the last try to close was to throw the changes away
    bool m_isTooLate = false;            // something was asked for after the host had agreed
    std::int64_t m_toldOf = 0; // the newest revision that its question has told of, 0 before it
    bool m_leavesOut = false;            // the person has chosen to close without what waits
    bool m_hasNotes = false;  // they have been shown
    QJsonArray m_disconnect;  // clients that the person has agreed to disconnect by that
    // The first one is shown. What is asked about waits for the answer, so none may get lost.
    std::deque<QPointer<QMessageBox>> m_questions;
    QPointer<QMessageBox> m_closing;    // the one of close()
    QPointer<QFileDialog> m_savingAs;   // before closing
    QPointer<QMessageBox> m_unfinished; // the one that askToCloseWithout() shows
    QTimer m_patience;                  // of close() with what is not finished
    QStringList m_exporting;            // names of files, until they are written or given up
    QPointer<ImportDialog> m_importing;
    // To be selected once the window shows them.
    struct Imported {
        std::int64_t revision = 0;
        std::int64_t total = 0;
        IdSet ids; // the first ones
        proto::ViewPtr before;
        geom::Bounds bounds;
    };
    std::optional<Imported> m_imported;
    QPointer<PathPanel> m_pathPanel;
    std::vector<doc::Id> m_pathObjects; // that it knows
    int m_pathLeftOut = 0;
    std::int64_t m_pathSeen = 0;        // in this revision
    QPointer<DrawPanel> m_drawPanel;
    QString m_unsentText; // of that panel, for the next time
    QStringList m_refusedTexts; // that newer ones were in the way of, the oldest first
    // The host was gone before it answered to them, and there was no room to show them again. The
    // oldest first.
    std::vector<Drawing> m_unplaced;
    bool m_isMissing = false; // one of those that cannot be shown again
    QStringList m_lostWords;  // of shapes that were to be changed and were not
    bool m_isShapeLost = false; // The change from the strip was not carried out.
    WaitingTyping m_typing;     // while the strip is closed
    // What the host was asked about last for a text along a line, and in what view. Only it knows
    // what is a group.
    struct AskedLine {
        doc::Id object;
        std::int64_t view = 0;
        friend bool operator==(const AskedLine&, const AskedLine&) = default;
    };
    AskedLine m_askedLine;
    bool m_isAskingAboutLine = false;
    Scissors m_scissors;
    QPointer<QWidget> m_cutPanel;
    QPointer<QLabel> m_cutHint;
    // Clicked while something was still on its way. It waits for that, and then only what the
    // person saw may be done.
    struct NextClick {
        doc::Id sheet;
        geom::Vec2 point;
        double reach = 0.0;                   // of the pointer, as the view was
        geom::Contour piece;                  // that goes, or that comes in place of the corner
        std::optional<geom::Vec2> first = {}; // where the first side of the corner was clicked
        double firstReach = 0.0;
        std::optional<QJsonObject> args = {}; // for the corner
    };
    CornerPicker m_corners;
    Transformer m_transformer;
    // As it was when an order that still waits was entered. It follows the objects as the one above
    // does, but not the person who chooses another point meanwhile.
    std::weak_ptr<Transformer> m_entered; // with the point that is shown now
    std::vector<std::weak_ptr<Transformer>> m_waitedAbout;
    bool m_isPullEarly = false; // something was on its way when the mouse was pressed
    QPointer<TransformPanel> m_transformPanel;
    QPointer<ShapePanel> m_shapePanel;
    // What the host was asked about last, and the revision that its answer is from.
    struct Numbered {
        doc::Id object;
        std::int64_t view = 0; // when it was asked
        std::optional<std::int64_t> revision;
    };
    Numbered m_numbered;
    bool m_goesToNumbers = false;
    std::unique_ptr<NodeHand> m_nodeHand;
    QPointer<NodePanel> m_nodePanel;
    QString m_noNodes; // why there are none
    // The object that the host was asked about last. The view does not say what is a group.
    struct Asked {
        IdSet objects;
        std::optional<IdSet> paths; // those that are, once it has answered
    };
    Asked m_asked;
    // Who is selected in the node tool, if there are or may be paths among them.
    IdSet m_nodesOf;
    std::deque<Waiting> m_waiting;
    // Drawings that the host has and has not answered, by their numbers: what brings them back.
    struct Unanswered {
        std::function<void()> giveUp;
        bool isLeftOut = false; // by "Close Without Waiting"
    };
    std::map<int, Unanswered> m_unanswered;
    bool m_isCarryingOut = false; // one of them
    bool m_hasLeftOut = false;    // some of them, because of what was refused last
    QPointer<CheckPanel> m_checkPanel;
    doc::Id m_checkedSheet;
    // Objects that came from others, to be selected with them once the window shows them.
    struct Broken {
        std::int64_t revision = 0;
        IdSet ids;
        Selection before;
        Coming coming;
        bool isCutShort = false; // some of the ids can be gone, as a result names only so many
        // Set if the ids are only the first of what is new since this picture.
        proto::ViewPtr known = nullptr;
    };
    std::deque<Broken> m_broken;            // oldest first: one picture can show several
    std::vector<std::weak_ptr<Aim>> m_aims; // of orders that wait
    std::weak_ptr<const void> m_coming;
    // Of the arrow keys that are held, if they began while something else was to be selected.
    std::shared_ptr<Aim> m_nudged;
    // Copies that were made to go on with. They are selected once they show, also by a Redo, and
    // what they are of once they are gone by an Undo. Each time only if nothing else was selected.
    struct Copied {
        Selection from;
        IdSet made;
        geom::Vec2 by;
        Coming coming; // until they show for the first time
        // In the view that was shown last. Expected are new ones and those that were undone.
        enum class State { Expected, There, Deleted };
        State state = State::Expected;
    };
    std::vector<Copied> m_copied;         // oldest first
    std::optional<geom::Vec2> m_followed; // how far the next ones selected are from the last
    bool followCopies();
    std::int64_t m_choice = 0; // the last one of the person
    struct Undone {
        std::int64_t revision; // the one it led to
        std::int64_t choice;   // the last one when it was given
    };
    std::vector<Undone> m_undos;       // not shown yet
    std::int64_t m_followedTo = 0;     // the revision that followCopies() saw last
    // Said once the window shows the revision.
    struct Conflict {
        std::int64_t revision = 0;
        bool hasLeftOut = false;
    };
    std::optional<Conflict> m_conflict;

    QStackedLayout* m_pages;
    // The page without a picture.
    QWidget* m_page;
    QLabel* m_message;
    QLabel* m_details;
    QProgressBar* m_progress;
    QPushButton* m_again;
    QPushButton* m_leave;
    // The page with it.
    QWidget* m_work;
    QWidget* m_silent;
    QPushButton* m_stop;
    QWidget* m_notes;
    QLabel* m_noteText;
    Canvas* m_canvas;
    LetterMaker* m_letterMaker; // for the panel of the tool
    SidePanel* m_panel;
    QVBoxLayout* m_below; // the picture
};

} // namespace hobel::shell
