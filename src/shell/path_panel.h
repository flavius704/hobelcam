// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/vec2.h"
#include "shell/path_tools.h"
#include "shell/project_client.h"

#include <QFrame>
#include <QPointer>
#include <QTimer>

#include <cstdint>
#include <vector>

class QBoxLayout;
class QLabel;
class QPushButton;

namespace hobel::shell {

// Asks what a path tool needs to know, and shows what it would do with the selected objects
// before it does it. The drawing and the selection stay in use meanwhile, and after each change
// it looks again.
class PathPanel : public QFrame {
    Q_OBJECT
public:
    // Does nothing more once the client is gone. `tool` is one of those in
    // path_tools.h.
    PathPanel(ProjectClient& client, const PathTool& tool, QWidget* parent = nullptr);
    ~PathPanel() override;

    // The objects that it is about, from the back, which can be none.
    void take(std::vector<doc::Id> objects);
    void setFocusToFirst();

signals:
    // `args` without the objects.
    void applied(const QJsonObject& args);
    void closed();
    void placesFound(const std::vector<hobel::geom::Vec2>& places);

protected:
    void keyPressEvent(QKeyEvent* event) override;

private:
    // One of the fields of the tool, with the widget for it.
    struct Part {
        const PathField* field;
        QWidget* widget;
    };
    void add(const PathField& field, QBoxLayout& row);
    // Nothing, and why, while something that is typed is not as it has to be.
    std::optional<QJsonObject> args(QString* why = nullptr) const;
    static QString whatItNeeds(const PathField& field);
    void look();                             // soon
    void lookNow();
    void looked(const ProjectClient::Outcome& outcome);
    void showResult(const QString& result, const QString& left, bool canApply);
    void apply();

    QPointer<ProjectClient> m_client;
    const PathTool& m_tool;
    std::vector<doc::Id> m_objects;
    QTimer m_soon;
    std::int64_t m_ticket = 0; // of the command on its way
    int m_round = 0;           // replies to earlier ones are of no interest

    std::vector<Part> m_parts;
    QLabel* m_result;
    QLabel* m_left;
    QPushButton* m_apply;
};

} // namespace hobel::shell
