// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "shell/handles.h"
#include "shell/path_tools.h"
#include "shell/transformer.h"

#include <QFrame>

#include <array>
#include <cstddef>
#include <optional>

class QBoxLayout;
class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QToolButton;

namespace hobel::shell {

class NumberLine;

// Moves, turns and sizes the selected objects by numbers, all of them about one point. It shows
// where that is and how large they are, until a person types something else.
class TransformPanel : public QFrame {
    Q_OBJECT
public:
    // It must live longer.
    explicit TransformPanel(const Transformer& transformer, QWidget* parent = nullptr);

    // Something about the transformer has changed. What was typed for other objects is gone.
    void refresh(bool areOthers);
    void setPicking(bool isPicking); // a click in the picture gives the point
    void setFocusToFirst();
    // What the mouse is doing to them, and where that brings the reference point. Nothing for both
    // once it has done it, or has given up.
    void follow(const std::optional<Pull>& pull, const std::optional<geom::Vec2>& point);
    // The pull is asked for, also if it is done later. What was typed before it no longer counts.
    void forgetTyped();
    bool isProportional() const;

    // Where the point was chosen the last time.
    static Anchor remembered();
    static QString whyTooFar();

signals:
    void asked(const hobel::shell::TransformOrder& order);
    void anchorAsked(hobel::shell::Anchor anchor);
    void pickAsked(bool isPicking);
    void proportionalChanged(bool isProportional);
    void escaped();
    void closed();

protected:
    void keyPressEvent(QKeyEvent* event) override;

private:
    using Kind = TransformOrder::Kind;
    enum class State {
        Shown, // how it is
        Typed,
        Sent // typed and asked for, so it will soon be how it is
    };
    struct Part {
        const PathField* field = nullptr;
        NumberLine* line = nullptr;
        State state = State::Shown;
    };

    void add(std::size_t part, QBoxLayout& row);
    QPushButton* addButton(Kind kind, const QString& title, const char* name, QBoxLayout& row);
    void typed(std::size_t part);
    std::optional<double> shownValue(std::size_t part) const; // of a size or a place
    bool isClockwise() const;
    void showOther();                                         // the side of a size that goes along
    // Of what was typed. Nothing if it is no number that will do.
    std::optional<TransformOrder> order(Kind kind, QString* why = nullptr) const;
    void look();
    void ask(Kind kind);

    const Transformer& m_transformer;
    std::array<Part, 9> m_parts;
    std::array<QPushButton*, 8> m_buttons{}; // by kind
    std::array<QToolButton*, kAnchors> m_anchors{};
    QPushButton* m_pick;
    QComboBox* m_unit;
    QComboBox* m_direction; // of a turn
    QCheckBox* m_isProportional;
    QLabel* m_hint;
    // What stood there before the mouse began to pull.
    struct Before {
        geom::Bounds box;
        std::optional<geom::Vec2> point;
        std::array<State, 9> states;
        std::array<QString, 9> texts;
    };
    std::optional<Before> m_before;
};

} // namespace hobel::shell
