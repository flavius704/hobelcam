// SPDX-License-Identifier: EUPL-1.2
#include "shell/path_panel.h"

#include "geom/tolerance.h"
#include "shell/number_text.h"
#include "shell/working_copy.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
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

// Each tool remembers its own.
QString settingOf(const PathTool& tool, const PathField& field) {
    QString name = text(tool.command).replace(u'.', u'/') + u'-' + text(field.argument);
    if (field.part != PathField::Part::Whole)
        name += field.part == PathField::Part::X ? u"-x" : u"-y";
    return name;
}

bool isWithin(double value, const PathField& field) {
    if (field.kind == PathField::Kind::Whole && value != std::floor(value))
        return false;
    switch (field.range) {
    case PathField::Range::NotNegative:
        return value >= 0.0;
    case PathField::Range::Positive:
        return value > geom::tol::kSamePoint;
    case PathField::Range::Between:
        return value >= field.least && value <= field.most;
    case PathField::Range::Any:
        break;
    }
    return true;
}

// Has the numbers of a point one after the other.
void insert(QJsonObject& args, const PathField& field, double value) {
    const QString name = text(field.argument);
    if (field.unit == PathField::Unit::Percent)
        value /= 100.0;
    QJsonValue given = value;
    if (field.kind == PathField::Kind::Whole)
        given = static_cast<qint64>(value);
    if (field.part == PathField::Part::Whole) {
        args.insert(name, given);
        return;
    }
    QJsonArray point = args.value(name).toArray();
    point.append(given);
    args.insert(name, point);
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
    // More than two would make the window wide.
    auto* row = tool.fields.size() > 2 ? new QHBoxLayout : choices;
    for (const PathField& field : tool.fields)
        add(field, *row);
    choices->addStretch();
    m_apply->setText(title);
    m_apply->setObjectName(text("apply"));
    auto* cancel = new QPushButton(tr("Cancel"));
    choices->addWidget(m_apply);
    choices->addWidget(cancel);

    auto* column = new QVBoxLayout(this);
    column->addLayout(choices);
    if (row != choices) {
        row->addStretch();
        column->addLayout(row);
    }
    column->addWidget(m_result);
    column->addWidget(m_left);
    connect(m_apply, &QPushButton::clicked, this, &PathPanel::apply);
    connect(cancel, &QPushButton::clicked, this, &PathPanel::closed);
    m_soon.setSingleShot(true);
    m_soon.setInterval(kPause);
    connect(&m_soon, &QTimer::timeout, this, &PathPanel::lookNow);
    look();
}

void PathPanel::add(const PathField& field, QBoxLayout& row) {
    const QVariant last =
        field.isRemembered ? QSettings().value(settingOf(m_tool, field)) : QVariant();
    QWidget* widget = nullptr;
    if (field.kind == PathField::Kind::Flag) {
        auto* box = new QCheckBox(toolText(field.label));
        box->setChecked(last.isValid() ? last.toBool() : field.usual != 0.0);
        connect(box, &QCheckBox::toggled, this, &PathPanel::look);
        widget = box;
    } else {
        if (field.kind != PathField::Kind::Choice) {
            auto* line = new QLineEdit;
            if (last.isValid() || !field.isOptional)
                line->setText(numberText(last.isValid() ? last.toDouble() : field.usual));
            line->setMaximumWidth(120);
            connect(line, &QLineEdit::textChanged, this, &PathPanel::look);
            connect(line, &QLineEdit::returnPressed, this, &PathPanel::apply);
            widget = line;
        } else {
            auto* list = new QComboBox;
            for (const PathChoice& choice : field.choices)
                list->addItem(toolText(choice.title), text(choice.value));
            list->setCurrentIndex(std::max(0, list->findData(last)));
            connect(list, &QComboBox::currentIndexChanged, this, &PathPanel::look);
            widget = list;
        }
        auto* label = new QLabel(toolText(field.label));
        label->setBuddy(widget);
        row.addWidget(label);
    }
    widget->setObjectName(text(field.name));
    if (field.tip)
        widget->setToolTip(toolText(field.tip));
    row.addWidget(widget);
    if (field.kind == PathField::Kind::Number && field.unit != PathField::Unit::None)
        row.addWidget(new QLabel(field.unit == PathField::Unit::Degrees   ? tr("\u00b0")
                                 : field.unit == PathField::Unit::Percent ? tr("%")
                                                                          : tr("mm")));
    row.addSpacing(8); // so that the next label isn't taken for a part of this unit
    m_parts.push_back({&field, widget});
}

