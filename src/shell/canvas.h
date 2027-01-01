// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "shell/draw_tool.h"
#include "shell/frame_maker.h"
#include "shell/hand.h"
#include "shell/handles.h"

#include <QWidget>

#include <functional>
#include <map>
#include <optional>
#include <vector>

namespace hobel::shell {

// Shows one sheet of a project. The wheel zooms, the middle button or the space bar with the
// left one moves the sheet. The left button selects and moves objects, the arrow keys move
// them. The canvas changes nothing itself: it asks, and is then shown what came of it.
class Canvas : public QWidget {
    Q_OBJECT
public:
    // Pixels. A movement of the mouse that is shorter means a click.
    static constexpr double kDragFrom = 4.0;

    explicit Canvas(QWidget* parent = nullptr);

    // A sheet that was shown before comes back as it was left. No selection means an empty
    // one.
    void show(proto::ViewPtr view, const doc::Id& sheet, const SelectionPtr& selection = {});
    const doc::Id& sheet() const { return m_scene.sheet; }

    const Camera& camera() const { return m_scene.camera; }
    void zoomBy(double factor); // around the middle
    void fitSheet();

    // False while the picture is an older one, moved to where the sheet is now.
    bool isSharp() const { return m_isSharp; }

    const proto::ViewPtr& view() const { return m_scene.view; }
    const IdSet& selection() const { return *m_scene.selection; }

    void selectAll(); // of this sheet
    void selectNone();
    void removeSelected();
    // Those of them that can be selected, instead of what is.
    void selectOnly(const IdSet& ids);
    // Leaves the picture as it is if all of the area is in it.
    void reveal(const geom::Bounds& area);
    // The same scale with this place in the middle, unless it is in the picture already.
    void show(geom::Vec2 place);
    // Under the pointer, or in the middle of the picture if it is somewhere else.
    geom::Vec2 placeToPut() const;
    void lookCloser(geom::Vec2 place);
    // Circles around places that the person is to look at. Gone when another sheet is shown.
    void setPlaces(std::vector<geom::Vec2> places);
    const std::vector<geom::Vec2>& places() const { return m_places; }
    // The selected objects of this sheet that can be changed.
    std::vector<doc::Id> selectedHere();
    // The same, and ends what the person is doing.
    std::vector<doc::Id> takeSelected();
    // Whether what is moved snaps to what is there. A held Ctrl means the other.
    void setSnapping(bool isSnapping) { m_isSnapping = isSnapping; }
    bool isSnapping() const { return m_isSnapping; }
    // Where it does so now.
    const std::optional<Snap>& snap() const { return m_snap; }
    // Ends what the person is doing. What the arrow keys have done so far stays, a drag that
    // is not finished does not.
    void leaveGesture();

    // With a tool the left button draws with it. Null to select and move again. What was being
    // drawn is given up.
    void setDrawTool(const DrawTool* tool, std::vector<double> numbers = {});
    // Null without a tool. What is being drawn stays when the keyboard goes elsewhere, as its
    // numbers can be typed.
    const Drawing* drawing() const { return m_drawing ? &*m_drawing : nullptr; }
    // The layer takes nothing if this is false.
    void setCanDraw(bool canDraw) { m_canDraw = canDraw; }
    void typeNumber(std::size_t field, std::optional<double> number);
    void takeBackNumber(std::size_t field, double shown);
    // These two for a tool that draws a text.
    void write(const Lettering& lettering);
    void setLetters(std::shared_ptr<const Letters> letters);
    // The left button is down, and what it is doing is not finished before released().
    bool isHeld() const { return m_isHeld; }
    // A drag, or the arrow keys, have changed something that nobody has been told of yet.
    bool isChanging() const;
    // Lets go of it where the mouse was last, for someone who cannot wait for the button.
    void letGo();
    void addPoint();
    void finishDrawing(); // if it is complete
    bool takeBackPoint(); // false if nothing is being drawn
    // Gives up what is being drawn, or the tool if there is nothing.
    void escapeDrawing();
    // About drawAsked(): it is there in this revision, or not at all.
    // Whether a refused one is there again, to be changed and drawn once more.
    bool drawn(int number, std::optional<std::int64_t> revision);
    // What drawn() would bring back, to do so later if there is no room for it now.
    std::optional<Drawing> sentDrawing(int number) const;
    bool bringBack(const Drawing& before); // whether there was room for it
    void forgetDrawn(); // nobody will say so any more
    void setGroup(std::optional<doc::Id> group); // see Drawing::setGroup()

    // While this is on, the left button says a place and selects and moves nothing. Not together
    // with a tool that draws. A place that snaps is one of what is there, if setSnapping() says
    // so, and a round one otherwise. One that does not is the very place of the pointer.
    void setPicking(bool isPicking, bool snaps = false);
    bool isPicking() const { return m_isPicking; }
    // What a click there would take away. Nothing to show nothing.
    void setPiece(std::optional<geom::Contour> piece);
    const std::optional<geom::Contour>& piece() const { return m_piece; }

