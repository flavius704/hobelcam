// SPDX-License-Identifier: EUPL-1.2
#include "shell/node_hand.h"

#include "shell/sheet_painter.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPolygonF>

#include <algorithm>
#include <cmath>
#include <utility>

namespace hobel::shell {
namespace {

using Kind = NodeEditor::Spot::Kind;
using geom::NodeType;
using geom::Vec2;

// In pixels.
constexpr double kNodeMark = 3.5; // half the side
constexpr double kStartMark = 5.0;
constexpr double kHandleMark = 3.0;
constexpr double kArrowFrom = 9.0;
constexpr double kArrow = 7.0;
constexpr double kBeyond = 12.0; // still painted that far outside
// Many nodes are painted all alike and at once, as painting each of them takes too long.
constexpr qsizetype kMostOneByOne = 3000;

constexpr QColor kNode(0, 70, 170);
constexpr QColor kStart(0, 140, 60);
constexpr QColor kChosen(235, 90, 0);
constexpr QColor kHandle(150, 0, 150);
constexpr int kFrameOpacity = 30; // of 255

constexpr int kTenths = 10; // in a mm

} // namespace

NodeHand::NodeHand(Canvas& canvas, InTurn inTurn, AfterOrders afterOrders, IsBehind isBehind)
    : m_canvas(canvas), m_inTurn(std::move(inTurn)), m_afterOrders(std::move(afterOrders)),
      m_isBehind(std::move(isBehind)) {
    m_canvas.setHand(this);
}

NodeHand::~NodeHand() {
    m_canvas.setHand(nullptr);
}

void NodeHand::take(proto::DrawablePtr object) {
    // What was pressed can have another number now, or be gone.
    if (m_editor.take(std::move(object)) && m_doing == Doing::Press && m_press->hadItsTurn)
        choosePressed(*m_press);
    if (m_pointer)
        look(*m_pointer);
    m_canvas.update();
}

void NodeHand::inTurn(std::function<void()> what) {
    leave();
    m_inTurn(std::move(what));
}

// ---- Edits

void NodeHand::showChange() {
    if (m_pointer)
        look(*m_pointer);
    m_canvas.update();
    emit changed();
}

void NodeHand::finish(const std::optional<NodeEdit>& edit) {
    showChange();
    if (edit)
        emit edited(*edit);
}

void NodeHand::carryOut(const std::optional<NodeEdit>& edit) {
    finish(edit);
    if (!edit)
        emit cameToNothing();
}

void NodeHand::act(NodeAction action) {
    std::optional<Vec2> pointer;
    if (m_pointer)
        pointer = m_canvas.camera().toSheet(*m_pointer);
    inTurn([this, action, pointer] {
        // A new node goes where the pointer was, if that is on the outline.
        if (action == NodeAction::Add && !m_editor.can(action) && pointer)
            addAt(*pointer);
        else
            carryOut(m_editor.act(action));
    });
}

void NodeHand::addAt(Vec2 point) {
    carryOut(m_editor.addAt(m_editor.spotAt(point, m_canvas.reach())));
}

void NodeHand::moveTo(std::optional<double> x, std::optional<double> y) {
    inTurn([this, x, y] {
        const auto from = m_editor.place();
        const auto edit = m_editor.moveTo(x, y);
        carryOut(edit);
        if (!edit && from && *from != Vec2{x.value_or(from->x), y.value_or(from->y)})
            emit notMoved();
    });
}

void NodeHand::removeChosen() {
    // What waits before it can still choose others.
    inTurn([this] {
        carryOut(m_editor.act(m_editor.chosenNodes() > 0 ? NodeAction::Remove
                                                         : NodeAction::RemoveSegments));
    });
}

void NodeHand::cut() {
    inTurn([this] {
        QJsonArray nodes;
        qint64 number = 0;
        for (const NodeEditor::Part& part : m_editor.parts())
            for (const bool isChosen : part.isNode) {
                if (isChosen)
                    nodes.append(number);
                ++number;
            }
        if (nodes.isEmpty())
            emit cameToNothing();
        else
            emit cutAsked(nodes);
    });
}

void NodeHand::selectAll() {
    leave();
    m_afterOrders([this] {
        m_editor.chooseAll();
        showChange();
    });
}

void NodeHand::selectNone() {
    leave();
    m_afterOrders([this] {
        m_editor.chooseNone();
        showChange();
    });
}

void NodeHand::removeSelected() {
    removeChosen();
}

// ---- The mouse

void NodeHand::look(QPointF at) {
    const auto over = m_editor.spotAt(m_canvas.camera().toSheet(at), m_canvas.reach());
    if (over == std::exchange(m_over, over))
        return;
    m_canvas.showCursor();
    m_canvas.update();
}

void NodeHand::press(const QMouseEvent& event) {
    // One whose release never came, or keys that are still held.
    leave();
    m_pointer = event.position();
    const Vec2 point = m_canvas.camera().toSheet(event.position());
    // A new one, as what the one before is to choose can still wait.
    m_press =
        std::make_shared<Press>(Press{.at = event.position(),
                                      .from = point,
                                      .spot = m_editor.spotAt(point, m_canvas.reach()),
                                      .isAdding = event.modifiers().testFlag(Qt::ShiftModifier),
                                      .wasUnknown = !m_editor.object()});
    m_doing = Doing::Press;
    emit began();
    m_afterOrders([this, press = m_press] {
        press->hadItsTurn = true;
        press->wasChosen = true; // unless it has to be chosen now
        choosePressed(*press);
        showChange();
    });
}

void NodeHand::choosePressed(Press& press) {
    press.spot = m_editor.spotAt(press.from, m_canvas.reach());
    if (press.spot.kind == Kind::None || m_editor.isChosen(press.spot))
        return;
    press.wasChosen = false;
    m_editor.choose(press.spot, press.isAdding);
}

void NodeHand::move(const QMouseEvent& event) {
    m_pointer = event.position();
    if (m_doing == Doing::Nothing || m_doing == Doing::Nudge)
        return look(event.position());
    m_isOther = event.modifiers().testFlag(Qt::ControlModifier);
    m_isAlone = event.modifiers().testFlag(Qt::ShiftModifier);
    if (m_doing == Doing::Press) {
        if (!isFarFromPress(event.position()))
            return;
        // It goes along once the picture has caught up, or once it is known what is there.
        if (!m_press->hadItsTurn && !m_editor.object())
            return;
        if (m_press->spot.kind != Kind::None && (m_isBehind() || !m_press->hadItsTurn))
            return;
        m_doing = m_editor.grab(m_press->spot, m_press->from) ? Doing::Drag : Doing::Frame;
        m_canvas.showCursor();
    }
    dragTo(event.position());
}

void NodeHand::dragTo(QPointF at) {
    m_to = at;
    if (m_doing == Doing::Drag && m_editor.isGrabbed()) {
        m_canvas.setSnap(
            dragGrabbed(m_canvas.camera().toSheet(at) - m_press->from, m_isOther, m_isAlone));
        emit changed();
    }
    m_canvas.update();
}

// By `way` from where it was. Returns what it snaps to.
std::optional<Snap> NodeHand::dragGrabbed(Vec2 way, bool isOther, bool isAlone) {
    const Vec2 to = m_editor.grip() + way;
    std::optional<Snap> snap;
    // The end of a handle is no place on the object.
    if (m_canvas.isSnapping() != isOther && !m_editor.isHandleGrabbed()) {
        const IdSet own{m_editor.object()->id};
        if (const auto node = m_editor.stillAt(to, m_canvas.reach()))
            snap = Snap{Snap::Kind::End, *node};
        else
            snap = m_canvas.index().snap(to, m_canvas.reach(), &own);
    }
    const double steps = m_canvas.camera().stepsPerMm();
    m_editor.dragTo(snap ? snap->point : Vec2{roundedTo(to.x, steps), roundedTo(to.y, steps)},
                    isAlone);
    return snap;
}

void NodeHand::release(const QMouseEvent& event) {
    if (m_doing == Doing::Nothing || m_doing == Doing::Nudge)
        return;
    if (m_doing == Doing::Press)
        move(event); // it can have waited until now
    if (m_doing != Doing::Press)
        dragTo(event.position());
    const Doing what = std::exchange(m_doing, Doing::Nothing);
    m_canvas.setSnap({});
    m_canvas.showCursor();
    done(what, event.position());
    emit ended();
}

void NodeHand::done(Doing what, QPointF at) {
    if (what == Doing::Press && !isFarFromPress(at))
        return click();
    if (what == Doing::Press) {
        // Where a node was seen that an edit on its way can change, a late drag could move another.
        if (!m_press->wasUnknown)
            return;
        // A frame only chooses. As an order it would take along an Undo that follows it.
        const bool canDrag =
            m_editor.object() ? m_editor.spotAt(m_press->from, m_canvas.reach()).kind != Kind::None
                              : !m_lateDrag.expired() || canBeNodeAt(m_press->from);
        if (canDrag)
            return dragLate(at);
    }
    if (what == Doing::Drag)
        return finish(m_editor.drop());
    geom::Bounds frame;
    frame.include(m_press->from);
    frame.include(m_canvas.camera().toSheet(at));
    m_afterOrders([this, frame, isAdding = m_press->isAdding] {
        m_editor.chooseIn(frame, isAdding);
        showChange();
    });
}

// The button is up before it was known what there is to drag. It is dragged when that is known.
void NodeHand::dragLate(QPointF at) {
    // One for all that wait: if the last is withdrawn, those before it still wait.
    auto waits = m_lateDrag.lock();
    if (!waits)
        waits = std::make_shared<int>();
    m_lateDrag = waits;
    inTurn([this, waits, press = m_press, end = m_canvas.camera().toSheet(at), isOther = m_isOther,
            isAlone = m_isAlone] {
        choosePressed(*press);
        if (m_editor.grab(press->spot, press->from)) {
            dragGrabbed(end - press->from, isOther, isAlone);
            return carryOut(m_editor.drop());
        }
        geom::Bounds frame;
        frame.include(press->from);
        frame.include(end);
        m_editor.chooseIn(frame, press->isAdding);
        carryOut({});
    });
}

bool NodeHand::isFarFromPress(QPointF at) const {
    const QPointF way = at - m_press->at;
    return std::hypot(way.x(), way.y()) >= Canvas::kDragFrom;
}

// By the outline that is shown, before the nodes themselves are known.
bool NodeHand::canBeNodeAt(Vec2 place) const {
    const std::vector<doc::Id> selected = m_canvas.selectedHere();
    if (selected.size() != 1)
        return false;
    const auto shown = m_canvas.index().objects({selected.front()});
    if (shown.empty())
        return false;
    NodeEditor outline;
    outline.take(shown.front().drawable);
    return outline.spotAt(place, m_canvas.reach()).kind != Kind::None;
}

void NodeHand::click() {
    // Something else that is there is edited next.
    const auto takesAnother = [this](const Press& press) {
        if (press.isAdding)
            return false;
        const auto hit = m_canvas.index().at(press.from, m_canvas.reach());
        if (!hit || (!m_editor.object() && m_canvas.selectedHere() == std::vector{*hit}))
            return false;
        m_canvas.selectOnly({*hit});
        return true;
    };
    const bool isKnown = m_editor.object() != nullptr;
    // A node goes before any outline. As long as the nodes are not known, the click waits only if
    // one of them can be there: taking another object drops all clicks that wait.
    const bool isNoneThere =
        isKnown ? m_press->spot.kind == Kind::None : !canBeNodeAt(m_press->from);
    if (isNoneThere && takesAnother(*m_press))
        return;
    m_afterOrders([this, press = m_press, isKnown, takesAnother] {
        const NodeEditor::Spot spot = m_editor.spotAt(press->from, m_canvas.reach());
        if (spot.kind == Kind::None) {
            if (!isKnown && takesAnother(*press))
                return;
            if (!press->isAdding)
                m_editor.chooseNone();
        } else if (press->wasChosen) {
            // Not before, as all of them could have been dragged. With Shift this one goes.
            m_editor.choose(spot, press->isAdding);
        }
        showChange();
    });
}

void NodeHand::doubleClick(const QMouseEvent& event) {
    const Vec2 point = m_canvas.camera().toSheet(event.position());
    if (m_editor.spotAt(point, m_canvas.reach()).kind != Kind::Segment)
        return press(event);
    inTurn([this, point] { addAt(point); });
}

void NodeHand::pointerLeft() {
    m_pointer.reset();
    m_over = {};
    m_canvas.update();
}

void NodeHand::leave() {
    const Doing what = std::exchange(m_doing, Doing::Nothing);
    if (what == Doing::Nothing)
        return;
    m_arrows.clear();
    m_canvas.setSnap({});
    m_canvas.showCursor();
    if (what == Doing::Nudge) {
        finish(m_editor.drop());
    } else {
        m_editor.letGo();
        showChange();
    }
    emit ended();
}

// ---- The keyboard

bool NodeHand::keyPress(const QKeyEvent& event) {
    const bool isDragging = m_doing == Doing::Drag;
    switch (event.key()) {
    case Qt::Key_Escape:
        if (m_doing != Doing::Nothing) {
            // Also what the arrow keys did.
            m_editor.letGo();
            m_doing = Doing::Drag;
            leave();
        } else if (m_editor.chosenNodes() + m_editor.chosenSegments() > 0) {
            selectNone();
        } else {
            emit left();
        }
        return true;
    case Qt::Key_Control:
    case Qt::Key_Shift:
        if (!isDragging)
            return false;
        (event.key() == Qt::Key_Shift ? m_isAlone : m_isOther) = true;
        dragTo(m_to);
        return true;
    case Qt::Key_Left:
    case Qt::Key_Right:
    case Qt::Key_Up:
    case Qt::Key_Down:
        nudge(event);
        return true;
    case Qt::Key_Backspace:
        removeChosen();
        return true;
    default:
        break;
    }
    // Those are for the menus.
    if (event.modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))
        return false;
    if (event.key() == Qt::Key_C) {
        cut();
        return true;
    }
    for (std::size_t i = 0; i < kNodeActions; ++i) {
        const auto action = static_cast<NodeAction>(i);
        if (event.key() != keyOf(action))
            continue;
        if (!event.isAutoRepeat())
            act(action);
        return true;
    }
    return false;
}

