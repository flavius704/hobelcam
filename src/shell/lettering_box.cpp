// SPDX-License-Identifier: EUPL-1.2
#include "shell/lettering_box.h"

#include <QComboBox>
#include <QFontComboBox>
#include <QFontDatabase>
#include <QFontInfo>
#include <QGridLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QSettings>
#include <QSignalBlocker>
#include <QTextCursor>
#include <QTextDocument>

#include "text/outline.h"

#include <algorithm>
#include <cstdlib>
#include <tuple>

namespace hobel::shell {
namespace {

QString text(const char* latin1) {
    return QString::fromLatin1(latin1);
}

constexpr const char* kFamily = "draw/text-family";
constexpr const char* kStyle = "draw/text-style";
constexpr const char* kAlign = "draw/text-align";

// What the system takes for these two, as a text without the name of a style is drawn. It can be a
// name that is not in the list: "SemiCondensed" for what stands there as "Regular".
QString systemStyle(const QString& family, int weight, bool isItalic) {
    QFont font(QStringList{family});
    font.setWeight(static_cast<QFont::Weight>(weight));
    font.setItalic(isItalic);
    font.setStyleStrategy(QFont::NoFontMerging);
    return QFontInfo(font).styleName();
}

// QFontDatabase::italic() does not count "Oblique".
bool isSlanted(const QString& family, const QString& style) {
    return QFontDatabase::font(family, style, 10).style() != QFont::StyleNormal;
}

// The one with this weight and slope, or nothing.
QString styleOf(const QString& family, int weight, bool isItalic) {
    const QStringList styles = QFontDatabase::styles(family);
    const auto fits = [&](const QString& style) {
        return QFontDatabase::weight(family, style) == weight &&
               isSlanted(family, style) == isItalic;
    };
    if (const QString taken = systemStyle(family, weight, isItalic);
        styles.contains(taken) && fits(taken))
        return taken;
    // The plainest has the shortest name: "Condensed Bold" is as bold as "Bold". The list itself
    // stands in the order of the files.
    QString same;
    for (const QString& style : styles)
        if (fits(style) && (same.isEmpty() || style.size() < same.size() ||
                            (style.size() == same.size() && style < same)))
            same = style;
    return same;
}

// The list also has names that only stand for a font, such as "Sans Serif", and no text can be
// drawn in those.
bool isInstalled(const QFontComboBox& list, const QString& family) {
    return list.findText(family) >= 0 &&
           !hobel::text::installedFont({family, {}}, QFont::Normal, false).family.isEmpty();
}

// The one that a person expects who has not chosen any.
QString plainStyle(const QString& family) {
    if (const QString plain = styleOf(family, QFont::Normal, false); !plain.isEmpty())
        return plain;
    // A family can be all light or all bold.
    const QStringList styles = QFontDatabase::styles(family);
    const QString taken = systemStyle(family, QFont::Normal, false);
    const auto rank = [&](const QString& style) {
        return std::tuple(
            isSlanted(family, style), style != taken,
            std::abs(QFontDatabase::weight(family, style) - static_cast<int>(QFont::Normal)),
            style.size(), style);
    };
    const auto plainest = std::ranges::min_element(styles, {}, rank);
    return plainest != styles.end() ? *plainest : QString();
}

} // namespace

// ---- The text

TextLines::TextLines(QWidget* parent) : QPlainTextEdit(parent) {
    setTabChangesFocus(true);
}

QString TextLines::written() const {
    return document()
        ->toRawText()
        .replace(QChar::ParagraphSeparator, u'\n')
        .replace(QChar::LineSeparator, u'\n');
}

bool TextLines::event(QEvent* event) {
    if (event->type() == QEvent::ShortcutOverride) {
        const auto* key = static_cast<const QKeyEvent*>(event);
        if ((key->matches(QKeySequence::Undo) && !document()->isUndoAvailable()) ||
            (key->matches(QKeySequence::Redo) && !document()->isRedoAvailable())) {
            event->ignore();
            return true;
        }
    }
    return QPlainTextEdit::event(event);
}

// ---- With its font

LetteringBox::LetteringBox(bool isAlong, QWidget* parent)
    : QWidget(parent), m_text(new TextLines), m_family(new QFontComboBox), m_style(new QComboBox),
      m_align(new QComboBox) {
    m_text->setObjectName(text("text"));
    m_family->setObjectName(text("family"));
    m_style->setObjectName(text("style"));
    m_align->setObjectName(text("align"));
    m_text->setAccessibleName(tr("Text"));
    m_text->setPlaceholderText(tr("Text"));
    // Three lines, as there is one box less than that beside it.
    m_text->setFixedHeight(3 * m_text->fontMetrics().lineSpacing() + m_text->height() -
                           m_text->viewport()->height() +
                           2 * static_cast<int>(m_text->document()->documentMargin()));
    // Those made of dots have no outline.
    m_family->setFontFilters(QFontComboBox::ScalableFonts);
    using Align = doc::TextAlign;
    for (const auto& [title, align] :
         {std::pair(tr("Left"), Align::Left), std::pair(tr("Centre"), Align::Center),
          std::pair(tr("Right"), Align::Right)})
        m_align->addItem(title, doc::alignName(align));

    const QSettings settings;
    const QString last = settings.value(text(kFamily)).toString();
    // The font of the desktop may be a name that only stands for one, such as "Sans Serif", and a
    // text needs the one that is installed. That of macOS is in no list, and the first of the
    // list can be anything, so two that are nearly everywhere come before it.
    const QString installed = QFontInfo(m_family->currentFont()).family();
    m_family->setCurrentIndex(0);
    for (const QString& family : {last, installed, text("Helvetica"), text("Arial")})
        if (!family.isEmpty() && isInstalled(*m_family, family)) {
            m_family->setCurrentFont(QFont(family));
            break;
        }
    m_wanted = settings.value(text(kStyle)).toString();
    showStyles();
    m_first = {m_family->currentFont().family(), m_wanted};
    m_align->setCurrentIndex(
        std::max(0, m_align->findData(settings.value(text(kAlign)).toString())));

    auto* grid = new QGridLayout(this);
    grid->setContentsMargins({});
    grid->addWidget(m_text, 0, 0, 2, 1);
    int row = 0;
    const auto add = [&](const QString& title, QWidget* box, int column, int columns) {
        auto* label = new QLabel(title);
        label->setBuddy(box);
        grid->addWidget(label, row, column);
        grid->addWidget(box, row, column + 1, 1, columns);
    };
    add(tr("Font:"), m_family, 1, 3);
    row = 1;
    add(tr("Style:"), m_style, 1, 1);
    add(tr("Align:"), m_align, 3, 1);
    if (isAlong) {
        m_side = new QComboBox;
        m_side->setObjectName(text("side"));
        m_side->setToolTip(tr("Which side of the line the letters stand on, seen along its "
                              "direction. On the right they are read the other way."));
        for (const auto& [title, side] : {std::pair(tr("Left"), doc::CurveSide::Left),
                                          std::pair(tr("Right"), doc::CurveSide::Right)})
            m_side->addItem(title, doc::sideName(side));
        add(tr("Side:"), m_side, 5, 1);
        connect(m_side, &QComboBox::activated, this, &LetteringBox::changed);
    }
    grid->setColumnStretch(0, 1);

    connect(m_text, &TextLines::textChanged, this, &LetteringBox::changed);
    connect(m_family, &QFontComboBox::currentFontChanged, this, [this] {
        showStyles();
        emit changed();
    });
    connect(m_family, &QComboBox::activated, this, &LetteringBox::fontChosen);
    connect(m_style, &QComboBox::activated, this, [this] {
        m_wanted = m_style->currentText();
        emit changed();
        emit fontChosen();
    });
    connect(m_align, &QComboBox::activated, this, &LetteringBox::changed);
}

// Typing the name of a font chooses others on the way, which may not have the style.
void LetteringBox::showStyles() {
    const QString family = m_family->currentFont().family();
    m_style->clear();
    m_style->addItems(QFontDatabase::styles(family));
    const int same = m_style->findText(m_wanted, Qt::MatchExactly);
    m_style->setCurrentIndex(same >= 0 ? same : m_style->findText(plainStyle(family)));
}

Lettering LetteringBox::lettering() const {
    const QString family = m_family->currentFont().family();
    const QString style = m_style->currentText();
    return {m_text->written(), family, style,
            // The command takes no other one.
            std::clamp(QFontDatabase::weight(family, style), 1, 1000),
            QFontDatabase::italic(family, style),
            doc::alignNamed(m_align->currentData().toString()).value_or(doc::TextAlign::Left),
            m_side ? doc::sideNamed(m_side->currentData().toString()).value_or(doc::CurveSide::Left)
                   : doc::CurveSide::Left};
}

void LetteringBox::showText(const QString& text) {
    if (text == m_text->written())
        return;
    const QSignalBlocker blocker(m_text);
    m_text->setPlainText(text);
    m_text->moveCursor(QTextCursor::End);
}

void LetteringBox::showAlign(doc::TextAlign align) {
    m_align->setCurrentIndex(std::max(0, m_align->findData(doc::alignName(align))));
}

void LetteringBox::showSide(doc::CurveSide side) {
    if (m_side)
        m_side->setCurrentIndex(std::max(0, m_side->findData(doc::sideName(side))));
}

bool LetteringBox::show(const Lettering& lettering) {
    const QSignalBlocker blocker(this);
    showText(lettering.text);
    m_text->document()->clearUndoRedoStacks();
    showAlign(lettering.align);
    showSide(lettering.side);
    return showFont(lettering);
}

std::optional<LetteringBox::Font> LetteringBox::listed(const Lettering& lettering) const {
    QString family = lettering.family;
    QString same = lettering.style;
    if (!isInstalled(*m_family, family) ||
        (!same.isEmpty() && !QFontDatabase::styles(family).contains(same))) {
        // By the names in the list: the others can be in another language.
        const auto listed =
            hobel::text::installedFont({family, same}, lettering.weight, lettering.isItalic);
        if (!listed.family.isEmpty()) {
            family = listed.family;
            same = listed.style;
        }
    }
    if (!isInstalled(*m_family, family))
        return std::nullopt;
    if (same.isEmpty())
        same = styleOf(family, lettering.weight, lettering.isItalic);
    return Font{family, same};
}

void LetteringBox::show(const Font& font) {
    m_family->setCurrentFont(QFont(font.family));
    m_wanted = font.style;
    showStyles();
}

bool LetteringBox::showFont(const Lettering& lettering) {
    const QSignalBlocker blocker(this);
    const auto font = listed(lettering);
    show(font.value_or(m_first));
    return font && !font->style.isEmpty() && m_style->currentText() == font->style;
}

bool LetteringBox::hasFont(const Lettering& lettering) const {
    const auto font = listed(lettering);
    return font && !font->style.isEmpty() &&
           QFontDatabase::styles(font->family).contains(font->style);
}

void LetteringBox::showAgain(const Lettering& lettering) {
    if (show(lettering) || isInstalled(*m_family, lettering.family))
        return;
    const QSignalBlocker blocker(this);
    m_family->setCurrentIndex(m_family->findText(lettering.family));
    m_wanted = lettering.style;
    showStyles();
}

void LetteringBox::setFocusToText() {
    m_text->setFocus();
}

int LetteringBox::place() const {
    return m_text->textCursor().position();
}

void LetteringBox::setPlace(int place) {
    QTextCursor cursor = m_text->textCursor();
    cursor.setPosition(place);
    m_text->setTextCursor(cursor);
}

void LetteringBox::selectText() {
    m_text->selectAll();
}

void LetteringBox::remember(const Lettering& lettering) {
    QSettings settings;
    settings.setValue(text(kFamily), lettering.family);
    settings.setValue(text(kStyle), lettering.style);
    settings.setValue(text(kAlign), doc::alignName(lettering.align));
}

} // namespace hobel::shell
