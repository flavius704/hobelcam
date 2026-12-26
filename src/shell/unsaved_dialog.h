// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "proto/project_path.h"

#include <QByteArray>
#include <QDateTime>
#include <QDialog>

#include <optional>
#include <vector>

class QListWidget;

namespace hobel::shell {

struct UnsavedProject {
    proto::ProjectPath path;
    QDateTime changed;
    bool isDamaged = false;
};

// It cannot be recovered as it is now.
struct LeftProject {
    QString file; // empty if it is not known or there never was one
    QDateTime changed;
    QString why;
};

struct Unsaved {
    std::vector<UnsavedProject> projects;
    std::vector<LeftProject> left;
};

// What `hobel unsaved --json` has written. Nothing if it is not that.
std::optional<Unsaved> readUnsaved(const QByteArray& written);

// Asks which projects to recover after a crash. Those not chosen are kept, and offered again.
// Those that cannot be recovered are listed behind them with the reason.
class UnsavedDialog : public QDialog {
    Q_OBJECT
public:
    explicit UnsavedDialog(const Unsaved& unsaved, QWidget* parent = nullptr);

    std::vector<proto::ProjectPath> chosen() const;

private:
    std::vector<proto::ProjectPath> m_paths; // the first of the list, in its order
    QListWidget* m_list;
};

} // namespace hobel::shell
