// SPDX-License-Identifier: EUPL-1.2
#include "shell/unsaved_dialog.h"

#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QLocale>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>

namespace hobel::shell {

namespace {

// Why the changes cannot be recovered now, and what helps. A later program may know more states.
QString reasonOf(QStringView state, const QString& record) {
    const QString file = QDir::toNativeSeparators(record);
    if (state == u"no_folder")
        return UnsavedDialog::tr("Its folder is not there. If it is on a disk that is not "
                                 "connected, connect it and try again.");
    if (state == u"other_file")
        return UnsavedDialog::tr("Its file cannot be used as it is: a link or something else is in "
                                 "its place, it has a second name, or its folder cannot be "
                                 "entered. Put that right and try again.");
    if (state == u"other_version")
        return UnsavedDialog::tr("Another version of the program has to recover it.");
    if (state == u"unreadable")
        return UnsavedDialog::tr("What was written down cannot be read: %1").arg(file);
    return UnsavedDialog::tr("This program cannot recover it: %1").arg(file);
}

} // namespace

std::optional<Unsaved> readUnsaved(const QByteArray& written) {
    const QJsonValue projects =
        QJsonDocument::fromJson(written).object().value(QStringLiteral("projects"));
    if (!projects.isArray())
        return std::nullopt;
    Unsaved all;
    const QJsonArray items = projects.toArray();
    for (const QJsonValue& item : items) {
        const QString text = item[QStringLiteral("path")].toString();
        const QString state = item[QStringLiteral("state")].toString();
        const bool isDamaged = state == u"damaged";
        const QDateTime changed =
            QDateTime::fromString(item[QStringLiteral("changed")].toString(), Qt::ISODate);
        if (!isDamaged && state != u"unsaved") {
            const bool hasFile = !item[QStringLiteral("untitled")].toBool();
            all.left.push_back({hasFile ? text : QString(), changed,
                                reasonOf(state, item[QStringLiteral("record")].toString())});
            continue;
        }
        if (const auto untitled = proto::ProjectPath::readUntitled(text)) {
            all.projects.push_back({*untitled, changed, isDamaged});
            continue;
        }
        // It may have been deleted since.
        auto path = proto::ProjectPath::of(text, proto::ProjectPath::For::Existing);
        if (!path)
            path = proto::ProjectPath::of(text, proto::ProjectPath::For::New);
        if (path)
            all.projects.push_back({path.value(), changed, isDamaged});
        else // Its folder has gone since.
            all.left.push_back({text, changed, path.error().message});
    }
    return all;
}

UnsavedDialog::UnsavedDialog(const Unsaved& unsaved, QWidget* parent)
    : QDialog(parent), m_list(new QListWidget) {
    setWindowTitle(tr("Recover Unsaved Projects"));
    const bool canRecover = !unsaved.projects.empty();
    auto* about = new QLabel(
        canRecover ? tr("These projects have changes from before a crash that were not saved. If "
                        "you do not want them, recover the project and close it without saving.")
                   : tr("These projects have changes from before a crash that were not saved, but "
                        "they cannot be recovered at the moment. The changes are kept."));
    about->setObjectName(QStringLiteral("about"));
    about->setTextFormat(Qt::PlainText);
    about->setWordWrap(true);
    m_list->setObjectName(QStringLiteral("projects"));
    m_list->setWordWrap(true);
    const auto lineOf = [](const QString& name, const QDateTime& changed) {
        return tr("%1, last changed %2")
            .arg(name, QLocale().toString(changed.toLocalTime(), QLocale::ShortFormat));
    };
    const auto folderOf = [](const QFileInfo& file) {
        return u'\n' + QDir::toNativeSeparators(file.path());
    };
    for (const UnsavedProject& each : unsaved.projects) {
        const bool isUntitled = each.path.isUntitled();
        const QFileInfo file(each.path.file());
        QString line = lineOf(isUntitled ? tr("Untitled") : file.completeBaseName(), each.changed);
        if (each.isDamaged)
            line = tr("%1 (damaged)").arg(line);
        if (!isUntitled)
            line += folderOf(file);
        auto* item = new QListWidgetItem(line, m_list);
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Checked);
        m_paths.push_back(each.path);
    }
    for (const LeftProject& each : unsaved.left) {
        const QFileInfo file(each.file);
        const bool isNamed = !each.file.isEmpty();
        const QString line =
            lineOf(isNamed ? file.completeBaseName() : tr("Unnamed project"), each.changed);
        // Without a box to tick. It can still be selected, so that keys reach it.
        auto* item = new QListWidgetItem(
            line + (isNamed ? folderOf(file) : QString()) + u'\n' + each.why, m_list);
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    }
    auto* buttons = new QDialogButtonBox;
    if (canRecover) {
        QPushButton* recover = buttons->addButton(tr("&Recover"), QDialogButtonBox::AcceptRole);
        recover->setObjectName(QStringLiteral("recover"));
        recover->setDefault(true);
        connect(m_list, &QListWidget::itemChanged, this,
                [this, recover] { recover->setEnabled(!chosen().empty()); });
    }
    buttons->addButton(canRecover ? tr("&Not Now") : tr("&Close"), QDialogButtonBox::RejectRole)
        ->setObjectName(QStringLiteral("notNow"));
    auto* column = new QVBoxLayout(this);
    column->addWidget(about);
    column->addWidget(m_list);
    column->addWidget(buttons);
    resize(480, 320);

    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

std::vector<proto::ProjectPath> UnsavedDialog::chosen() const {
    std::vector<proto::ProjectPath> paths;
    for (std::size_t i = 0; i < m_paths.size(); ++i)
        if (m_list->item(int(i))->checkState() == Qt::Checked)
            paths.push_back(m_paths[i]);
    return paths;
}

} // namespace hobel::shell