    // While this is on, it is told where the pointer is, and the left button still selects and
    // moves. Only a click where setTakesClick() says so is told with picked() instead, unless
    // Shift is held.
    void setPointing(bool isPointing);
    void setTakesClick(bool takesClick); // where the pointer is
    // The next click belongs to one before it. So a double click is two, and Escape gives up the
    // one before with pickingLeft().
    void setHolding(bool isHolding) { m_isHolding = isHolding; }
    void pointAgain(); // something else may be under the pointer now
    void findLine();   // that a text goes along, in the view of now
    struct Marks {
        std::vector<geom::Contour> sides;
        std::optional<geom::Vec2> corner;
        friend bool operator==(const Marks&, const Marks&) = default;
    };
    void setMarks(Marks marks);
    const Marks& marks() const { return m_pointed; }
    // With a hand the left button and the keys are for it, and nothing is selected or moved
    // here. Null to do so again. Not together with a tool that draws, picks or points.
    void setHand(Hand* hand);
    void setSnap(const std::optional<Snap>& snap); // the mark
    void showCursor();                             // it can be another one now

    // The point that numbers about the selected objects refer to. It goes along with a drag.
    void setReference(std::optional<geom::Vec2> point);
    const std::optional<geom::Vec2>& reference() const { return m_reference; }
    // With a box around them they have handles, to turn and size them and to move that point.
    // Nothing for none. What is being pulled goes on as it began.
    void setBox(const std::optional<geom::Bounds>& box);
    const std::optional<geom::Bounds>& box() const { return m_box; }
    // Whether a size keeps the proportions. A held Shift means the other.
    void setProportional(bool isProportional) { m_isProportional = isProportional; }
    // The handles that show now, which is none while one is being pulled.
    std::optional<Handles> handles() const;
    // What it has come to so far. The point is where it would be.
    const std::optional<Pull>& pull() const { return m_pull; }
    std::optional<geom::Vec2> pulledPoint() const;

    const SheetIndex& index(); // of what is shown
    double reach() const;      // of the pointer, in mm
    // Whether what is selected moves by the arrow keys, also while what they did is being asked
    // for.
    bool isNudging() const { return m_gesture == Gesture::Nudge; }
    // Tells whether something is about to be selected. The arrow keys then also take hold of
    // nothing, and moveAsked() names nothing.
    void setAwaiting(std::function<bool()> isAwaiting) { m_isAwaiting = std::move(isAwaiting); }

    QSize sizeHint() const override { return {900, 600}; }

signals:
    void pointerMoved(hobel::geom::Vec2 point); // in mm
    void pointerLeft();
    void cameraChanged();
    void sharpened();

    // Around everything that belongs to one movement of the mouse or one held key.
    void gestureBegan();
    void gestureEnded();
    // Someone chose what is to be selected, also if it is what is selected already. Comes first.
    void chosen();
    void released(); // the left button, and what it did has been asked for
    void selectAsked(const std::vector<hobel::doc::Id>& ids); // instead of what is selected
    void moveAsked(const std::vector<hobel::doc::Id>& ids, hobel::geom::Vec2 by);
    void removeAsked(const std::vector<hobel::doc::Id>& ids);
    void pulled(); // pull() or pulledPoint() is another one, or there is none any more
    // The box is the one that was pulled at.
    void pullAsked(const std::vector<hobel::doc::Id>& ids, const hobel::shell::Pull& pull,
                   const hobel::geom::Bounds& box);
    void referenceAsked(hobel::geom::Vec2 point);

    // An object was double-clicked. The first click has selected it.
    void openAsked();

    void drawingChanged();
    void drawAsked(const hobel::shell::DrawCall& call, int number);
    void drawBlocked();                     // someone tried
    void textMissed();                      // a click where one is to go, before it is written
    void numberBegun(const QString& typed); // over the picture
    void drawingLeft();

    // The pointer is there, or what is there has changed. Exact, without snapping.
    void pointedAt(hobel::geom::Vec2 point);
    void pointedNowhere();
    void picked(hobel::geom::Vec2 point);
    void pickingLeft();

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    bool event(QEvent* event) override;

private:
    void take(const Frame& frame);
    // `before` and `now` are the travel of what is in the picture then and now.
    void paintFrame(QPainter& painter, const Frame& frame, const geom::Transform& before,
                    const geom::Transform& now) const;
    void paintHandles(QPainter& painter) const;
    void paintSelectionFrame(QPainter& painter) const;
    void paintPlaces(QPainter& painter) const;
    void paintDrawing(QPainter& painter) const;
    void paintReference(QPainter& painter) const;
    bool hasBoth() const;
    void setCamera(const Camera& camera);
    void changed(); // paint what there is and ask for a sharp picture

