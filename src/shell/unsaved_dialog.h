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

// What `hobel unsaved --json` has written, without those that another version of the program has
// to recover. Nothing if it is not that.
std::optional<std::vector<UnsavedProject>> readUnsaved(const QByteArray& written);

// Asks which projects to recover after a crash. Those not chosen are kept, and offered again.
class UnsavedDialog : public QDialog {
    Q_OBJECT
public:
    explicit UnsavedDialog(const std::vector<UnsavedProject>& projects, QWidget* parent = nullptr);

    std::vector<proto::ProjectPath> chosen() const;

private:
    std::vector<proto::ProjectPath> m_paths; // in the order of the list
    QListWidget* m_list;
};

} // namespace hobel::shell
