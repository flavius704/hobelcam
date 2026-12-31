// SPDX-License-Identifier: EUPL-1.2
#include "io/export_shapes.h"

#include "geom/compare.h"
#include "geom/tolerance.h"

#include <array>
#include <charconv>
#include <cmath>
#include <numbers>

namespace hobel::io {

using geom::Segment;
using geom::Vec2;

double roundedLength(double value) {
    static const double steps = std::pow(10.0, kDecimals);
    // Numbers too large for that many decimals have none to lose.
    const double scaled = value * steps;
    return std::abs(scaled) < 0x1p53 ? std::round(scaled) / steps : value;
}

Vec2 roundedPoint(Vec2 p) {
    return {roundedLength(p.x), roundedLength(p.y)};
}

QByteArray decimalText(double value, int decimals) {
    // The largest double has 309 digits in front of the point.
    std::array<char, 400> buffer;
    const std::to_chars_result result = std::to_chars(buffer.data(), buffer.data() + buffer.size(),
                                                      value, std::chars_format::fixed, decimals);
    QByteArray text(buffer.data(), result.ptr - buffer.data());
    if (text.contains('.')) {
        while (text.endsWith('0'))
            text.chop(1);
        if (text.endsWith('.'))
            text.chop(1);
    }
    return text == "-0" ? QByteArrayLiteral("0") : text;
}

std::optional<Circle> wholeCircle(const geom::Contour& contour) {
    if (!contour.closed() || contour.segments().empty())
        return {};
    // The longest arc says best where the centre is.
    const Segment* longest = nullptr;
    double turned = 0.0;
    for (const Segment& segment : contour.segments()) {
        if (segment.kind() != Segment::Kind::Arc)
            return {};
        turned += segment.sweep();
        if (!longest || std::abs(segment.sweep()) > std::abs(longest->sweep()))
            longest = &segment;
    }
    const Circle circle{longest->centre(), longest->radius()};
    for (const Segment& segment : contour.segments()) {
        // The middle of each arc too: with both ends it settles which circle it is on.
        for (const Vec2 p : {segment.start(), segment.pointAt(0.5)}) {
            if (!geom::isSame(geom::distance(p, circle.centre), circle.radius))
                return {};
        }
        // Back and forth on the same circle.
        if ((segment.sweep() > 0.0) != (longest->sweep() > 0.0))
            return {};
    }
    // Closed and all one way: a whole number of turns. None at all are two arcs so flat that each
    // is on the circle of the other, with a sliver between them.
    if (std::abs(turned) < std::numbers::pi || std::abs(turned) > 3.0 * std::numbers::pi)
        return {};
    return circle;
}

} // namespace hobel::io
