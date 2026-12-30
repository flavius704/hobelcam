// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "shell/shape_numbers.h"

#include <QFrame>

#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <vector>

class QBoxLayout;
class QLabel;
class QPushButton;

namespace hobel::shell {

class LetteringBox;
class NumberLine;

// The numbers of one shape that was drawn, and for a text also what it says and its font. A person
// types others and the shape follows.
class ShapePanel : public QFrame {
    Q_OBJECT
public:
    explicit ShapePanel(QWidget* parent = nullptr);

    // What is being typed for the same shape stays. Without a shape `why` is said instead.
    void take(std::optional<ShapeNumbers> shape, const QString& why = {});
    const std::optional<ShapeNumbers>& shape() const { return m_shape; }
    // What brings about what was typed, if that is anything.
    std::optional<ShapeNumbers::Call> call() const;
    // It is on its way. From here on Undo is about that, and the next numbers are about the shape
    // as it will be.
    void follow(const ShapeNumbers::Call& call);
    // It was refused. What was typed is there again, to be put right, with what was typed since.
    void takeBack();
    void setFocusToFirst();
    // The text was written anew, and nobody has asked for the change yet.
    bool isTextChanged() const;
    QString words() const;
    // All that were written anew and not asked for, also of texts that are not selected any more.
    QStringList waitingWords() const;
    // Something else was typed about one of the shapes that were selected before.
    bool isWaiting(const std::function<bool(const doc::Id&)>& isThere) const;
    QJsonArray waitingParts() const; // all of it, to be compared

signals:
    void asked(); // for the change
    void escaped();
    void closed();
    void putOff(); // Another shape is there. What was typed waits until this one is again.

protected:
    void keyPressEvent(QKeyEvent* event) override;

private:
    void build(); // the fields for this kind of shape
    void add(const PathField& field, QBoxLayout& row);
    void showNumbers(bool areOthers);
    // What the person did to the fields.
    struct Typed {
        const DrawTool* tool = nullptr;
        std::vector<std::optional<QString>> lines; // those that something was typed in
        std::optional<ShapeNumbers::Rewritten> text;

        bool isAny() const;
    };
    Typed typed() const;
    void putBack(const Typed& before, const Typed& since);
    void followOthers();
    std::optional<ShapeNumbers::Call> call(QString& why) const;
    bool hasKeyboard() const; // one of the fields
    void look();

    std::optional<ShapeNumbers> m_shape;
    QString m_why;                    // there is none
    const DrawTool* m_tool = nullptr; // that the fields are for
    QLabel* m_name;
    QLabel* m_hint;
    QPushButton* m_apply;
    QWidget* m_fields = nullptr;
    std::vector<NumberLine*> m_lines;
    LetteringBox* m_lettering = nullptr; // only for a text
    // What the box had in it before the person did anything. The box can only show what is
    // installed, so this is not always what the text has.
    std::optional<ShapeNumbers::Rewritten> m_written;
    Lettering m_followed;      // what the text had when the box last took over its font
    bool m_isFontHere = false; // the one the text has now, which others can change meanwhile
    struct Before {
        ShapeNumbers shape;
        Typed typed;
    };
    std::optional<Before> m_before; // follow(), until the shape is as that says
    std::map<doc::Id, Typed> m_waiting; // about shapes that are not selected now
};

} // namespace hobel::shell
