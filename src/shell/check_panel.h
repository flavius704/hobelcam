// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/vec2.h"
#include "shell/project_client.h"
#include "shell/sheet_index.h"

#include <QFrame>
#include <QPointer>

#include <cstdint>
#include <vector>

class QLabel;
class QPushButton;
class QTreeWidget;

namespace hobel::shell {

// What project.check finds on one sheet. Those that are chosen in the list are selected in the
// drawing, so that they can be joined or removed.
class CheckPanel : public QFrame {
    Q_OBJECT
public:
    // Does nothing more once the client is gone.
    explicit CheckPanel(ProjectClient& client, QWidget* parent = nullptr);
    ~CheckPanel() override;

    void check(const doc::Id& sheet);
    // Which revision the window shows, as the list is about one of them.
    void setShown(std::int64_t revision);

signals:
    // The objects of the chosen findings, and where they are.
    void chosen(const hobel::shell::IdSet& objects, const std::vector<hobel::geom::Vec2>& places);
    void zoomAsked(hobel::geom::Vec2 place);
    void checkAsked();
    void closed();

protected:
    void keyPressEvent(QKeyEvent* event) override;

private:
    void checked(const ProjectClient::Outcome& outcome);
    void list(const QJsonObject& value);
    void choose();

    QPointer<ProjectClient> m_client;
    std::int64_t m_ticket = 0;  // of the command on its way
    int m_round = 0;            // replies to earlier ones are of no interest
    std::int64_t m_checked = 0; // the revision, or 0 while there is no list
    std::int64_t m_shown = 0;

    QLabel* m_title;
    QLabel* m_old;
    QTreeWidget* m_list;
};

} // namespace hobel::shell
