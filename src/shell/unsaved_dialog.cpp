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

std::optional<std::vector<UnsavedProject>> readUnsaved(const QByteArray& written) {
    const QJsonValue projects =
        QJsonDocument::fromJson(written).object().value(QStringLiteral("projects"));
    if (!projects.isArray())
        return std::nullopt;
    std::vector<UnsavedProject> all;
    const QJsonArray items = projects.toArray();
    for (const QJsonValue& item : items) {
        const QString text = item[QStringLiteral("path")].toString();
        const QString state = item[QStringLiteral("state")].toString();
        const bool isDamaged = state == u"damaged";
        if (!isDamaged && state != u"unsaved")
            continue;
        const QDateTime changed =
            QDateTime::fromString(item[QStringLiteral("changed")].toString(), Qt::ISODate);
        if (const auto untitled = proto::ProjectPath::readUntitled(text)) {
            all.push_back({*untitled, changed, isDamaged});
            continue;
        }
        // It may have been deleted since.
        auto path = proto::ProjectPath::of(text, proto::ProjectPath::For::Existing);
        if (!path)
            path = proto::ProjectPath::of(text, proto::ProjectPath::For::New);
        if (path)
            all.push_back({path.value(), changed, isDamaged});
    }
    return all;
}

UnsavedDialog::UnsavedDialog(const std::vector<UnsavedProject>& projects, QWidget* parent)
    : QDialog(parent), m_list(new QListWidget) {
    setWindowTitle(tr("Recover Unsaved Projects"));
    auto* about = new QLabel(tr("These projects have changes from before a crash that were not "
                                "saved. If you do not want them, recover the project and close it "
                                "without saving."));
    about->setTextFormat(Qt::PlainText);
    about->setWordWrap(true);
    m_list->setObjectName(QStringLiteral("projects"));
    for (const UnsavedProject& each : projects) {
        const bool isUntitled = each.path.isUntitled();
        const QFileInfo file(each.path.file());
        const QString name = isUntitled ? tr("Untitled") : file.completeBaseName();
        const QString time = QLocale().toString(each.changed.toLocalTime(), QLocale::ShortFormat);
        QString line = tr("%1, last changed %2").arg(name, time);
        if (each.isDamaged)
            line = tr("%1 (damaged)").arg(line);
        if (!isUntitled)
            line += u'\n' + QDir::toNativeSeparators(file.path());
        auto* item = new QListWidgetItem(line, m_list);
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Checked);
        m_paths.push_back(each.path);
    }
    auto* buttons = new QDialogButtonBox;
    QPushButton* recover = buttons->addButton(tr("&Recover"), QDialogButtonBox::AcceptRole);
    recover->setObjectName(QStringLiteral("recover"));
    recover->setDefault(true);
    buttons->addButton(tr("&Not Now"), QDialogButtonBox::RejectRole)
        ->setObjectName(QStringLiteral("notNow"));
    auto* column = new QVBoxLayout(this);
    column->addWidget(about);
    column->addWidget(m_list);
    column->addWidget(buttons);
    resize(480, 320);

    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(m_list, &QListWidget::itemChanged, this,
            [this, recover] { recover->setEnabled(!chosen().empty()); });
}

std::vector<proto::ProjectPath> UnsavedDialog::chosen() const {
    std::vector<proto::ProjectPath> paths;
    for (std::size_t i = 0; i < m_paths.size(); ++i)
        if (m_list->item(int(i))->checkState() == Qt::Checked)
            paths.push_back(m_paths[i]);
    return paths;
}

} // namespace hobel::shell
