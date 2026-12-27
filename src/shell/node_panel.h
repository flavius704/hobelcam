// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "shell/node_editors.h"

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
    void refresh(const NodeEditors& nodes, const QString& why);
    // The node could not go where the numbers say.
    void takeBack();

signals:
    void asked(hobel::shell::NodeAction action);
    // Only what was typed: the node can be elsewhere by the time that its turn comes.
    void moveAsked(std::optional<double> x, std::optional<double> y);
    void cutAsked();
    void escaped();
    void keyboardLeft(); // what had it can do nothing now
    void closed();

protected:
    void keyPressEvent(QKeyEvent* event) override;

private:
    void askMove();
    void showPlace();

    std::array<QToolButton*, kNodeActions> m_actions{};
    QToolButton* m_cut;
    NumberLine* m_x;
    NumberLine* m_y;
    QLabel* m_hint;
    std::optional<geom::Vec2> m_place; // that is shown
};

} // namespace hobel::shell
