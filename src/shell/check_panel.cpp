// SPDX-License-Identifier: EUPL-1.2
#include "shell/check_panel.h"

#include "shell/number_text.h"

#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QKeyEvent>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <map>
#include <optional>

namespace hobel::shell {
namespace {

// The most of each kind that the command gives.
constexpr int kMostListed = 1024;
constexpr int kFinding = Qt::UserRole; // the JSON of one

QString text(const char* latin1) {
    return QString::fromLatin1(latin1);
}

struct Kind {
    const char* name; // as the command gives it
    const char* title;
};
// The worst for the machine first.
constexpr Kind kKinds[] = {
    {"outside", QT_TRANSLATE_NOOP("hobel::shell::CheckPanel", "Outside the sheet")},
    {"duplicate", QT_TRANSLATE_NOOP("hobel::shell::CheckPanel", "Drawn twice")},
    {"overlap", QT_TRANSLATE_NOOP("hobel::shell::CheckPanel", "Drawn twice in part")},
    {"gap", QT_TRANSLATE_NOOP("hobel::shell::CheckPanel", "Ends that are not joined")},
    {"open", QT_TRANSLATE_NOOP("hobel::shell::CheckPanel", "Open outlines")},
    {"self_crossing", QT_TRANSLATE_NOOP("hobel::shell::CheckPanel", "Crossing themselves")},
    {"tiny", QT_TRANSLATE_NOOP("hobel::shell::CheckPanel", "Very short lines and curves")},
};

std::optional<geom::Vec2> placeOf(const QJsonObject& finding) {
    const QJsonArray at = finding.value(text("at")).toArray();
    if (at.size() != 2)
        return std::nullopt;
    return geom::Vec2{at[0].toDouble(), at[1].toDouble()};
}

} // namespace

CheckPanel::CheckPanel(ProjectClient& client, QWidget* parent)
    : QFrame(parent), m_client(&client), m_title(new QLabel), m_old(new QLabel),
      m_list(new QTreeWidget) {
    setFrameShape(QFrame::StyledPanel);
    setAutoFillBackground(true);
    m_title->setObjectName(text("found"));
    m_title->setTextFormat(Qt::PlainText);
    m_title->setWordWrap(true);
    m_old->setObjectName(text("old"));
    m_old->setText(tr("The project has changed since."));
    m_old->hide();
    auto* again = new QPushButton(tr("Check Again"));
    auto* close = new QPushButton(tr("Close"));
    auto* row = new QHBoxLayout;
    row->addWidget(m_title, 1);
    row->addWidget(m_old);
    row->addWidget(again);
    row->addWidget(close);

    m_list->setObjectName(text("findings"));
    m_list->setHeaderHidden(true);
    m_list->setColumnCount(2);
    m_list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_list->setExpandsOnDoubleClick(false);
    m_list->setUniformRowHeights(true);
    m_list->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    auto* column = new QVBoxLayout(this);
    column->addLayout(row);
    column->addWidget(m_list);
    setMaximumHeight(190);

    connect(again, &QPushButton::clicked, this, &CheckPanel::checkAsked);
    connect(close, &QPushButton::clicked, this, &CheckPanel::closed);
    connect(m_list, &QTreeWidget::itemSelectionChanged, this, &CheckPanel::choose);
    // Not itemActivated, which is a single click on some systems.
    connect(m_list, &QTreeWidget::itemDoubleClicked, this, [this](const QTreeWidgetItem* item) {
        if (const auto at = placeOf(item->data(0, kFinding).toJsonObject()))
            emit zoomAsked(*at);
    });
}

CheckPanel::~CheckPanel() {
    if (m_client)
        m_client->cancel(m_ticket);
}

void CheckPanel::check(const doc::Id& sheet) {
    if (!m_client)
        return;
    m_client->cancel(m_ticket);
    m_checked = 0;
    m_old->hide();
    {
        // The selection in the drawing stays.
        const QSignalBlocker blocker(m_list);
        m_list->clear();
    }
    m_list->setEnabled(false);
    m_title->setText(tr("Checking..."));
    m_ticket =
        m_client->command(text("project.check"),
                          {{text("objects"), text("sheet=") + sheet}, {text("limit"), kMostListed}},
                          [self = QPointer(this), round = ++m_round](const auto& outcome) {
                              if (self && self->m_round == round)
                                  self->checked(outcome);
                          });
}

void CheckPanel::setShown(std::int64_t revision) {
    m_shown = revision;
    m_old->setVisible(m_checked > 0 && m_shown > m_checked);
}

void CheckPanel::checked(const ProjectClient::Outcome& outcome) {
    if (const auto* error = std::get_if<proto::RpcError>(&outcome)) {
        m_title->setText(error->message);
        return;
    }
    const auto& result = std::get<QJsonObject>(outcome);
    list(result.value(text("value")).toObject());
    m_checked = result.value(text("revision")).toInteger();
    setShown(m_shown);
}

void CheckPanel::list(const QJsonObject& value) {
    const qint64 total = value.value(text("total")).toInteger();
    QString title = total > 0
                        ? tr("Found: %1. Click to select, double-click to look closer.").arg(total)
                        : tr("Nothing was found that would go wrong.");
    if (!value.value(text("complete")).toBool())
        title += u' ' + tr("There was too much to look at everything.");
    m_title->setText(title);
    m_list->setEnabled(true);

    std::map<QString, QTreeWidgetItem*> headings;
    const QJsonObject counts = value.value(text("counts")).toObject();
    for (const Kind& kind : kKinds)
        if (const qint64 count = counts.value(text(kind.name)).toInteger(); count > 0) {
            auto* heading = new QTreeWidgetItem(m_list);
            heading->setText(0, tr("%1 (%2)").arg(tr(kind.title)).arg(count));
            headings[text(kind.name)] = heading;
        }
    const auto number = [](const QJsonValue& of) { return lengthText(of.toDouble()); };
    for (const QJsonValue& each : value.value(text("findings")).toArray()) {
        const QJsonObject finding = each.toObject();
        const QString kind = finding.value(text("kind")).toString();
        const auto heading = headings.find(kind);
        if (heading == headings.end())
            continue;
        auto* item = new QTreeWidgetItem(heading->second);
        item->setData(0, kFinding, finding);
        if (const auto at = placeOf(finding))
            item->setText(0, tr("X %1, Y %2").arg(lengthText(at->x), lengthText(at->y)));
        const QJsonValue count = finding.value(text("count"));
        QString size;
        if (kind == u"outside" && finding.value(text("entirely")).toBool())
            size = tr("all of it");
        else if (kind == u"outside")
            size = tr("%1 mm over the edge").arg(number(finding.value(text("distance"))));
        else if (kind == u"gap" || kind == u"open")
            size = tr("%1 mm apart").arg(number(finding.value(text("distance"))));
        else if (kind == u"overlap")
            size = tr("along %1 mm").arg(number(finding.value(text("length"))));
        else if (kind == u"self_crossing")
            size = tr("at %1 places").arg(count.toInteger());
        else if (kind == u"tiny")
            size = tr("%1, the shortest has %2 mm")
                       .arg(count.toInteger())
                       .arg(number(finding.value(text("length"))));
        item->setText(1, size);
    }
    for (const auto& [kind, heading] : headings) {
        const qint64 more = counts.value(kind).toInteger() - heading->childCount();
        if (more > 0) {
            auto* rest = new QTreeWidgetItem(heading);
            rest->setText(0, tr("And %1 more").arg(more));
            rest->setFlags(Qt::ItemIsEnabled);
        }
    }
    // A list of hundreds would hide the kinds below it.
    if (headings.size() == 1)
        headings.begin()->second->setExpanded(true);
}

void CheckPanel::choose() {
    IdSet objects;
    std::vector<geom::Vec2> places;
    const auto add = [&](const QTreeWidgetItem& item) {
        const QJsonObject finding = item.data(0, kFinding).toJsonObject();
        for (const QJsonValue& id : finding.value(text("objects")).toArray())
            objects.insert(id.toString());
        if (const auto at = placeOf(finding))
            places.push_back(*at);
    };
    const auto items = m_list->selectedItems();
    for (const QTreeWidgetItem* item : items) {
        add(*item);
        // The heading stands for all below it.
        for (int i = 0; i < item->childCount(); ++i)
            if (!item->child(i)->isSelected())
                add(*item->child(i));
    }
    emit chosen(objects, places);
}

void CheckPanel::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape)
        emit closed();
    else
        QFrame::keyPressEvent(event);
}

} // namespace hobel::shell
