// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "shell/draw_tool.h"

#include <QFrame>

#include <cstddef>
#include <optional>
#include <vector>

class QBoxLayout;
class QLabel;
class QPushButton;

namespace hobel::shell {

class LetteringBox;
class NumberLine;

// The numbers of what is being drawn. They follow the mouse, and a person can type them instead.
class DrawPanel : public QFrame {
    Q_OBJECT
public:
    explicit DrawPanel(const DrawTool& tool, QWidget* parent = nullptr);

    // `blocked` says why nothing can be drawn now, if that is so.
    void take(const Drawing& drawing, const QString& blocked);
    // Begins a number with what was typed over the picture: that of the size, or of the place if
    // there is no size yet.
    void beginNumber(const QString& first);
    // Null unless the tool draws a text.
    LetteringBox* lettering() const { return m_lettering; }

signals:
    void typed(std::size_t field, std::optional<double> number);
    // By Undo in the field, as far as it goes. The number is the one from before.
    void takenBack(std::size_t field, double shown);
    void pointAsked();
    void finishAsked();
    void escaped();
    void closed();
    // For a text: to place it the other way.
    void placeAsked(bool isAlong);

protected:
    void keyPressEvent(QKeyEvent* event) override;

private:
    void add(const PathField& field, QBoxLayout& row);
    void returnPressed();
    void enable(QPushButton& button, bool isEnabled);

    const DrawTool& m_tool;
    LetteringBox* m_lettering = nullptr;
    std::vector<NumberLine*> m_lines;
    QLabel* m_hint;
    QPushButton* m_point = nullptr; // only if it draws points
    QPushButton* m_finish;
    bool m_hasTypedPoint = false;
    std::size_t m_nextNumber = 0;
};

} // namespace hobel::shell
