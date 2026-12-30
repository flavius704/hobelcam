// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "shell/draw_tool.h"

#include <QPlainTextEdit>
#include <QWidget>

#include <optional>

class QComboBox;
class QFontComboBox;

namespace hobel::shell {

// Several lines. Undo is about the project when there is nothing to take back here.
class TextLines : public QPlainTextEdit {
    Q_OBJECT
public:
    explicit TextLines(QWidget* parent = nullptr);
    // As a person sees it: spaces that do not break stay what they are.
    QString written() const;

protected:
    bool event(QEvent* event) override;
};

// What a text says, its font and how it is aligned.
class LetteringBox : public QWidget {
    Q_OBJECT
public:
    // With the font of the last time. A text along a line has a side of it too.
    explicit LetteringBox(bool isAlong, QWidget* parent = nullptr);

    Lettering lettering() const;
    // Says nothing about it, and leaves alone what is the same already.
    void showText(const QString& text);
    void showAlign(doc::TextAlign align);
    void showSide(doc::CurveSide side);
    // The same for all of it, as something new that Undo does not go behind. False if this font is
    // not installed. Then it shows the one it began with, not what was chosen for another text.
    bool show(const Lettering& lettering);
    // Only the font.
    bool showFont(const Lettering& lettering);
    bool hasFont(const Lettering& lettering) const;
    // What lettering() has given before. Its font is what somebody chose here, so it stays, also if
    // it is one of the list that is not installed.
    void showAgain(const Lettering& lettering);
    void setFocusToText();
    // Of the cursor in the text.
    int place() const;
    void setPlace(int place);
    void selectText(); // all of it
    static void remember(const Lettering& lettering);

signals:
    void changed();
    void fontChosen(); // by the person, also if it is the one that was shown

private:
    struct Font {
        QString family;
        QString style;
    };
    // As the lists have it, or nothing if this font is not installed.
    std::optional<Font> listed(const Lettering& lettering) const;
    void show(const Font& font);
    void showStyles();

    TextLines* m_text;
    QFontComboBox* m_family;
    QComboBox* m_style;
    QString m_wanted; // the style that was chosen, also while a font without it is there
    Font m_first;
    QComboBox* m_align;
    QComboBox* m_side = nullptr; // only along a line
};

} // namespace hobel::shell