bool NodeHand::keyRelease(const QKeyEvent& event) {
    if (event.isAutoRepeat())
        return false;
    if (m_doing == Doing::Nudge && m_arrows.remove(event.key())) {
        if (m_arrows.isEmpty())
            leave();
        return true;
    }
    if (m_doing != Doing::Drag || (event.key() != Qt::Key_Control && event.key() != Qt::Key_Shift))
        return false;
    (event.key() == Qt::Key_Shift ? m_isAlone : m_isOther) = false;
    dragTo(m_to);
    return true;
}

void NodeHand::nudge(const QKeyEvent& event) {
    int tenths = kTenths;
    if (event.modifiers() & (Qt::ControlModifier | Qt::AltModifier))
        tenths = 1;
    else if (event.modifiers() & Qt::ShiftModifier)
        tenths = 10 * kTenths;
    int x = 0;
    int y = 0;
    if (event.key() == Qt::Key_Left || event.key() == Qt::Key_Right)
        x = event.key() == Qt::Key_Left ? -tenths : tenths;
    else
        y = event.key() == Qt::Key_Down ? -tenths : tenths;
    if (m_doing == Doing::Nothing) {
        if (m_isBehind()) {
            // The nodes are not known yet, as after an Undo.
            return inTurn([this, by = Vec2{double(x) / kTenths, double(y) / kTenths}] {
                if (!m_editor.grabChosen())
                    return carryOut({});
                m_editor.dragTo(by, false);
                carryOut(m_editor.drop());
            });
        }
        if (!m_editor.grabChosen())
            return;
        m_doing = Doing::Nudge;
        emit began();
        m_nudgedX = 0;
        m_nudgedY = 0;
    }
    if (m_doing != Doing::Nudge)
        return; // the mouse has them
    m_arrows.insert(event.key());
    m_nudgedX += x;
    m_nudgedY += y;
    m_editor.dragTo({double(m_nudgedX) / kTenths, double(m_nudgedY) / kTenths}, false);
    m_canvas.update();
    emit changed();
}

