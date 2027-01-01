// SPDX-License-Identifier: EUPL-1.2
// The outlines of a TrueType font as its maker drew them, read from the tables of the font. What
// the system gives can be changed by the small programs in the font that fit letters to the pixels
// of a screen: Windows and FreeType run them though they are asked not to, each in its own way, and
// move accents sideways, on Windows by up to 2.6 % of the size. Read here, the outlines are the
// same on every system.
#pragma once

#include <QByteArray>
#include <QPainterPath>

#include <optional>
#include <vector>

class QRawFont;

namespace hobel::text {

// The tables of a font by their names, and empty if it has none of this name.
struct GlyfTables {
    QByteArray head;
    QByteArray hhea;
    QByteArray hmtx;
    QByteArray loca;
    QByteArray glyf;

    // None at all for a variable font: they hold the letters of its default weight only.
    static GlyfTables of(const QRawFont& font);
};

class GlyfOutlines {
public:
    explicit GlyfOutlines(GlyfTables tables);

    // In units of the font with y downwards, as QRawFont::pathForGlyph() gives it at a pixel size
    // of as many units. Nothing if the font has other outlines than these, if it is a variable
    // one, or if something in it is damaged: then the system has to be asked.
    std::optional<QPainterPath> path(quint32 glyph) const;

private:
    struct Point {
        double x = 0.0;
        double y = 0.0; // upwards
        bool isOnCurve = true;
        bool isLast = false; // of its contour
    };
    struct Glyph {
        std::vector<Point> points;
        double shift = 0.0; // to the right, so that it begins where the font says
    };
    struct Work;

    std::optional<QByteArrayView> data(quint32 glyph) const;
    double leftBearing(quint32 glyph) const;
    bool read(quint32 glyph, int depth, Work& work, Glyph& into) const;
    bool readSimple(QByteArrayView data, qsizetype contours, std::vector<Point>& into) const;
    bool readJoined(QByteArrayView data, int depth, Work& work, Glyph& into) const;

    GlyfTables m_tables;
    qsizetype m_advances = 0; // in the table "hmtx"; the glyphs after them have only a bearing
    bool m_isLong = false;    // the places in the table "loca"
};

} // namespace hobel::text
