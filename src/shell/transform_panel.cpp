// SPDX-License-Identifier: EUPL-1.2
#include "shell/transform_panel.h"

#include "doc/document.h"
#include "shell/camera.h"
#include "shell/number_line.h"
#include "shell/number_text.h"

#include <QCheckBox>
#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <span>
#include <utility>

namespace hobel::shell {
namespace {

// The number itself is kept as it is. This many steps in a mm are more than a machine can do.
constexpr double kShownPerMm = 1000.0;
constexpr double kPercent = 100.0;
constexpr int kNumberWidth = 80; // pixels
constexpr int kAnchorSide = 20;

using Unit = PathField::Unit;
using Range = PathField::Range;

enum Place : std::size_t { ToX, ToY, ByX, ByY, Angle, Width, Height, SlantX, SlantY };

constexpr PathField number(const char* name, const char* label, const char* tip, Unit unit,
                           Range range, double most = 0.0) {
    return {.kind = PathField::Kind::Number,
            .name = name,
            .argument = nullptr,
            .label = label,
            .tip = tip,
            .unit = unit,
            .range = range,
            .least = -most,
            .most = most};
}

// In the order of Place.
constexpr PathField kFields[] = {
    number("toX", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Move to X:"),
           QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                             "Where the reference point is, and where it is to go."),
           Unit::None, Range::Any),
    number("toY", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Y:"),
           QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                             "Where the reference point is, and where it is to go."),
           Unit::Millimetres, Range::Any),
    number("byX", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Move by X:"),
           QT_TRANSLATE_NOOP("hobel::shell::PathTool", "To the right, or to the left below 0."),
           Unit::None, Range::Any),
    number("byY", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Y:"),
           QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Upwards, or downwards below 0."),
           Unit::Millimetres, Range::Any),
    number("angle", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Turn by:"),
           QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Below 0 it turns the other way."),
           Unit::Degrees, Range::Between, 360.0),
    number("width", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Width:"), nullptr, Unit::None,
           Range::Positive),
    number("height", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Height:"), nullptr, Unit::None,
           Range::Positive),
    number("slantX", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Slant to the right:"),
           QT_TRANSLATE_NOOP("hobel::shell::PathTool", "How far vertical lines lean."),
           Unit::Degrees, Range::Between, 85.0),
    number("slantY", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "upwards:"),
           QT_TRANSLATE_NOOP("hobel::shell::PathTool", "How far horizontal lines lean."),
           Unit::Degrees, Range::Between, 85.0),
};

// What each needs, by TransformOrder::Kind.
constexpr std::size_t kNone[] = {std::size_t(-1)};
constexpr std::size_t kTo[] = {ToX, ToY};
constexpr std::size_t kBy[] = {ByX, ByY};
constexpr std::size_t kAngle[] = {Angle};
constexpr std::size_t kSize[] = {Width, Height};
constexpr std::size_t kSlant[] = {SlantX, SlantY};

std::span<const std::size_t> partsOf(TransformOrder::Kind kind) {
    using Kind = TransformOrder::Kind;
    switch (kind) {
    case Kind::MoveTo:
        return kTo;
    case Kind::MoveBy:
    case Kind::CopyBy:
        return kBy;
    case Kind::Turn:
        return kAngle;
    case Kind::Size:
        return kSize;
    case Kind::Slant:
        return kSlant;
    case Kind::MirrorSides:
    case Kind::MirrorHeights:
        break;
    }
    return std::span(kNone).first(0);
}

TransformOrder::Kind kindOf(std::size_t part) {
    using Kind = TransformOrder::Kind;
    for (const Kind kind : {Kind::MoveTo, Kind::MoveBy, Kind::Turn, Kind::Size})
        if (const auto parts = partsOf(kind); std::ranges::find(parts, part) != parts.end())
            return kind;
    return Kind::Slant;
}

// These show how it is. The others are about a change, and stay for the next time.
bool showsWhatIs(std::size_t part) {
    return part == ToX || part == ToY || part == Width || part == Height;
}

QString text(const char* latin1) {
    return QString::fromLatin1(latin1);
}

QString shown(double value) {
    return numberText(roundedTo(value, kShownPerMm) + 0.0);
}

QString setting(const char* name) {
    return text("transformTool/") + text(name);
}

} // namespace