// ---- The picture

Qt::CursorShape NodeHand::cursor() const {
    if (m_doing == Doing::Drag)
        return Qt::SizeAllCursor;
    if (m_doing == Doing::Nothing && m_over.kind != Kind::None)
        return m_over.kind == Kind::Segment ? Qt::PointingHandCursor : Qt::SizeAllCursor;
    return Qt::CrossCursor;
}

void NodeHand::paint(QPainter& painter) const {
    if (m_editor.object()) {
        painter.save();
        painter.setRenderHint(QPainter::Antialiasing);
        paintSegments(painter);
        paintHandles(painter);
        paintNodes(painter);
        painter.restore();
    }
    if (m_doing != Doing::Frame)
        return;
    QColor inside = kChosen;
    inside.setAlpha(kFrameOpacity);
    painter.setPen(QPen(kChosen, 1.0));
    painter.setBrush(inside);
    painter.drawRect(QRectF(m_canvas.camera().toCanvas(m_press->from), m_to).normalized());
}

void NodeHand::paintSegments(QPainter& painter) const {
    const Camera& camera = m_canvas.camera();
    for (const NodeEditor::Part& part : m_editor.parts()) {
        // The picture still has it as it was.
        if (part.isDragged)
            paintOutline(painter, camera, part.contour, kNode);
        for (std::size_t i = 0; i < part.isSegment.size(); ++i) {
            if (!part.isSegment[i])
                continue;
            const QRectF box(camera.toCanvas({part.bounds[i].min.x, part.bounds[i].max.y}),
                             camera.toCanvas({part.bounds[i].max.x, part.bounds[i].min.y}));
            // One that is level has no height, and that would not count as meeting anything.
            if (!box.adjusted(-1, -1, 1, 1).intersects(m_canvas.rect()))
                continue;
            if (const auto one = geom::Contour::fromSegments({part.contour.segments()[i]}, false))
                paintOutline(painter, camera, *one, kChosen);
        }
    }
}

