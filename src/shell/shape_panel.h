// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "shell/shape_numbers.h"
#include "shell/shape_typing.h"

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
    // False if it is not in the fields but waits for its shape, or if there is nothing to take
    // back.
    bool takeBack();
    void setFocusToFirst();
    // The text was written anew, and nobody has asked for the change yet.
    bool isTextChanged() const;
    QString words() const;
    // All that were written anew and not asked for, also of texts that are not selected any more.
    QStringList waitingWords() const;
    const WaitingTyping& waiting() const { return m_waiting; }
    // Numbers, a font and the like that are typed and not applied, about any shape.
    // They need not be of a kind that can be applied.
    bool isAnyButWords() const;
    QJsonArray parts() const; // all that is typed, to be compared
    // The words on their way to the host are also in what was written since, so that nothing is
    // lost without them.
    bool areSentWordsKept() const;
    void setWaiting(WaitingTyping waiting) { m_waiting = std::move(waiting); }
    // The strip is about to go. This is all but the words, with or without what is typed about the
    // shape that it shows.
    WaitingTyping leave(bool isAll);

signals:
    void asked(); // for the change
    void escaped();
    void closed();
    // Another shape is there, or the same one as another kind. What was typed waits until it is as
    // before.
    void putOff(const doc::Id& shape);

protected:
    void keyPressEvent(QKeyEvent* event) override;

private:
    void build(); // the fields for this kind of shape
    void add(const PathField& field, QBoxLayout& row);
    void showNumbers(bool areOthers);
    QString numberOf(std::size_t field) const; // that it has, as it is shown
    ShapeTyping typed() const;
    void putBack(const ShapeTyping& before, const ShapeTyping& since);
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
    WaitingTyping m_waiting;
};

} // namespace hobel::shell
