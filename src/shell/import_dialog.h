// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"
#include "geom/bounds.h"
#include "shell/project_client.h"

#include <QDialog>

#include <cstdint>
#include <optional>

class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QSpinBox;
class QTreeWidget;

namespace hobel::shell {

// Puts a file on a sheet, after showing what would come: how large it is, on which layers, and
// what is not in it as it was in the file. All of it comes from the host, which reads the file
// each time an answer here changes. This never looks into the file itself.
class ImportDialog : public QDialog {
    Q_OBJECT
public:
    // The client must live longer, or be Ended before.
    ImportDialog(ProjectClient& client, QString path, doc::Id sheet, doc::Size size,
                 QWidget* parent = nullptr);

    // While the file is being put on the sheet this only asks the host to stop. The dialog then
    // closes when the host has, or when this is called again.
    void reject() override;

signals:
    // The result of the command, and what the project was like before.
    void imported(const QJsonObject& result, const hobel::proto::ViewPtr& before);

private:
    enum class State {
        Reading,  // to show it
        Shown,    // and can be imported
        Failed,   // cannot
        Importing // for good
    };
    QJsonObject args() const;
    void look();
    void import();
    void looked(const ProjectClient::Outcome& outcome);
    void finished(const ProjectClient::Outcome& outcome, const proto::ViewPtr& before);
    bool forgetPages(const ProjectClient::Outcome& outcome);
    void showResult(const QJsonObject& value);
    void showPlace();
    void showRefusal(const proto::RpcError& error);
    void showUnits(const QJsonObject& found);
    void setState(State state);
    std::optional<geom::Vec2> place() const; // for the lower left corner, or as in the file

    ProjectClient& m_client;
    QString m_path;
    doc::Id m_sheet;
    doc::Size m_sheetSize;

    State m_state = State::Reading;
    std::int64_t m_ticket = 0; // of the command on its way
    int m_round = 0;           // replies to earlier ones are of no interest
    bool m_isLeaving = false;
    // What was shown last: where the file has it, in mm.
    geom::Bounds m_bounds;
    bool m_hasPages = false;
    bool m_takesLayersBy = false;

    QFormLayout* m_form;
    QLabel* m_size;
    QLabel* m_warning;
    QComboBox* m_units;
    QSpinBox* m_page;
    QComboBox* m_layersBy;
    QComboBox* m_place;
    QCheckBox* m_merge;
    QTreeWidget* m_layers;
    QLabel* m_notesTitle;
    QPlainTextEdit* m_notes;
    QProgressBar* m_progress;
    QPushButton* m_import;
};

} // namespace hobel::shell