void NodeHand::paintHandles(QPainter& painter) const {
    const Camera& camera = m_canvas.camera();
    painter.setPen(QPen(kHandle, 1.0));
    painter.setBrush(kHandle);
    for (const NodeEditor::Part& part : m_editor.parts())
        for (std::size_t i = 0; i < part.nodes.size(); ++i) {
            const geom::Node& node = part.nodes[i];
            const auto [isIn, isOut] = NodeEditor::showsHandles(part, i);
            for (const auto& handle :
                 {isIn ? node.in : std::nullopt, isOut ? node.out : std::nullopt}) {
                if (!handle)
                    continue;
                const QPointF end = camera.toCanvas(*handle);
                painter.drawLine(camera.toCanvas(node.at), end);
                painter.drawEllipse(end, kHandleMark, kHandleMark);
            }
        }
}

void NodeHand::paintNodes(QPainter& painter) const {
    const Camera& camera = m_canvas.camera();
    const QRectF visible = QRectF(m_canvas.rect()).adjusted(-kBeyond, -kBeyond, kBeyond, kBeyond);
    struct Mark {
        QPointF at;
        NodeType type;
        bool isChosen;
        bool isStart;
    };
    std::vector<Mark> marks;
    for (const NodeEditor::Part& part : m_editor.parts())
        for (std::size_t i = 0; i < part.nodes.size(); ++i)
            if (const QPointF at = camera.toCanvas(part.nodes[i].at); visible.contains(at))
                marks.push_back({at, part.nodes[i].type, part.isNode[i], i == 0});
    const bool isEach = std::ssize(marks) <= kMostOneByOne;
    if (!isEach) {
        QPolygonF points;
        for (const Mark& mark : marks)
            points << mark.at;
        painter.setPen(QPen(kNode, 2.0 * kNodeMark, Qt::SolidLine, Qt::SquareCap));
        painter.drawPoints(points);
    }
    const auto paintMark = [&](const Mark& mark) {
        const double size = mark.isStart ? kStartMark : kNodeMark;
        painter.setPen(QPen(mark.isStart ? kStart : kNode, 1.5));
        painter.setBrush(mark.isChosen ? kChosen : QColor(Qt::white));
        const QRectF box(mark.at - QPointF(size, size), mark.at + QPointF(size, size));
        if (mark.type == NodeType::Smooth)
            painter.drawEllipse(box);
        else if (mark.type == NodeType::Symmetric)
            painter.drawPolygon(QPolygonF({{box.center().x(), box.top() - 1.0},
                                           {box.right() + 1.0, box.center().y()},
                                           {box.center().x(), box.bottom() + 1.0},
                                           {box.left() - 1.0, box.center().y()}}));
        else
            painter.drawRect(box);
    };
    // The chosen ones above the others, wherever they lie on each other.
    for (const bool isChosen : {false, true})
        for (const Mark& mark : marks)
            if (mark.isChosen == isChosen && (isEach || mark.isChosen || mark.isStart))
                paintMark(mark);
    // Which way each contour goes.
    painter.setPen(Qt::NoPen);
    painter.setBrush(kStart);
    for (const NodeEditor::Part& part : m_editor.parts()) {
        const QPointF from = camera.toCanvas(part.nodes.front().at);
        if (!visible.contains(from))
            continue;
        const Vec2 along = part.contour.segments().front().startDirection();
        const QPointF way(along.x, -along.y);
        const QPointF side(-way.y(), way.x());
        const QPointF foot = from + kArrowFrom * way;
        painter.drawPolygon(QPolygonF(
            {foot + 0.6 * kArrow * side, foot + kArrow * way, foot - 0.6 * kArrow * side}));
    }
}

} // namespace hobel::shell
