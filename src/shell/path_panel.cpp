// SPDX-License-Identifier: EUPL-1.2
#include "shell/path_panel.h"

#include "geom/tolerance.h"
#include "shell/number_text.h"

#include <QCheckBox>
#include <QCoreApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>

#include <utility>

namespace hobel::shell {
namespace {

// So that neither each key nor each object of many that change asks the host.
constexpr int kPause = 150; // ms

QString text(const char* latin1) {
    return QString::fromLatin1(latin1);
}

QString toolText(const char* source) {
    return QCoreApplication::translate("hobel::shell::PathTool", source);
}

// Each tool remembers its number.
QString settingOf(const PathTool& tool) {
    return text(tool.command).replace(u'.', u'/') + u'-' + text(tool.number);
}

QLabel* plainLabel(const char* name) {
    auto* label = new QLabel;
    label->setObjectName(text(name));
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    return label;
}

} // namespace

PathPanel::PathPanel(ProjectClient& client, const PathTool& tool, QWidget* parent)
    : QFrame(parent), m_client(&client), m_tool(tool), m_result(plainLabel("result")),
      m_left(plainLabel("left")), m_apply(new QPushButton) {
    setFrameShape(QFrame::StyledPanel);
    setAutoFillBackground(true);
    QString title = toolText(tool.title);
    title.remove(u'&').remove(text("..."));
    auto* name = new QLabel(title);
    QFont bold = name->font();
    bold.setBold(true);
    name->setFont(bold);

    auto* choices = new QHBoxLayout;
    choices->addWidget(name);
    choices->addSpacing(16);
    if (tool.asks == PathTool::Asks::Number) {
        const double last = QSettings().value(settingOf(tool), tool.usual).toDouble();
        m_number = new QLineEdit(numberText(last));
        m_number->setObjectName(text("number"));
        m_number->setMaximumWidth(120);
        auto* label = new QLabel(toolText(tool.label));
        label->setBuddy(m_number);
        choices->addWidget(label);
        choices->addWidget(m_number);
        choices->addWidget(new QLabel(tr("mm")));
        connect(m_number, &QLineEdit::textChanged, this, &PathPanel::look);
        connect(m_number, &QLineEdit::returnPressed, this, &PathPanel::apply);
    } else if (tool.asks == PathTool::Asks::WhatIsDoubled) {
        m_wholeOnly = new QCheckBox(tr("Only &whole outlines"));
        m_wholeOnly->setObjectName(text("wholeOnly"));
        m_wholeOnly->setToolTip(tr("Outlines that run along others for a part of their length "
                                   "stay as they are."));
        // Not remembered: one line on two layers is often meant, to engrave and to cut.
        m_acrossLayers = new QCheckBox(tr("&Between layers too"));
        m_acrossLayers->setObjectName(text("acrossLayers"));
        m_acrossLayers->setToolTip(tr("Otherwise only what is on the same layer is compared."));
        for (QCheckBox* box : {m_wholeOnly, m_acrossLayers}) {
            choices->addWidget(box);
            connect(box, &QCheckBox::toggled, this, &PathPanel::look);
        }
    }
    choices->addStretch();
    m_apply->setText(title);
    m_apply->setObjectName(text("apply"));
    auto* cancel = new QPushButton(tr("Cancel"));
    choices->addWidget(m_apply);
    choices->addWidget(cancel);

    auto* column = new QVBoxLayout(this);
    column->addLayout(choices);
    column->addWidget(m_result);
    column->addWidget(m_left);
    connect(m_apply, &QPushButton::clicked, this, &PathPanel::apply);
    connect(cancel, &QPushButton::clicked, this, &PathPanel::closed);
    m_soon.setSingleShot(true);
    m_soon.setInterval(kPause);
    connect(&m_soon, &QTimer::timeout, this, &PathPanel::lookNow);
    look();
}

PathPanel::~PathPanel() {
    // The next command need not wait for what nobody looks at.
    if (m_client)
        m_client->cancel(m_ticket);
}

void PathPanel::setFocusToFirst() {
    if (m_number) {
        m_number->setFocus();
        m_number->selectAll();
    } else {
        m_apply->setFocus();
    }
}

void PathPanel::take(std::vector<doc::Id> objects) {
    m_objects = std::move(objects);
    look();
}

std::optional<QJsonObject> PathPanel::args() const {
    QJsonObject args;
    if (m_number) {
        const std::optional<double> value = readNumber(m_number->text());
        if (!value || (m_tool.canBeZero ? *value < 0.0 : *value <= geom::tol::kSamePoint))
            return std::nullopt;
        args.insert(text(m_tool.number), *value);
    }
    if (m_wholeOnly) {
        args.insert(text("whole_only"), m_wholeOnly->isChecked());
        args.insert(text("across_layers"), m_acrossLayers->isChecked());
    }
    return args;
}

void PathPanel::look() {
    if (m_client)
        m_client->cancel(m_ticket);
    ++m_round;
    emit placesFound({});
    if (!args()) {
        m_soon.stop();
        showResult(m_tool.canBeZero ? tr("This needs a number that is not below 0.")
                                    : tr("This needs a number above 0."),
                   {}, false);
    } else if (m_objects.empty()) {
        m_soon.stop();
        showResult(tr("Select what it should be done with."), {}, false);
    } else {
        // Whoever knows what will happen need not wait for it to be shown.
        showResult(tr("Looking..."), {}, true);
        m_soon.start();
    }
}

void PathPanel::lookNow() {
    std::optional<QJsonObject> all = args();
    if (!all || !m_client)
        return;
    all->insert(text("objects"), QStringList(m_objects.begin(), m_objects.end()).join(u' '));
    m_ticket = m_client->preview(text(m_tool.command), *all,
                                 [self = QPointer(this), round = m_round](const auto& outcome) {
                                     if (self && self->m_round == round)
                                         self->looked(outcome);
                                 });
}

void PathPanel::looked(const ProjectClient::Outcome& outcome) {
    if (const auto* error = std::get_if<proto::RpcError>(&outcome)) {
        showResult(error->message, {}, false);
        return;
    }
    const QJsonObject value = std::get<QJsonObject>(outcome).value(text("value")).toObject();
    const QString result = pathResult(value);
    showResult(result.isEmpty() ? toolText(m_tool.nothing) : result, pathLeft(value),
               !result.isEmpty());
    emit placesFound(pathPlaces(value));
}

void PathPanel::showResult(const QString& result, const QString& left, bool canApply) {
    m_result->setText(result);
    m_left->setText(left);
    m_left->setVisible(!left.isEmpty());
    m_apply->setEnabled(canApply);
}

void PathPanel::apply() {
    const std::optional<QJsonObject> chosen = args();
    if (!chosen || !m_apply->isEnabled())
        return;
    if (m_number)
        QSettings().setValue(settingOf(m_tool), chosen->value(text(m_tool.number)).toDouble());
    emit applied(*chosen);
}

void PathPanel::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape)
        emit closed();
    else
        QFrame::keyPressEvent(event);
}

} // namespace hobel::shell
