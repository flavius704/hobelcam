// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/number.h"
#include "io/imported.h"
#include "support/rounding.h"

#include <QString>
#include <QStringList>

#include <cmath>

// What an importer gives, as text for tests to compare.
namespace hobel::test {

using namespace io;

inline QString number(double value) {
    const RoundToNearest toNearest;
    const double rounded = std::round(value * 1e4) / 1e4;
    return QString::fromStdString(geom::formatNumber(rounded == 0.0 ? 0.0 : rounded));
}

inline QString point(geom::Vec2 p) {
    return number(p.x) + u',' + number(p.y);
}

// "0,0 L5,0 A(0.5)5,5 C(1,1 2,2)3,3", with a z at the end if it is closed.
inline QString outline(const geom::Contour& contour) {
    QString result = point(contour.start());
    for (const geom::Segment& s : contour.segments()) {
        switch (s.kind()) {
        case geom::Segment::Kind::Line:
            result += u" L";
            break;
        case geom::Segment::Kind::Arc:
            result += u" A(" + number(s.bulge()) + u')';
            break;
        case geom::Segment::Kind::Cubic:
            result += u" C(" + point(s.control1()) + u' ' + point(s.control2()) + u')';
            break;
        }
        result += point(s.end());
    }
    return contour.closed() ? result + u" z" : result;
}

// All layers with something on them: "name: outline; outline".
inline QString shapes(const Imported& result) {
    if (result.error)
        return u"error " + result.error->code;
    QStringList layers;
    for (const ImportedLayer& layer : result.layers) {
        QStringList outlines;
        for (const ImportedObject& object : layer.objects)
            for (const geom::Contour& contour : object.contours)
                outlines << outline(contour);
        if (!outlines.isEmpty())
            layers << layer.name + u": " + outlines.join(u"; ");
    }
    return layers.join(u" | ");
}

inline QString notes(const Imported& result) {
    QStringList words;
    for (const ImportNote& note : result.notes)
        words << note.code + (note.what.isEmpty() ? QString() : u'(' + note.what + u')') + u'x' +
                     QString::number(note.count);
    words.sort();
    return words.join(u' ');
}

} // namespace hobel::test
