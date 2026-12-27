// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/contour.h"

#include <vector>

namespace hobel::geom {

// Leads along a contour by length: what stands a given way along it, and which way it goes there.
class Track {
public:
    explicit Track(const Contour& contour);

    // 0 only if the whole contour is one point, and then there is no place on it.
    double length() const { return m_length; }

    struct Place {
        Vec2 point;
        Vec2 direction; // unit vector
    };
    // The place `way` mm from the start, in the direction of the contour. A closed one goes round
    // again after its length and backwards before its start, an open one stops at its ends.
    //
    // The direction is the one in which the contour leaves the place, and at the end of an open
    // one that in which it arrives. So at a corner the segment that starts there decides, also
    // if the way ends up to tol::kLength before it, since lengths are no better than that.
    Place at(double way) const;

private:
    struct Piece {
        Segment segment;
        double from; // the way to its start
        double length;
    };
    void add(const Segment& segment);

    std::vector<Piece> m_pieces; // of some length each, and without a cusp inside
    double m_length = 0.0;
    bool m_closed;
};

} // namespace hobel::geom