TransformPanel::TransformPanel(const Transformer& transformer, QWidget* parent)
    : QFrame(parent), m_transformer(transformer), m_pick(new QPushButton(tr("Pick"))),
      m_unit(new QComboBox), m_direction(new QComboBox),
      m_isProportional(new QCheckBox(tr("Keep proportions"))), m_hint(new QLabel) {
    setFrameShape(QFrame::StyledPanel);
    setAutoFillBackground(true);
    auto* name = new QLabel(tr("Transform"));
    QFont bold = name->font();
    bold.setBold(true);
    name->setFont(bold);

    const QString places[] = {tr("Lower left corner"),
                              tr("Middle of the lower side"),
                              tr("Lower right corner"),
                              tr("Middle of the left side"),
                              tr("Centre"),
                              tr("Middle of the right side"),
                              tr("Upper left corner"),
                              tr("Middle of the upper side"),
                              tr("Upper right corner")};
    auto* grid = new QGridLayout;
    grid->setSpacing(1);
    for (int i = 0; i < kAnchors; ++i) {
        const auto place = static_cast<std::size_t>(i);
        auto* button = new QToolButton;
        button->setObjectName(text("anchor%1").arg(i));
        button->setCheckable(true);
        button->setFixedSize(kAnchorSide, kAnchorSide);
        button->setFocusPolicy(Qt::TabFocus);
        button->setToolTip(tr("Reference point: %1").arg(places[place]));
        button->setAccessibleName(places[place]);
        grid->addWidget(button, 2 - i / 3, i % 3);
        connect(button, &QToolButton::clicked, this, [this, i] {
            QSettings().setValue(setting("anchor"), i);
            emit anchorAsked(static_cast<Anchor>(i));
        });
        m_anchors[place] = button;
    }
    m_pick->setObjectName(text("pick"));
    m_pick->setCheckable(true);
    m_pick->setToolTip(tr("Click the reference point in the picture."));
    connect(m_pick, &QPushButton::clicked, this, &TransformPanel::pickAsked);
    auto* about = new QHBoxLayout;
    about->addLayout(grid);
    about->addWidget(m_pick);
    auto* left = new QVBoxLayout;
    left->addWidget(name);
    left->addLayout(about);
    left->addStretch();

    m_hint->setObjectName(text("hint"));
    m_hint->setTextFormat(Qt::PlainText);
    m_hint->setWordWrap(true);
    auto* close = new QPushButton(tr("Close"));
    auto* top = new QHBoxLayout;
    top->addWidget(m_hint, 1);
    top->addWidget(close);

    auto* moves = new QHBoxLayout;
    add(ToX, *moves);
    add(ToY, *moves);
    addButton(Kind::MoveTo, tr("Move There"), "moveTo", *moves);
    add(ByX, *moves);
    add(ByY, *moves);
    addButton(Kind::MoveBy, tr("Move"), "moveBy", *moves);
    addButton(Kind::CopyBy, tr("Copy and Move"), "copyBy", *moves)
        ->setToolTip(tr("Move a copy and select it. Once more makes a row of them."));
    moves->addStretch();

    auto* sizes = new QHBoxLayout;
    add(Width, *sizes);
    add(Height, *sizes);
    m_unit->setObjectName(text("unit"));
    m_unit->addItems({tr("mm"), tr("%")});
    m_unit->setCurrentIndex(QSettings().value(setting("percent"), false).toBool() ? 1 : 0);
    sizes->addWidget(m_unit);
    m_isProportional->setObjectName(text("proportional"));
    m_isProportional->setChecked(QSettings().value(setting("proportional"), true).toBool());
    sizes->addWidget(m_isProportional);
    addButton(Kind::Size, tr("Resize"), "resize", *sizes);
    addButton(Kind::MirrorSides, tr("Mirror \u2194"), "mirrorSides", *sizes)
        ->setToolTip(tr("Swap left and right."));
    addButton(Kind::MirrorHeights, tr("Mirror \u2195"), "mirrorHeights", *sizes)
        ->setToolTip(tr("Swap top and bottom."));
    sizes->addStretch();

    auto* turns = new QHBoxLayout;
    add(Angle, *turns);
    m_direction->setObjectName(text("direction"));
    m_direction->setAccessibleName(tr("Direction"));
    m_direction->addItems({tr("counter-clockwise"), tr("clockwise")});
    m_direction->setCurrentIndex(QSettings().value(setting("clockwise"), false).toBool() ? 1 : 0);
    turns->addWidget(m_direction);
    addButton(Kind::Turn, tr("Turn"), "turn", *turns);
    add(SlantX, *turns);
    add(SlantY, *turns);
    addButton(Kind::Slant, tr("Slant"), "slant", *turns);
    turns->addStretch();

    auto* right = new QVBoxLayout;
    right->addLayout(top);
    right->addLayout(moves);
    right->addLayout(sizes);
    right->addLayout(turns);
    auto* all = new QHBoxLayout(this);
    all->addLayout(left);
    all->addSpacing(8);
    all->addLayout(right, 1);

    // A click leaves the keyboard where it is, over the picture or in a number.
    for (QPushButton* button : {m_pick, close})
        button->setFocusPolicy(Qt::TabFocus);
    connect(close, &QPushButton::clicked, this, &TransformPanel::closed);
    connect(m_unit, &QComboBox::currentIndexChanged, this, [this](int index) {
        QSettings().setValue(setting("percent"), index == 1);
        for (const std::size_t part : {Width, Height})
            m_parts[part].state = State::Shown;
        refresh(false);
    });
    connect(m_direction, &QComboBox::currentIndexChanged, this, [this](int index) {
        QSettings().setValue(setting("clockwise"), index == 1);
        look();
    });
    connect(m_isProportional, &QCheckBox::toggled, this, [this](bool isChecked) {
        QSettings().setValue(setting("proportional"), isChecked);
        emit proportionalChanged(isChecked);
        // Only one of them counts from now on, and the other one has to say so.
        if (isChecked && m_parts[Width].state == State::Typed)
            m_parts[Height].state = State::Shown;
        else if (isChecked && m_parts[Height].state == State::Typed)
            m_parts[Width].state = State::Shown;
        showOther();
        look();
    });
    m_parts[ByX].line->showText(shown(0.0));
    m_parts[ByY].line->showText(shown(0.0));
    m_parts[SlantX].line->showText(shown(0.0));
    m_parts[SlantY].line->showText(shown(0.0));
    m_parts[Angle].line->showText(numberText(QSettings().value(setting("angle"), 90.0).toDouble()));
    refresh(true);
}

