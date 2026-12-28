// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/contour.h"
#include "geom/goes_on.h"

#include <cstddef>
#include <vector>

namespace hobel::geom {

// A point on a contour: segment `segment`, at parameter `t` on it.
struct ContourPlace {
    std::size_t segment = 0;
    double t = 0.0;
    friend bool operator==(const ContourPlace&, const ContourPlace&) = default;
};

// The place on the contour nearest to p. Of equally near places, the first
// along the contour.
ContourPlace nearestPlace(const Contour& contour, Vec2 p);

enum class PathResult {
    Done,
    // A place names no segment, or its parameter is not finite or outside 0 to 1.
    // trim: the point is not finite.
    BadPlace,
    // split: no place is left once ends and repeats are skipped.
    Unchanged,
    // trim: the contour meets nothing.
    NoIntersection,
    // trim: the point lies where the contour meets something.
    AtIntersection,
    // trim: nothing would be left.
    WouldVanish,
    // extend: the contour is closed. close: it is already closed.
    Closed,
    // extend: the end segment is a cubic.
    CubicEnd,
    // extend: lengthening the end meets nothing.
    NoBoundary,
    // close: the ends lie on one line and one points away from the other.
    NoCurve,
    // trim: goesOn said no.
    Stopped,
};

struct PathOutcome {
    PathResult result = PathResult::Done;
    std::vector<Contour> contours; // when Done, the new contours in order along the input
};

// Cuts the contour at `places`, given in any order. Places at the ends of an open
// contour, and places within tol::kSamePoint of one already used, are skipped; a
// place within tol::kSamePoint of a vertex cuts at the vertex. All these distances are
// along the contour. An open contour
// cut at k places gives k + 1 open contours; a closed one gives k, the first
// starting at the first place along it.
PathOutcome split(const Contour& contour, const std::vector<ContourPlace>& places);

// Removes the piece of `target` around `near`, out to the nearest place on each
// side where it meets one of `cutters` or crosses or touches itself; two
// neighbouring segments meeting at their shared vertex do not count. `near` is
// taken to nearestPlace(). On an open contour without such a place on one side,
// the piece reaches that end. Gives what is left: one open contour for a closed
// target, one or two for an open one.
PathOutcome trim(const Contour& target, const std::vector<Contour>& cutters, Vec2 near,
                 const GoesOn& goesOn = {});

// trim() at one place after another on the same contour. What it meets is looked for once.
class Trimmer {
public:
    Trimmer(Contour target, const std::vector<Contour>& cutters, const GoesOn& goesOn = {});

    PathOutcome left(Vec2 near) const; // what trim() gives
    // The piece that goes, with the same result. If nothing would be left, that is all of the
    // contour.
    PathOutcome removed(Vec2 near) const;

private:
    struct Piece {
        PathResult result;
        ContourPlace from;
        ContourPlace to;
    };
    Piece pieceAt(Vec2 near) const;

