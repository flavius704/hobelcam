// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QByteArray>
#include <QList>
#include <QPointF>

#include <vector>

namespace hobel::text {

// The places a font gives its accents, from its table "GPOS": an anchor on the letter and one on
// the accent come to lie on each other.
//
// Needed because Qt 6.11 with FreeType sets some accents wrong. Where an anchor also names a point
// of the outline, Qt counts the height of that point downwards. In DejaVu Sans the macron of an
// "a" with ogonek ends up below the letter.
class Anchors {
public:
    // The whole table, or nothing if the font has none.
    explicit Anchors(QByteArray gpos);

    // Moves those glyphs of a run to where the font wants them that are exactly where this fault
    // puts them, with the accents that stand on them. All others stay, also once Qt is right.
    // The positions are in units of the font with y downwards, and the starts say which glyphs
    // belong to one letter: neighbours with the same number. All go from left to right, so that the
    // accents of text that is read the other way come before their letter.
    //
    // It goes by the places alone, as Qt does not tell which rule of the font it took. In a font
    // with many rules an accent can by chance be where another one wants it, and stays there.
    // After too many steps, which only broken fonts need, all others stay as well.
    QList<QPointF> setRight(const QList<quint32>& glyphs, const QList<qsizetype>& starts,
                            QList<QPointF> positions, bool isRightToLeft = false);

private:
    // Accents on letters, on joined letters, or on other accents.
    enum class On { Letter, Joined, Accent };
    struct Subtable {
        On on = On::Letter;
        qsizetype at = 0;
    };
    struct Anchor {
        double x = 0.0;
        double y = 0.0; // upwards
        bool namesPoint = false;
    };

    qsizetype number(qsizetype at) const;
    double signedNumber(qsizetype at) const;
    qsizetype covered(qsizetype coverage, quint32 glyph) const;
    Anchor anchor(qsizetype at) const;
    bool isAccent(quint32 glyph) const;
    std::vector<Anchor> anchorsOf(const Subtable& table, quint32 glyph, qsizetype kind) const;

    QByteArray m_gpos;
    std::vector<Subtable> m_subtables; // in the order of the font
    qsizetype m_steps = 0;             // of all calls, since spaced text has one for every letter
};

} // namespace hobel::text