Anchor TransformPanel::remembered() {
    constexpr int kCentre = static_cast<int>(Anchor::Centre);
    const int last = QSettings().value(setting("anchor"), kCentre).toInt();
    return static_cast<Anchor>(last >= 0 && last < kAnchors ? last : kCentre);
}

QString TransformPanel::whyTooFar() {
    return tr("That is too far away. Coordinates reach to %1 mm.")
        .arg(numberText(doc::kLargestCoordinate));
}

void TransformPanel::add(std::size_t part, QBoxLayout& row) {
    const PathField& field = kFields[part];
    auto* line = new NumberLine;
    line->setObjectName(text(field.name));
    line->setMaximumWidth(kNumberWidth);
    if (field.tip)
        line->setToolTip(toolText(field.tip));
    auto* label = new QLabel(toolText(field.label));
    label->setBuddy(line);
    row.addWidget(label);
    row.addWidget(line);
    if (const QString unit = unitOf(field); !unit.isEmpty())
        row.addWidget(new QLabel(unit));
    connect(line, &NumberLine::textChanged, this, [this, part] { typed(part); });
    connect(line, &NumberLine::returnPressed, this, [this, part] { ask(kindOf(part)); });
    m_parts[part] = {&field, line};
}

QPushButton* TransformPanel::addButton(Kind kind, const QString& title, const char* name,
                                       QBoxLayout& row) {
    auto* button = new QPushButton(title);
    button->setObjectName(text(name));
    button->setFocusPolicy(Qt::TabFocus);
    connect(button, &QPushButton::clicked, this, [this, kind] { ask(kind); });
    row.addWidget(button);
    row.addSpacing(12);
    m_buttons[static_cast<std::size_t>(kind)] = button;
    return button;
}

void TransformPanel::setFocusToFirst() {
    m_parts[ToX].line->setFocus();
    m_parts[ToX].line->selectAll();
}

void TransformPanel::setPicking(bool isPicking) {
    m_pick->setChecked(isPicking);
    look();
}

bool TransformPanel::isProportional() const {
    return m_isProportional->isChecked();
}

