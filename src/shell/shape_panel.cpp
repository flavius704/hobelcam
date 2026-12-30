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
    const doc::Id before = m_shape ? m_shape->id() : doc::Id();
    if (isPutOff)
        m_waiting.put(before, typed());
    m_shape = std::move(shape);
    m_why = why;
    // Its numbers are only asked for again when the change was made or refused.
    if (m_shape && m_waiting.sent && m_waiting.sent->shape.id() == m_shape->id())
        m_waiting.sent.reset();
    showNumbers(areOthers);
    if (areOthers && m_shape)
        if (const auto waiting = m_waiting.take(m_shape->id(), *m_tool))
            putBack(*waiting, typed());
    if (isPutOff)
        emit putOff(before);
}

bool ShapePanel::hasKeyboard() const {
    return m_fields && m_fields->isAncestorOf(window()->focusWidget());
}

// The person is changing a part of the text. What they have not touched shows what the text has
// now, or it would count as their change after a refusal, and undo what somebody else did.
void ShapePanel::followOthers() {
    const Lettering text = *m_shape->lettering();
    const Lettering before = m_lettering->lettering();
    Lettering& shown = m_written->shown;
    const bool isFontTheirs = !m_written->isFontChosen && isSameFont(before, shown);
    if (before.text == shown.text)
        m_lettering->showText(text.text);
    if (before.align == shown.align)
        m_lettering->showAlign(text.align);
    if (before.side == shown.side)
        m_lettering->showSide(text.side);
    // Not each time, as the person may be typing the name of another one.
    if (isFontTheirs &&
        (!isSameFont(text, m_followed) || (!m_written->hasFont && m_lettering->hasFont(text))))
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
        NumberLine& line = *m_lines[i];
        line.setEnabled(m_shape && m_shape->numbers()[i].value);
        // What a person is typing stays as it is, for example a comma with nothing after it.
        if (areOthers || !line.isUndoAvailable())
            line.showText(numberOf(i));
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

QString ShapePanel::numberOf(std::size_t field) const {
    const auto value = m_shape ? m_shape->numbers()[field].value : std::nullopt;
    return value ? numberText(roundedTo(*value, kShownPerMm) + 0.0) : QString();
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

ShapeTyping ShapePanel::typed() const {
    ShapeTyping all{m_tool, {}, m_written};
    for (std::size_t i = 0; i < m_lines.size(); ++i) {
        const QString now = m_lines[i]->text();
        // Typed over with the number that it had anyway.
        const bool isSame = readNumber(now) && readNumber(now) == readNumber(numberOf(i));
        all.lines.push_back(m_lines[i]->isUndoAvailable() && !isSame ? std::optional(now)
                                                                     : std::nullopt);
    }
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
    return all + m_waiting.words();
}

bool ShapePanel::isAnyButWords() const {
    if (m_waiting.isAnyButWords())
        return true;
    // What does not fit can still be worked on. Only what changes nothing does not count.
    QString why;
    return m_shape && typed().withoutWords().isAny() && (call(why) || !why.isEmpty());
}

QJsonArray ShapePanel::parts() const {
    WaitingTyping all = m_waiting;
    if (m_shape)
        all.put(m_shape->id(), typed());
    return all.parts();
}

bool ShapePanel::areSentWordsKept() const {
    if (!m_waiting.sent || !m_waiting.sent->typed.hasWords())
        return false;
    const ShapeNumbers& shape = m_waiting.sent->shape;
    const QString words = m_waiting.sent->typed.text->now.text.trimmed();
    return (m_shape && m_shape->id() == shape.id() && isTextChanged() &&
            this->words().contains(words)) ||
           m_waiting.words(shape.id(), shape.tool()).contains(words);
}

WaitingTyping ShapePanel::leave(bool isAll) {
    if (m_shape && isAll)
        m_waiting.put(m_shape->id(), typed());
    m_shape.reset();
    m_waiting.takeWords();
    return std::exchange(m_waiting, {});
}

void ShapePanel::follow(const ShapeNumbers::Call& call) {
    WaitingTyping::Sent sent{*m_shape, typed()};
    m_shape = m_shape->after(call);
    showNumbers(true);
    m_waiting.sent = std::move(sent);
}

bool ShapePanel::takeBack() {
    if (!m_waiting.sent)
        return false;
    const DrawTool& tool = m_waiting.sent->shape.tool();
    if (!m_shape || m_shape->id() != m_waiting.sent->shape.id() || &m_shape->tool() != &tool) {
        m_waiting.takeBack();
        return false;
    }
    const WaitingTyping::Sent before = *std::exchange(m_waiting.sent, std::nullopt);
    // The person may have gone on before the refusal was here.
    const ShapeTyping since = typed();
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
    // Emptied to write anew. The next key takes their place, and Undo brings them back.
    if (m_lettering && since.text && since.text->now.text.trimmed().isEmpty() &&
        before.typed.hasWords())
        m_lettering->selectText();
    return true;
}

// The fields show the shape, and `since` is newer than `before`.
void ShapePanel::putBack(const ShapeTyping& before, const ShapeTyping& since) {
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
        const bool isFontTouched =
            putTouched(*laterThan(before, since).text, again) || wasFontTouched;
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
