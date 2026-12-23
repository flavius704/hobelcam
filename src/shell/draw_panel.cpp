// SPDX-License-Identifier: EUPL-1.2
#include "shell/draw_panel.h"

#include "shell/camera.h"
#include "shell/number_text.h"

#include <QCoreApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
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
    auto* row = new QHBoxLayout;
    for (const PathField& field : tool.fields)
        add(field, *row);
    row->addStretch();
    auto* column = new QVBoxLayout(this);
    column->addLayout(top);
    column->addLayout(row);
    connect(m_finish, &QPushButton::clicked, this, &DrawPanel::finishAsked);
    connect(close, &QPushButton::clicked, this, &DrawPanel::closed);
}

void DrawPanel::add(const PathField& field, QBoxLayout& row) {
    auto* label = new QLabel(toolText(field.label));
    auto* line = new QLineEdit;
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
    connect(line, &QLineEdit::textChanged, this,
            [this, i = m_lines.size()](const QString& now) { emit typed(i, readNumber(now)); });
    connect(line, &QLineEdit::returnPressed, this, &DrawPanel::returnPressed);
    m_lines.push_back(line);
}

void DrawPanel::take(const Drawing& drawing, const QString& blocked) {
    for (std::size_t i = 0; i < m_lines.size(); ++i) {
        QLineEdit& line = *m_lines[i];
        // Or the keyboard would go to a button.
        if (line.hasFocus() && !drawing.isOfUse(i))
            m_lines.front()->setFocus();
        line.setEnabled(drawing.isOfUse(i));
        // What a person is typing stays as it is, for example a comma with nothing after it.
        if (drawing.isTyped(i))
            continue;
        const QString now = numberText(roundedTo(drawing.numbers()[i], kShownPerMm) + 0.0);
        if (now != line.text()) {
            const QSignalBlocker blocker(line);
            line.setText(now);
        }
        // The next key replaces it.
        if (line.hasFocus())
            line.selectAll();
    }
    m_hasTypedPoint = drawing.hasTypedPoint();
    const QString why = blocked.isEmpty() ? drawing.why() : blocked;
    m_hint->setText(
        why.isEmpty() ? QCoreApplication::translate("hobel::shell::Drawing", m_tool.hint) : why);
    m_finish->setEnabled(blocked.isEmpty() && drawing.call());
    if (m_point)
        m_point->setEnabled(why.isEmpty() && (m_hasTypedPoint || !drawing.isBegun()));
}

void DrawPanel::beginNumber(const QString& typed) {
    // The mouse says where, so what is typed is more likely to be how large.
    QLineEdit& line = *m_lines[m_lines[2]->isEnabled() ? 2 : 0];
    line.setFocus();
    line.setText(typed);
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