void TransformPanel::follow(const std::optional<Pull>& pull,
                            const std::optional<geom::Vec2>& point) {
    if (!pull && !point) {
        if (const auto before = std::exchange(m_before, std::nullopt)) {
            m_parts[Angle].line->showText(before->texts[Angle]);
            // What was typed is still about what is so if nothing came of it.
            const bool isAsBefore =
                before->point == m_transformer.point() && before->box == m_transformer.box();
            for (const std::size_t part : {ToX, ToY, Width, Height}) {
                if (!isAsBefore || before->states[part] != State::Typed)
                    continue;
                m_parts[part].state = State::Typed;
                m_parts[part].line->showText(before->texts[part]);
            }
        }
        return refresh(false);
    }
    if (!m_before) {
        m_before = Before{m_transformer.box(), m_transformer.point(), {}, {}};
        for (std::size_t i = 0; i < m_parts.size(); ++i) {
            m_before->states[i] = m_parts[i].state;
            m_before->texts[i] = m_parts[i].line->text();
        }
    }
    const auto show = [&](std::size_t part, double value) {
        // What was typed there was about what is no longer so.
        m_parts[part].state = State::Shown;
        m_parts[part].line->showText(shown(value));
    };
    if (pull && pull->kind == Pull::Kind::Turn) {
        // Its size and place change with that too, but only once it is turned.
        for (const std::size_t part : {ToX, ToY, Width, Height})
            if (const auto value = shownValue(part); value && m_parts[part].state == State::Typed)
                show(part, *value);
        showOther();
        m_parts[Angle].line->showText(shown(isClockwise() ? -pull->angle : pull->angle));
        look();
        return m_hint->setText(tr("With Shift it turns in steps of 15 degrees."));
    }
    if (pull) {
        const bool isPercent = m_unit->currentIndex() == 1;
        const geom::Bounds& box = m_transformer.box();
        show(Width, pull->factors.x * (isPercent ? kPercent : box.width()));
        show(Height, pull->factors.y * (isPercent ? kPercent : box.height()));
    }
    if (point) {
        show(ToX, point->x);
        show(ToY, point->y);
    }
    look();
    if (pull)
        m_hint->setText(isProportional()
                            ? tr("With Shift it is sized without keeping the proportions, with "
                                 "Alt about the marked point.")
                            : tr("With Shift the proportions are kept, with Alt it is sized about "
                                 "the marked point."));
}

void TransformPanel::forgetTyped() {
    if (m_before)
        m_before->states.fill(State::Shown);
}

std::optional<double> TransformPanel::shownValue(std::size_t part) const {
    const auto& point = m_transformer.point();
    if (!point)
        return std::nullopt;
    if (part == ToX || part == ToY)
        return part == ToX ? point->x : point->y;
    if (m_unit->currentIndex() == 1)
        return kPercent;
    return part == Width ? m_transformer.box().width() : m_transformer.box().height();
}

void TransformPanel::refresh(bool areOthers) {
    const bool isPercent = m_unit->currentIndex() == 1;
    if (areOthers)
        forgetTyped();
    for (std::size_t i = 0; i < m_parts.size(); ++i) {
        Part& part = m_parts[i];
        const bool canBe = (i != Width || isPercent || m_transformer.hasWidth()) &&
                           (i != Height || isPercent || m_transformer.hasHeight());
        // Or the keyboard would go on to a list or a button, and change that.
        if (!canBe && part.line->hasFocus())
            setFocusToFirst();
        part.line->setEnabled(!m_transformer.isEmpty() && canBe);
        // What a person is typing stays as it is, for example a comma with nothing after it.
        if (!showsWhatIs(i) || (part.state == State::Typed && !areOthers))
            continue;
        part.state = State::Shown;
        const auto value = shownValue(i);
        part.line->showText(value ? shown(*value) : QString());
    }
    const auto anchor = m_transformer.anchor();
    for (std::size_t i = 0; i < m_anchors.size(); ++i) {
        m_anchors[i]->setChecked(anchor && static_cast<std::size_t>(*anchor) == i);
        m_anchors[i]->setEnabled(!m_transformer.isEmpty());
    }
    m_pick->setEnabled(!m_transformer.isEmpty());
    showOther();
    look();
}

