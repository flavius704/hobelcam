// SPDX-License-Identifier: EUPL-1.2
#include "shell/shape_panel.h"

#include "shell/camera.h"
#include "shell/lettering_box.h"
#include "shell/number_line.h"
#include "shell/number_text.h"

#include <QCoreApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QKeyEvent>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>
#include <tuple>
#include <utility>

namespace hobel::shell {
namespace {

// The number itself is kept as it is. This many steps in a mm are more than a machine can do.
constexpr double kShownPerMm = 1000.0;
constexpr int kNumberWidth = 120; // pixels

QString text(const char* latin1) {
    return QString::fromLatin1(latin1);
}

} // namespace

ShapePanel::ShapePanel(QWidget* parent)
    : QFrame(parent), m_name(new QLabel(tr("Change Shape"))), m_hint(new QLabel),
      m_apply(new QPushButton(tr("Change"))) {
    setFrameShape(QFrame::StyledPanel);
    setAutoFillBackground(true);
    QFont bold = m_name->font();
    bold.setBold(true);
    m_name->setFont(bold);
    m_name->setObjectName(text("kind"));
    m_hint->setObjectName(text("hint"));
    m_hint->setTextFormat(Qt::PlainText);
    m_hint->setWordWrap(true);
    m_apply->setObjectName(text("apply"));
    auto* close = new QPushButton(tr("Close"));
    auto* top = new QHBoxLayout;
    top->addWidget(m_name);
    top->addSpacing(16);
    top->addWidget(m_hint, 1);
    top->addWidget(m_apply);
    top->addWidget(close);
    // A click leaves the keyboard where it is, over the picture or in a number.
    for (QPushButton* button : {m_apply, close})
        button->setFocusPolicy(Qt::TabFocus);
    auto* column = new QVBoxLayout(this);
    column->addLayout(top);
    connect(m_apply, &QPushButton::clicked, this, &ShapePanel::asked);
    connect(close, &QPushButton::clicked, this, &ShapePanel::closed);
    look();
}

void ShapePanel::build() {
    if (m_fields) {
        // Later, as it may be a line in it that asks for this.
        for (NumberLine* line : m_lines)
            line->disconnect(this);
        if (m_lettering)
            m_lettering->disconnect(this);
        layout()->removeWidget(m_fields);
        m_fields->setParent(nullptr);
        m_fields->deleteLater();
    }
    m_lines.clear();
    m_lettering = nullptr;
    m_written.reset();
    m_tool = &m_shape->tool();
    m_name->setText(
        QCoreApplication::translate("hobel::shell::Drawing", m_tool->title).remove(u'&'));
    m_fields = new QWidget;
    auto* column = new QVBoxLayout(m_fields);
    column->setContentsMargins({});
    if (m_shape->lettering()) {
        m_lettering = new LetteringBox(m_tool->shape == DrawTool::Shape::CurveText);
        connect(m_lettering, &LetteringBox::changed, this, &ShapePanel::look);
        connect(m_lettering, &LetteringBox::fontChosen, this, [this] {
            if (!m_written || m_written->hasFont)
                return;
            m_written->isFontChosen = true;
            look();
        });
        column->addWidget(m_lettering);
    }
    auto* row = new QHBoxLayout;
    for (const ShapeNumbers::Number& number : m_shape->numbers())
        add(*number.field, *row);
    row->addStretch();
    column->addLayout(row);
    layout()->addWidget(m_fields);
}

void ShapePanel::add(const PathField& field, QBoxLayout& row) {
    auto* label = new QLabel(toolText(field.label));
    auto* line = new NumberLine;
    label->setBuddy(line);
    line->setObjectName(text(field.name));
    line->setMaximumWidth(kNumberWidth);
    if (field.tip)
        line->setToolTip(toolText(field.tip));
    row.addWidget(label);
    row.addWidget(line);
    if (const QString unit = unitOf(field); !unit.isEmpty())
        row.addWidget(new QLabel(unit));
    row.addSpacing(8); // so that the next label isn't taken for a part of this unit
    connect(line, &NumberLine::textChanged, this, &ShapePanel::look);
    connect(line, &NumberLine::returnPressed, this, &ShapePanel::asked);
    m_lines.push_back(line);
}

void ShapePanel::take(std::optional<ShapeNumbers> shape, const QString& why) {
    // It is another one as well if somebody has made something else of it.
    const bool areOthers =
        !m_shape || !shape || m_shape->id() != shape->id() || &m_shape->tool() != &shape->tool();
    const bool isPutOff = areOthers && m_shape && typed().isAny();
    if (isPutOff)
        m_waiting[m_shape->id()] = typed();
    m_shape = std::move(shape);
    m_why = why;
    m_before.reset();
    showNumbers(areOthers);
    if (areOthers && m_shape) {
        const auto waiting = m_waiting.find(m_shape->id());
        if (waiting != m_waiting.end() && waiting->second.tool == m_tool) {
            putBack(waiting->second, typed());
            m_waiting.erase(waiting);
        }
    }
    if (isPutOff)
        emit putOff();
}

bool ShapePanel::hasKeyboard() const {
    return m_fields && m_fields->isAncestorOf(window()->focusWidget());
}

namespace {

auto fontOf(const Lettering& each) {
    return std::tie(each.family, each.style, each.weight, each.isItalic);
}

// The parts of a text that the person has touched. Says whether the font is one of them.
bool putTouched(const ShapeNumbers::Rewritten& written, Lettering& into) {
    const auto& [shown, now, hasFont, isFontChosen] = written;
    if (now.text != shown.text)
        into.text = now.text;
    if (now.align != shown.align)
        into.align = now.align;
    if (now.side != shown.side)
        into.side = now.side;
    if (!isFontChosen && fontOf(now) == fontOf(shown))
        return false;
    into.family = now.family;
    into.style = now.style;
    into.weight = now.weight;
    into.isItalic = now.isItalic;
    return true;
}

} // namespace

// The person is changing a part of the text. What they have not touched shows what the text has
// now, or it would count as their change after a refusal, and undo what somebody else did.
void ShapePanel::followOthers() {
    const Lettering text = *m_shape->lettering();
    const Lettering before = m_lettering->lettering();
    Lettering& shown = m_written->shown;
    const bool isFontTheirs = !m_written->isFontChosen && fontOf(before) == fontOf(shown);
    if (before.text == shown.text)
        m_lettering->showText(text.text);
    if (before.align == shown.align)
        m_lettering->showAlign(text.align);
    if (before.side == shown.side)
        m_lettering->showSide(text.side);
    // Not each time, as the person may be typing the name of another one.
    if (isFontTheirs &&
        (fontOf(text) != fontOf(m_followed) || (!m_written->hasFont && m_lettering->hasFont(text))))
        m_written->hasFont = m_lettering->showFont(text);
    const Lettering now = m_lettering->lettering();
    if (before.text == shown.text)
        shown.text = now.text;
    if (before.align == shown.align)
        shown.align = now.align;
    if (before.side == shown.side)
        shown.side = now.side;
    if (isFontTheirs) {
        shown.family = now.family;
        shown.style = now.style;
        shown.weight = now.weight;
        shown.isItalic = now.isItalic;
        m_followed = text;
    }
}

void ShapePanel::showNumbers(bool areOthers) {
    const bool hadKeyboard = hasKeyboard();
    if (m_shape && m_tool != &m_shape->tool()) {
        build();
        areOthers = true;
    }
    // The fields stay when there is no shape, or the picture would jump with each click beside one.
    if (m_fields)
        m_fields->setEnabled(m_shape.has_value());
    for (std::size_t i = 0; i < m_lines.size(); ++i) {
        const auto value = m_shape ? m_shape->numbers()[i].value : std::nullopt;
        NumberLine& line = *m_lines[i];
        line.setEnabled(value.has_value());
        // What a person is typing stays as it is, for example a comma with nothing after it.
        if (areOthers || !line.isUndoAvailable())
            line.showText(value ? numberText(roundedTo(*value, kShownPerMm) + 0.0) : QString());
    }
    if (m_lettering && !m_shape) {
        m_lettering->showText({});
        m_written.reset();
    } else if (m_lettering &&
               (areOthers || !m_written ||
                (!m_written->isFontChosen && m_lettering->lettering() == m_written->shown))) {
        const bool hasFont = m_lettering->show(*m_shape->lettering());
        m_written = {m_lettering->lettering(), {}, hasFont};
        m_followed = *m_shape->lettering();
    } else if (m_lettering) {
        followOthers();
    }
    m_isFontHere = m_lettering && m_shape && m_lettering->hasFont(*m_shape->lettering());
    look();
    // The field that had it may be gone or off, and then it would be at a button.
    if (hadKeyboard && !hasKeyboard())
        setFocusToFirst();
}

void ShapePanel::setFocusToFirst() {
    if (m_lettering)
        return m_lettering->setFocusToText();
    for (NumberLine* line : m_lines) {
        if (!line->isEnabled())
            continue;
        line->setFocus();
        line->selectAll();
        return;
    }
}

std::optional<ShapeNumbers::Call> ShapePanel::call() const {
    QString why;
    return call(why);
}

std::optional<ShapeNumbers::Call> ShapePanel::call(QString& why) const {
    if (!m_shape)
        return std::nullopt;
    std::vector<std::optional<double>> numbers;
    for (std::size_t i = 0; i < m_lines.size(); ++i) {
        numbers.emplace_back();
        // What was typed and taken back again was not typed.
        if (!m_lines[i]->isUndoAvailable())
            continue;
        numbers.back() = readNumber(m_lines[i]->text());
        if (!numbers.back()) {
            const PathField& field = *m_shape->numbers()[i].field;
            why = toolText(field.label) + u' ' + whatItNeeds(field);
            return std::nullopt;
        }
    }
    return m_shape->call(numbers, typed().text, why);
}

bool ShapePanel::Typed::isAny() const {
    return (text && (text->isFontChosen || text->now != text->shown)) ||
           std::ranges::any_of(lines, [](const auto& line) { return line.has_value(); });
}

ShapePanel::Typed ShapePanel::typed() const {
    Typed all{m_tool, {}, m_written};
    for (const NumberLine* line : m_lines)
        all.lines.push_back(line->isUndoAvailable() ? std::optional(line->text()) : std::nullopt);
    if (all.text)
        all.text->now = m_lettering->lettering();
    return all;
}

bool ShapePanel::isTextChanged() const {
    return m_shape && m_written && m_lettering->lettering().text != m_written->shown.text;
}

QString ShapePanel::words() const {
    return m_lettering->lettering().text;
}

void ShapePanel::look() {
    QString why;
    const bool canChange = call(why).has_value();
    // Or the keyboard would go to Close.
    if (m_apply->hasFocus() && !canChange)
        setFocusToFirst();
    m_apply->setEnabled(canChange);
    if (!m_shape)
        why = m_why;
    else if (why.isEmpty() && m_written && !m_written->hasFont && !m_isFontHere)
        why = tr("The font %1 is not installed here as the text has it. Any change gives the text "
                 "the font that is chosen here.")
                  .arg(m_shape->lettering()->family);
    else if (why.isEmpty())
        why = m_shape->whyOff();
    if (why.isEmpty())
        why = m_lettering ? tr("Write another text or type other numbers. Ctrl+Return changes it.")
                          : tr("Type other numbers. Return changes the shape.");
    m_hint->setText(why);
}

QStringList ShapePanel::waitingWords() const {
    QStringList all;
    if (isTextChanged())
        all += words();
    for (const auto& [id, typed] : m_waiting)
        if (typed.text && typed.text->now.text != typed.text->shown.text)
            all += typed.text->now.text;
    return all;
}

bool ShapePanel::isWaiting(const std::function<bool(const doc::Id&)>& isThere) const {
    return std::ranges::any_of(m_waiting, [&](const auto& each) { return isThere(each.first); });
}

QJsonArray ShapePanel::waitingParts() const {
    QJsonArray parts;
    for (const auto& [id, typed] : m_waiting) {
        parts.append(id);
        for (const auto& line : typed.lines)
            parts.append(line ? QJsonValue(*line) : QJsonValue());
        if (typed.text) {
            const Lettering& now = typed.text->now;
            for (const QString& part : {now.text, now.family, now.style})
                parts.append(part);
            parts.append(static_cast<int>(now.align));
            parts.append(static_cast<int>(now.side));
        }
    }
    return parts;
}

void ShapePanel::follow(const ShapeNumbers::Call& call) {
    Before before{*m_shape, typed()};
    m_shape = m_shape->after(call);
    showNumbers(true);
    m_before = std::move(before);
}

void ShapePanel::takeBack() {
    if (!m_before)
        return;
    const Before before = *std::exchange(m_before, std::nullopt);
    // The person may have gone on before the refusal was here.
    const Typed since = typed();
    std::vector<int> places;
    for (const NumberLine* line : m_lines)
        places.push_back(line->cursorPosition());
    const int place = m_lettering ? m_lettering->place() : 0;
    m_shape = before.shape;
    showNumbers(true);
    putBack(before.typed, since);
    for (std::size_t i = 0; i < m_lines.size(); ++i)
        if (since.lines[i])
            m_lines[i]->setCursorPosition(places[i]);
    if (m_lettering && since.text && words() == since.text->now.text)
        m_lettering->setPlace(place);
}

// The fields show the shape, and `since` is newer than `before`.
void ShapePanel::putBack(const Typed& before, const Typed& since) {
    for (std::size_t i = 0; i < m_lines.size(); ++i) {
        const auto& again = since.lines[i] ? since.lines[i] : before.lines[i];
        if (!again)
            continue;
        // As if by hand, so that it counts as typed.
        m_lines[i]->selectAll();
        m_lines[i]->insert(*again);
    }
    if (m_written && before.text && since.text) {
        // Only what was touched. The rest may be older than what somebody else made of the text.
        Lettering again = m_written->shown;
        const bool wasFontTouched = putTouched(*before.text, again);
        const bool isFontTouched = putTouched(*since.text, again) || wasFontTouched;
        if (again != m_written->shown)
            m_lettering->showAgain(again);
        // If the font of the text is missing, the box may show the chosen one in its place anyway.
        // Then nothing else says that it was chosen.
        m_written->isFontChosen = isFontTouched && !m_written->hasFont;
    }
    look();
}

void ShapePanel::keyPressEvent(QKeyEvent* event) {
    const bool isReturn = event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter;
    if (event->key() == Qt::Key_Escape)
        emit escaped();
    else if (isReturn && event->modifiers().testFlag(Qt::ControlModifier))
        emit asked();
    else
        QFrame::keyPressEvent(event);
}

} // namespace hobel::shell
