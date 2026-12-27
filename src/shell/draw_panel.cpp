// SPDX-License-Identifier: EUPL-1.2
#include "shell/draw_panel.h"

#include "shell/camera.h"
#include "shell/lettering_box.h"
#include "shell/number_line.h"
#include "shell/number_text.h"

#include <QComboBox>
#include <QCoreApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace hobel::shell {
namespace {

// The number itself is kept as it is. This many steps in a mm are more than a machine can do.
constexpr double kShownPerMm = 1000.0;

QString text(const char* latin1) {
    return QString::fromLatin1(latin1);
}

} // namespace

DrawPanel::DrawPanel(const DrawTool& tool, QWidget* parent)
    : QFrame(parent), m_tool(tool), m_hint(new QLabel), m_finish(new QPushButton) {
    setFrameShape(QFrame::StyledPanel);
    setAutoFillBackground(true);
    auto* name =
        new QLabel(QCoreApplication::translate("hobel::shell::Drawing", tool.title).remove(u'&'));
    QFont bold = name->font();
    bold.setBold(true);
    name->setFont(bold);
    m_hint->setObjectName(text("hint"));
    m_hint->setTextFormat(Qt::PlainText);
    m_hint->setWordWrap(true);

    auto* top = new QHBoxLayout;
    top->addWidget(name);
    if (tool.isText()) {
        auto* place = new QComboBox;
        place->setObjectName(text("place"));
        place->setAccessibleName(tr("Place"));
        place->addItems({tr("At a Point"), tr("Along a Line")});
        const int now = tool.shape == DrawTool::Shape::CurveText ? 1 : 0;
        place->setCurrentIndex(now);
        top->addWidget(place);
        connect(place, &QComboBox::activated, this, [this, now](int row) {
            if (row != now)
                emit placeAsked(row == 1);
        });
    }
    top->addSpacing(16);
    top->addWidget(m_hint, 1);
    if (tool.hasPoints()) {
        m_point = new QPushButton(tr("Add Point"));
        m_point->setObjectName(text("point"));
        top->addWidget(m_point);
        connect(m_point, &QPushButton::clicked, this, &DrawPanel::pointAsked);
    }
    m_finish->setText(tool.hasPoints() ? tr("Finish") : tr("Draw"));
    m_finish->setObjectName(text("finish"));
    top->addWidget(m_finish);
    auto* close = new QPushButton(tr("Close"));
    top->addWidget(close);
    // A click leaves the keyboard where it is, over the picture or in a number.
    for (QPushButton* button : {m_point, m_finish, close})
        if (button)
            button->setFocusPolicy(Qt::TabFocus);
    auto* row = new QHBoxLayout;
    for (const PathField& field : tool.fields)
        add(field, *row);
    row->addStretch();
    auto* column = new QVBoxLayout(this);
    column->addLayout(top);
    if (tool.isText()) {
        m_lettering = new LetteringBox(tool.shape == DrawTool::Shape::CurveText);
        column->addWidget(m_lettering);
    }
    column->addLayout(row);
    connect(m_finish, &QPushButton::clicked, this, &DrawPanel::finishAsked);
    connect(close, &QPushButton::clicked, this, &DrawPanel::closed);
}

void DrawPanel::add(const PathField& field, QBoxLayout& row) {
    auto* label = new QLabel(toolText(field.label));
    auto* line = new NumberLine;
    label->setBuddy(line);
    line->setObjectName(text(field.name));
    line->setMaximumWidth(120);
    if (field.tip)
        line->setToolTip(toolText(field.tip));
    row.addWidget(label);
    row.addWidget(line);
    if (const QString unit = unitOf(field); !unit.isEmpty())
        row.addWidget(new QLabel(unit));
    row.addSpacing(8); // so that the next label isn't taken for a part of this unit
    connect(line, &NumberLine::textChanged, this,
            [this, line, i = m_lines.size()](const QString& now) {
                const std::optional<double> number = readNumber(now);
                // What take() showed is where Undo ends.
                if (number && !line->isUndoAvailable())
                    emit takenBack(i, *number);
                else
                    emit typed(i, number);
            });
    connect(line, &NumberLine::returnPressed, this, &DrawPanel::returnPressed);
    m_lines.push_back(line);
}

void DrawPanel::take(const Drawing& drawing, const QString& blocked) {
    for (std::size_t i = 0; i < m_lines.size(); ++i) {
        NumberLine& line = *m_lines[i];
        // Or the keyboard would go to a button.
        if (line.hasFocus() && !drawing.isOfUse(i))
            m_lines.front()->setFocus();
        line.setEnabled(drawing.isOfUse(i));
        // What a person is typing stays as it is, for example a comma with nothing after it.
        // But one that was refused comes back with what had been typed for it.
        const double number = drawing.numbers()[i];
        if (drawing.isWrong(i) || (drawing.isTyped(i) && readNumber(line.text()) == number))
            continue;
        line.showText(
            numberText(drawing.isTyped(i) ? number : roundedTo(number, kShownPerMm) + 0.0));
    }
    if (m_lettering)
        m_lettering->showText(drawing.lettering().text);
    m_hasTypedPoint = drawing.hasTypedPoint();
    m_nextNumber = drawing.nextNumber();
    const QString why = blocked.isEmpty() ? drawing.why() : blocked;
    m_hint->setText(
        why.isEmpty() ? QCoreApplication::translate("hobel::shell::Drawing", m_tool.hint) : why);
    enable(*m_finish, blocked.isEmpty() && drawing.call());
    if (m_point)
        enable(*m_point, why.isEmpty() && (m_hasTypedPoint || !drawing.isBegun()));
}

void DrawPanel::enable(QPushButton& button, bool isEnabled) {
    // Or the keyboard would go to Close.
    if (button.hasFocus() && !isEnabled) {
        m_lines.front()->setFocus();
        m_lines.front()->selectAll();
    }
    button.setEnabled(isEnabled);
}

void DrawPanel::beginNumber(const QString& first) {
    // The mouse says where, so what is typed is more likely to be how large.
    const std::size_t i = m_nextNumber;
    m_lines[i]->setFocus();
    {
        // It would say nothing about a digit that is there already.
        const QSignalBlocker blocker(m_lines[i]);
        // Not with setText, after which Undo would be about the drawing and not about the digit.
        m_lines[i]->selectAll();
        m_lines[i]->insert(first);
    }
    emit typed(i, readNumber(first));
}

void DrawPanel::returnPressed() {
    if (m_hasTypedPoint)
        emit pointAsked();
    else
        emit finishAsked();
}

void DrawPanel::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape)
        emit escaped();
    else
        QFrame::keyPressEvent(event);
}

} // namespace hobel::shell