    Contour m_target;
    // Where it meets something, in order along it. The end of an open one is a place on the
    // segment after the last.
    std::vector<ContourPlace> m_met;
    bool m_isStopped = false;
};

enum class ContourEnd { Start, End };

// Lengthens the first or last segment of an open contour, a line along its line
// and an arc along its circle, to the first place where it meets one of
// `boundaries` or the contour itself. A meeting at the present end does not
// count, so extending again goes on to the next boundary; nor does one up to tol::kJoinGap
// further on if the two run so flatly that they are one all the way there. Neither does one at the
// start of an arc: it stops before it becomes a full circle. What the contour does before the arc
// can run into it as flatly. It does not count as far as it is nowhere farther than
// tol::kSamePoint from the circle. For a line or a cubic and a radius r that is up to about
// 2.5 sqrt(2 r tol::kSamePoint), 3.5 mm for 1 km, and more for an arc that is almost as large or
// if several short segments follow each other. An arc on the same circle is in the way: the end
// stops where that begins or, if it is on it already, where that ends. What the contour does
// before is on the same circle, whatever rounding has made of its radius, if it is nowhere farther
// than tol::kSamePoint from it for more than 10 sqrt(2 r tol::kSamePoint). Not caught: coordinates
// rounded so far that a corner or an end is farther than that from the circle. The end may miss it.
// It can also stop where two arcs of one circle cross that rounding has made slightly different.
PathOutcome extend(const Contour& contour, ContourEnd end, const std::vector<Contour>& boundaries);

// Which ends join() joins, of those that are near each other.
enum class JoinRule {
    // Only two ends that have no third one near either of them, so that nobody has to guess
    // which was meant, and that do not run back along each other from there, as doubled lines
    // do.
    OnlyPairs,
    // For exactly two open contours: the end of one and the end of the other that are nearest
    // to each other, whatever the gap is. Of two such pairs at the same distance the one further
    // left, then lower. If one end has two others at the same distance, that would change the
    // shape, so nothing is joined and the place is `crowded`. Ends that run back along each
    // other count as in OnlyPairs. If the other two ends are within tol::kJoinGap, they are
    // joined too, whether or not the nearest are.
    NearestOfTwo,
};

// What closes a gap between two ends.
enum class Bridge {
    Move,
    Line,
    // A cubic that leaves the one end and arrives at the other in the directions that they have,
    // and is near an arc where an arc would do. A line where the ends lie on one line and point
    // at each other. If they lie on one line, give or take tol::kCurve, and one points away, no
    // such curve encloses anything, and the ends stay apart.
    Curve,
};

struct JoinOutcome {
    // Every input appears in exactly one entry: joined ones together, the others
    // unchanged. Ordered by the lowest input index each was made from; each keeps
    // the direction of that input.
    std::vector<Contour> contours;
    // For each contour, the inputs it was made from, in order along it.
    std::vector<std::vector<std::size_t>> sources;
    // Where OnlyPairs left ends apart: a place with more than two near each other, given once,
    // by one of them; and one between two ends that run back along each other, or that would close
    // a contour that encloses nothing.
    std::vector<Vec2> crowded;
    std::vector<Vec2> doubled;
    // Between ends for which Bridge::Curve has no curve.
    std::vector<Vec2> straight;
    // goesOn said no. The rest is not to be used then.
    bool isStopped = false;
};

// Joins open contours end to end where their ends lie within `gap`, or within
// tol::kSamePoint whatever `gap` is, reversing contours where needed. Which ones, `rule`
// says. A chain whose own two ends are paired is closed. That does not happen if
// the whole chain is no longer than the gap, as its ends are then always near each
// other. A `gap` that is not finite or below 0 counts as 0. Closed inputs pass
// through unchanged.
//
// Ends within tol::kJoinGap are moved to their midpoint, and with Bridge::Move all are: a
// line's end moves, an arc keeps its bulge and a cubic's end control point moves with its
// end, so segments keep their kind. An arc of more than half a circle is cut in the middle
// first, or its size would change by far more than the gap. If moving would leave a
// segment's ends within tol::kSamePoint of each other, a line closes the gap instead. Other
// gaps get their line or curve after everything has been moved.
JoinOutcome join(const std::vector<Contour>& contours, double gap,
                 JoinRule rule = JoinRule::OnlyPairs, Bridge bridge = Bridge::Move,
                 const GoesOn& goesOn = {});

// Whether it runs along one straight line, also when it turns back.
bool isStraight(const Contour& contour);

// Whether a closed contour is straight or runs back over all of its way, up to tol::kCurve beside
// it: everywhere it goes as often one way as the other. It may turn anywhere and be cut into other
// segments on the way back. A loop whose way round is shorter than tol::kJoinGap does not count,
// or than a tenth of the contour if that is less than 0.1 mm long.
// It is said to enclose something, though it does not, if
// - it takes too long to tell: with more than about 20,000 curves, there and back, or a few
//   hundred that lie on each other;
// - the way back is beside the way out and turns sharply more than about 7 times: at each turn a
//   little of one has nothing beside it, and that counts like loops, all together.
bool enclosesNothing(const Contour& contour);

// Whether `after`, which starts where `before` ends, runs back along it: the middle of the
// shorter one and the places a quarter from its ends lie within `width` of the other, or within
// an eighth of its length if that is less. Two that only cross do not run back.
bool runsBack(const Segment& before, const Segment& after, double width);

// Closes an open contour. Ends within `gap` or tol::kSamePoint are moved together, as join()
// does it; ends further apart get the bridge. NoCurve if Bridge::Curve has none for them.
PathOutcome close(const Contour& contour, double gap, Bridge bridge = Bridge::Line);

} // namespace hobel::geom