void TransformPanel::typed(std::size_t part) {
    // What was typed and taken back again was not typed.
    if (showsWhatIs(part))
        m_parts[part].state = m_parts[part].line->isUndoAvailable() ? State::Typed : State::Shown;
    // The last one that was typed says how large it becomes.
    if ((part == Width || part == Height) && m_isProportional->isChecked())
        m_parts[part == Width ? Height : Width].state = State::Shown;
    showOther();
    look();
}

bool TransformPanel::isClockwise() const {
    return m_direction->currentIndex() == 1;
}

void TransformPanel::showOther() {
    for (const std::size_t part : {Width, Height}) {
        const std::size_t other = part == Width ? Height : Width;
        if (m_parts[part].state != State::Shown)
            continue;
        auto value = shownValue(part);
        if (value && m_isProportional->isChecked() && m_parts[other].state != State::Shown) {
            const auto typed = readNumber(m_parts[other].line->text());
            const double now = shownValue(other).value_or(0.0);
            if (typed && fits(*typed, *m_parts[other].field) && now > 0.0)
                value = *value * *typed / now;
        }
        m_parts[part].line->showText(value ? shown(*value) : QString());
    }
}

std::optional<TransformOrder> TransformPanel::order(Kind kind, QString* why) const {
    TransformOrder order;
    order.kind = kind;
    order.isPercent = m_unit->currentIndex() == 1;
    order.isProportional = m_isProportional->isChecked();
    for (const std::size_t i : partsOf(kind)) {
        const Part& part = m_parts[i];
        if (showsWhatIs(i) && part.state != State::Typed)
            continue;
        const QString typed = part.line->text();
        const auto value = readNumber(typed);
        if (!value || !fits(*value, *part.field)) {
            // Nothing is as good as 0 there.
            if (typed.trimmed().isEmpty() &&
                (kind == Kind::MoveBy || kind == Kind::CopyBy || kind == Kind::Slant))
                continue;
            if (why)
                *why = toolText(part.field->label) + u' ' + whatItNeeds(*part.field);
            return std::nullopt;
        }
        if (i == Angle && isClockwise())
            order.x = -*value;
        else
            (i == ToY || i == ByY || i == Height || i == SlantY ? order.y : order.x) = value;
    }
    return order;
}

void TransformPanel::look() {
    QString why;
    for (std::size_t i = 0; i < m_buttons.size(); ++i) {
        const Kind kind = static_cast<Kind>(i);
        const auto wanted = order(kind, why.isEmpty() ? &why : nullptr);
        if (wanted && why.isEmpty() && m_transformer.isTooFar(*wanted))
            why = whyTooFar();
        const bool isEnabled = wanted && m_transformer.call(*wanted);
        // Or the keyboard would go to the next button.
        if (m_buttons[i]->hasFocus() && !isEnabled && !partsOf(kind).empty())
            m_parts[partsOf(kind).front()].line->setFocus();
        m_buttons[i]->setEnabled(isEnabled);
    }
    if (m_transformer.isEmpty())
        why = tr("Select what is to be moved, turned or sized.");
    else if (m_pick->isChecked())
        why = tr("Click the reference point in the picture.");
    m_hint->setText(why.isEmpty() ? tr("The numbers are about the marked point. Choose it on the "
                                       "small box, or pick it in the picture.")
                                  : why);
}

void TransformPanel::ask(Kind kind) {
    const auto wanted = order(kind);
    if (!wanted || m_transformer.isTooFar(*wanted))
        return;
    // Whether those two change anything the picture says, and it may be older than what was asked
    // for before this. What was asked for already is not asked for again.
    const bool isAboutThePicture = kind == Kind::MoveTo || kind == Kind::Size;
    if (isAboutThePicture ? !wanted->x && !wanted->y
                          : !m_buttons[static_cast<std::size_t>(kind)]->isEnabled())
        return;
    for (const std::size_t i : partsOf(kind)) {
        Part& part = m_parts[i];
        if (part.state == State::Typed)
            part.state = State::Sent;
        // From here on Undo is about what was done with it.
        part.line->showText(part.line->text());
    }
    if (kind == Kind::Turn)
        QSettings().setValue(setting("angle"), isClockwise() ? -*wanted->x : *wanted->x);
    look();
    emit asked(*wanted);
}

void TransformPanel::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape)
        emit escaped();
    else
        QFrame::keyPressEvent(event);
}

} // namespace hobel::shell