QString PathPanel::whatItNeeds(const PathField& field) {
    switch (field.range) {
    case PathField::Range::NotNegative:
        return tr("This needs a number that is not below 0.");
    case PathField::Range::Positive:
        return tr("This needs a number above 0.");
    case PathField::Range::Between:
        return (field.kind == PathField::Kind::Whole
                    ? tr("This needs a whole number from %1 to %2.")
                    : tr("This needs a number from %1 to %2."))
            .arg(numberText(field.least), numberText(field.most));
    case PathField::Range::Any:
        break;
    }
    return tr("This needs a number.");
}

PathPanel::~PathPanel() {
    // The next command need not wait for what nobody looks at.
    if (m_client)
        m_client->cancel(m_ticket);
}

void PathPanel::setFocusToFirst() {
    auto* line = m_parts.empty() ? nullptr : qobject_cast<QLineEdit*>(m_parts.front().widget);
    if (line) {
        line->setFocus();
        line->selectAll();
    } else {
        m_apply->setFocus();
    }
}

void PathPanel::take(std::vector<doc::Id> objects) {
    m_objects = std::move(objects);
    look();
}

std::optional<QJsonObject> PathPanel::args(QString* why) const {
    QJsonObject args = fixedArguments(m_tool);
    for (const auto& [field, widget] : m_parts) {
        const QString name = text(field->argument);
        if (const auto* box = qobject_cast<QCheckBox*>(widget)) {
            args.insert(name, box->isChecked());
        } else if (const auto* list = qobject_cast<QComboBox*>(widget)) {
            args.insert(name, list->currentData().toString());
        } else {
            const QString typed = qobject_cast<QLineEdit*>(widget)->text();
            if (field->isOptional && typed.trimmed().isEmpty())
                continue;
            const auto value = readNumber(typed);
            if (value && isWithin(*value, *field)) {
                insert(args, *field, *value);
                continue;
            }
            if (why) {
                *why = whatItNeeds(*field);
                if (m_parts.size() > 1)
                    *why = toolText(field->label) + u' ' + *why;
            }
            return std::nullopt;
        }
    }
    return args;
}

void PathPanel::look() {
    if (m_client)
        m_client->cancel(m_ticket);
    ++m_round;
    emit placesFound({});
    QString why;
    const auto chosen = args(&why);
    if (!chosen) {
        m_soon.stop();
        showResult(why, {}, false);
    } else if (m_objects.empty()) {
        m_soon.stop();
        showResult(tr("Select what it should be done with."), {}, false);
    } else if (!pathArguments(*chosen, m_objects)) {
        m_soon.stop();
        showResult(tr("Select what is to be cut as well as what cuts it."), {}, false);
    } else {
        // Whoever knows what will happen need not wait for it to be shown.
        showResult(tr("Looking..."), {}, true);
        m_soon.start();
    }
}

void PathPanel::lookNow() {
    const auto chosen = args();
    const auto all = chosen ? pathArguments(*chosen, m_objects) : std::nullopt;
    if (!all || !m_client)
        return;
    const PathPreview preview = pathPreview(m_tool, *all);
    m_ticket = m_client->preview(preview.command, preview.args,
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
    const QJsonObject all = previewed(m_tool, std::get<QJsonObject>(outcome));
    const QJsonObject value = all.value(text("value")).toObject();
    const bool isChange = changedAnything(all);
    const QString result = pathResult(m_tool, all);
    showResult(isChange ? result : toolText(m_tool.nothing), pathLeft(value), isChange);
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
    for (const auto& [field, widget] : m_parts) {
        if (!field->isRemembered)
            continue;
        // As it was typed, which need not be how the command takes it.
        QVariant value = chosen->value(text(field->argument)).toVariant();
        if (const auto* line = qobject_cast<QLineEdit*>(widget))
            value = readNumber(line->text()).value_or(field->usual);
        QSettings().setValue(settingOf(m_tool, *field), value);
    }
    emit applied(*chosen);
}

void PathPanel::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape)
        emit closed();
    else
        QFrame::keyPressEvent(event);
}

} // namespace hobel::shell
