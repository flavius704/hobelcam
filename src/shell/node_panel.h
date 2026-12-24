// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "shell/node_editor.h"

#include <QFrame>

#include <array>
#include <optional>

class QLabel;
class QPushButton;
class QToolButton;

namespace hobel::shell {

class NumberLine;

// What can be done to the chosen nodes and segments, and where the only one is.
class NodePanel : public QFrame {
    Q_OBJECT
public:
    explicit NodePanel(QWidget* parent = nullptr);

    // `why` is said if there is nothing to edit.
    void refresh(const NodeEditor& editor, const QString& why);

signals:
    void asked(hobel::shell::NodeAction action);
    void moveAsked(hobel::geom::Vec2 to);
    void cutAsked();
    void escaped();
    void closed();

protected:
    void keyPressEvent(QKeyEvent* event) override;

private:
    void askMove();

    std::array<QToolButton*, kNodeActions> m_actions{};
    QToolButton* m_cut;
    NumberLine* m_x;
    NumberLine* m_y;
    QLabel* m_hint;
    std::optional<geom::Vec2> m_place; // that is shown
};

} // namespace hobel::shell
