// SPDX-License-Identifier: EUPL-1.2
#include "shell/node_panel.h"

#include "shell/camera.h"
#include "shell/number_line.h"
#include "shell/number_text.h"

#include <QHBoxLayout>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

namespace hobel::shell {
namespace {

// The number itself is kept as it is. This many steps in a mm are more than a machine can do.
constexpr double kShownPerMm = 1000.0;
constexpr int kNumberWidth = 80; // pixels

QString text(const char* latin1) {
    return QString::fromLatin1(latin1);
}

QString shown(double value) {
    return numberText(roundedTo(value, kShownPerMm) + 0.0);
}

} // namespace

NodePanel::NodePanel(QWidget* parent)
    : QFrame(parent), m_x(new NumberLine), m_y(new NumberLine), m_hint(new QLabel) {
    setFrameShape(QFrame::StyledPanel);
    setAutoFillBackground(true);
    auto* name = new QLabel(tr("Nodes"));
    QFont bold = name->font();
    bold.setBold(true);
    name->setFont(bold);
    m_hint->setObjectName(text("hint"));
    m_hint->setTextFormat(Qt::PlainText);
    m_hint->setWordWrap(true);
    auto* close = new QPushButton(tr("Close"));
    close->setFocusPolicy(Qt::TabFocus);
    connect(close, &QPushButton::clicked, this, &NodePanel::closed);
    auto* top = new QHBoxLayout;
    top->addWidget(name);
    top->addSpacing(8);
    top->addWidget(m_hint, 1);
    top->addWidget(close);

    auto* row = new QHBoxLayout;
    row->setSpacing(2);
    const auto button = [&](const char* id, const QString& title, const QString& tip, int key) {
        auto* made = new QToolButton;
        made->setObjectName(text(id));
        made->setText(title);
        made->setToolTip(
            text("%1 (%2)").arg(tip, QKeySequence(key).toString(QKeySequence::NativeText)));
        // A click leaves the keyboard over the picture.
        made->setFocusPolicy(Qt::TabFocus);
        row->addWidget(made);
        return made;
    };
    const auto action = [&](NodeAction what, const char* id, const QString& title,
                            const QString& tip) {
        auto* made = button(id, title, tip, keyOf(what));
        connect(made, &QToolButton::clicked, this, [this, what] { emit asked(what); });
        m_actions[static_cast<std::size_t>(what)] = made;
    };
    action(NodeAction::Line, "line", tr("Line"), tr("Make the chosen segments straight."));
    action(NodeAction::Arc, "arc", tr("Arc"),
           tr("Make the chosen curves arcs. A line becomes one when it is dragged."));
    action(NodeAction::Curve, "curve", tr("Curve"),
           tr("Make the chosen segments curves with handles."));
    row->addSpacing(10);
    action(NodeAction::Corner, "corner", tr("Corner"), tr("Make the chosen nodes corners."));
    action(NodeAction::Smooth, "smooth", tr("Smooth"),
           tr("Let the outline go on in the same direction at the chosen nodes."));
    action(NodeAction::Symmetric, "symmetric", tr("Symmetric"),
           tr("Make the chosen nodes smooth, with handles of the same length."));
    row->addSpacing(10);
    action(NodeAction::Add, "add", tr("Add"),
           tr("Add a node in the middle of the chosen segment, or where the pointer is."));
    action(NodeAction::Remove, "remove", tr("Remove"),
           tr("Remove the chosen nodes and keep the shape as far as it goes."));
    action(NodeAction::RemoveSegments, "removeSegments", tr("Remove Segment"),
           tr("Remove the chosen segments and keep their nodes."));
    m_cut = button("cut", tr("Cut"), tr("Cut the outline at the chosen nodes."), Qt::Key_C);
    connect(m_cut, &QToolButton::clicked, this, &NodePanel::cutAsked);
    action(NodeAction::Start, "start", tr("Make Start Node"),
           tr("Let the outline start at the chosen node. An open one can only start at an end."));
    action(NodeAction::Reverse, "reverse", tr("Reverse"),
           tr("Let the outline go the other way round."));
    row->addSpacing(10);
    const auto number = [&](NumberLine* line, const char* id, const QString& title) {
        line->setObjectName(text(id));
        line->setMaximumWidth(kNumberWidth);
        auto* label = new QLabel(title);
        label->setBuddy(line);
        row->addWidget(label);
        row->addWidget(line);
        connect(line, &NumberLine::returnPressed, this, &NodePanel::askMove);
    };
    number(m_x, "x", tr("X:"));
    number(m_y, "y", tr("Y:"));
    row->addWidget(new QLabel(tr("mm")));
    row->addStretch();
    auto* all = new QVBoxLayout(this);
    all->addLayout(top);
    all->addLayout(row);
}

void NodePanel::refresh(const NodeEditor& editor, const QString& why) {
    // Otherwise Qt would pass the keyboard on to whatever comes next.
    const auto enable = [this](QWidget* widget, bool isEnabled) {
        if (!isEnabled && widget->hasFocus())
            emit keyboardLeft();
        widget->setEnabled(isEnabled);
    };
    for (std::size_t i = 0; i < kNodeActions; ++i)
        // While something is dragged they stay as they were, instead of flickering.
        if (!editor.isGrabbed())
            enable(m_actions[i], editor.can(static_cast<NodeAction>(i)));
    enable(m_cut, editor.chosenNodes() > 0);
    const auto place = editor.place();
    // What a person is typing for a node that has not moved stays.
    const bool isElsewhere = place != m_place || !place;
    m_place = place;
    if (isElsewhere)
        showPlace();
    enable(m_x, place.has_value());
    enable(m_y, place.has_value());

    const auto nodes = static_cast<int>(editor.chosenNodes());
    const auto segments = static_cast<int>(editor.chosenSegments());
    if (!editor.object())
        m_hint->setText(why);
    else if (nodes > 0 && segments > 0)
        m_hint->setText(
            tr("%1 and %2 chosen.")
                .arg(tr("%n node(s)", nullptr, nodes), tr("%n segment(s)", nullptr, segments)));
    else if (nodes > 0)
        m_hint->setText(
            tr("%n node(s) chosen. Drag them, or move them with the arrow keys.", nullptr, nodes));
    else if (segments > 0)
        m_hint->setText(
            tr("%n segment(s) chosen. Drag one to bend it, or press Delete to remove it.", nullptr,
               segments));
    else
        m_hint->setText(tr("Click a node or a segment, or drag a frame around nodes. A double "
                           "click on the outline adds a node."));
}

void NodePanel::showPlace() {
    m_x->showText(m_place ? shown(m_place->x) : QString());
    m_y->showText(m_place ? shown(m_place->y) : QString());
}

void NodePanel::takeBack() {
    showPlace();
    m_hint->setText(tr("The node cannot go there."));
}

void NodePanel::askMove() {
    if (!m_place)
        return;
    // A number that was not changed stays exactly as it is, however it is shown.
    const bool isX = m_x->text() != shown(m_place->x);
    const bool isY = m_y->text() != shown(m_place->y);
    const auto x = isX ? readNumber(m_x->text()) : std::nullopt;
    const auto y = isY ? readNumber(m_y->text()) : std::nullopt;
    if ((isX && !x) || (isY && !y)) {
        m_hint->setText(tr("Type a number for both X and Y."));
        return;
    }
    emit moveAsked(x, y);
}

void NodePanel::keyPressEvent(QKeyEvent* event) {
    if (event->key() != Qt::Key_Escape)
        return QFrame::keyPressEvent(event);
    m_place.reset(); // so that the numbers there are shown again instead of what was typed
    emit escaped();
}

} // namespace hobel::shell