    enum class Gesture {
        None,
        Press, // the left button is down, and has not moved far enough to mean anything
        Frame, // around objects to select
        Move,  // of the selected objects
        Nudge, // of them with the arrow keys
        Pull   // at a handle
    };
    void press(const QMouseEvent& event);
    void drag(const QMouseEvent& event);
    void release(const QMouseEvent& event);
    void click();
    void takeFrame(QPointF to);
    void finishMove();
    void endGesture();
    void moveTo(QPointF to, bool isOther); // than setSnapping() says
    void setMoved(const geom::Transform& moved);
    void moveBy(geom::Vec2 by) { setMoved(geom::Transform::translation(by)); }
    geom::Transform takeMoved(); // from here on the view has it
    void pullTo(QPointF to, Qt::KeyboardModifiers held);
    void finishPull();
    bool pullKey(const QKeyEvent& event, bool isDown); // false if it means nothing for it
    bool nudge(const QKeyEvent& event); // false if there is nothing to move
    void ask(const std::vector<doc::Id>& ids);

    Drawing::Pointer pointAt(QPointF at, bool isOther); // what it snaps to
    void drawPress(const QMouseEvent& event);
    void drawTo(QPointF to, bool isOther);
    void drawRelease(const QMouseEvent& event);
    bool drawKey(const QKeyEvent& event); // false if it means nothing for it
    void drawingMoved();                  // paint and tell
    void pick(QPointF at, bool isOther = false);
    std::optional<Snap> snapFor(geom::Vec2 point, bool isOther); // if there is something
    void followCamera(const Camera& before);
    void forgetSent();

    Scene m_scene;
    // Where the other sheets were left.
    std::map<doc::Id, Camera> m_cameras;
    // Nobody has zoomed or moved yet, so the sheet stays fitted when the size changes.
    bool m_isFitted = true;
    bool m_isHeld = false;            // see isHeld()
    QPointF m_heldAt;                 // where the mouse was last while it is
    bool m_wasLetGo = false;          // by letGo(), so the release still to come is of nothing
    std::optional<QPointF> m_dragged; // from here
    Qt::MouseButton m_dragButton = Qt::NoButton;
    bool m_hasSpace = false;

    Gesture m_gesture = Gesture::None;
    struct {
        geom::Vec2 from;            // in mm, as the sheet can move meanwhile
        QPointF at;                 // the same on the canvas
        QPointF to;                 // where the pointer is now
        std::optional<doc::Id> hit; // the object there
        bool isMove = false;        // it moves the selected objects if it goes on
        bool isAdding = false;      // to what is selected
        std::optional<Handle> handle;
    } m_press;
    std::vector<doc::Id> m_moving;
    std::function<bool()> m_isAwaiting;
    IdSet m_held;                     // the same
    std::optional<geom::Vec2> m_grip; // the place on them that snaps, before they were moved
    std::optional<Snap> m_snap;
    bool m_isSnapping = true;
    QSet<int> m_arrows; // that are held
    // Whole tenths of a mm, as many steps of 0.1 do not add up to a round number.
    int m_nudgedX = 0;
    int m_nudgedY = 0;
    bool m_isOverSelected = false;

    std::optional<geom::Bounds> m_box;
    bool m_isProportional = false;
    std::optional<Handle> m_over;     // where the pointer is
    std::optional<Handles> m_pulling; // as they were when it began
    std::optional<Pull> m_pull;
    std::optional<geom::Vec2> m_pulledPoint;

    std::vector<geom::Vec2> m_places;

    std::optional<Drawing> m_drawing;
    bool m_canDraw = true;
    QPointF m_drawAt;                   // where the pointer is
    bool m_isDrawnOther = false;        // Ctrl was held there
    std::optional<QPointF> m_drawnFrom; // where the button went down that is still down
    bool m_isPulled = false;            // far enough for a drag since
    // What was drawn stays in sight until the picture has it.
    struct Sent {
        int number;
        std::optional<geom::Contour> outline;
        std::optional<PlacedLetters> letters;
        std::optional<std::int64_t> revision;
        std::optional<Drawing> ifRefused;
    };
    std::vector<Sent> m_sent;
    int m_lastSent = 0;

    Hand* m_hand = nullptr;

    bool m_isPicking = false;
    bool m_picksSnap = false;
    bool m_isPickOther = false; // Ctrl is held
    bool m_isPointing = false;
    bool m_takesClick = false;
    bool m_isHolding = false;
    bool m_wasTaken = false;          // the last click
    std::optional<QPointF> m_mouse;   // where the pointer is while it is over the canvas
    std::optional<QPointF> m_pointer; // while it is over the canvas and picks or points
    Marks m_pointed;
    std::optional<geom::Vec2> m_reference;
    std::optional<geom::Contour> m_piece;

    SheetIndex m_index;
    bool m_isIndexed = false; // it is made when it is needed
    // What travel was when the objects before these were selected no longer.
    geom::Transform m_travelBefore;
    geom::Transform m_settled; // the travel without what is being done now

    std::optional<Frame> m_objects;
    std::optional<Frame> m_marks;
    bool m_isSharp = false;
    FrameMaker m_maker;
};

} // namespace hobel::shell
