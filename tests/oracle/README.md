# Independent region checks

Run `ctest --preset dev -R tst_oracle` or `ctest --preset asan -R tst_oracle`
after building that preset. Alternatively run `tests/oracle/run.sh` with
a C++20 compiler. The runner builds only
the oracles and their self-tests, with warnings as errors, then with ASan and UBSan.
No geometry library, Qt, project preset or shared build edit is required.
The fixtures and measurements are independent of any kernel implementation.

Use the three functions in oracle.h with closed contours, in mm. The caller
must require Verdict::pass. A mismatch carries the first witness point.
An inconclusive measurement must be reduced to a smaller valid fixture or
checked by another method. Inputs are well-formed regions with even-odd
fill. Touches and coincident edges between operands are intentional.
Within one offset operand each edge must actually bound material. Remove
duplicate cancelling contours and interior seams before using that check.

## What is measured

- Flatten each bulge by bisecting the sagitta. Subdivide cubics until the
  control hull is in the tube around the finite chord. Both use a
  0.0000625 mm bound. Use parity and the nearest finite segment to give
  signed distance, positive inside. No intersections or tracing.
- Compare offset membership against source signed distance plus the
  requested amount. This specifies round joins. Test result boundary
  distances separately, including the sign. Empty results still get the
  source grid. Probe projected source normals for narrow survivors.
- For boolean checks use max for union, min for intersection, and min
  with the second distance negated for subtraction. Their signs implement
  the truth table. The magnitude is only a conservative boundary test.
- For one isolated convex inside dogbone on straight sides, start at
  the centre tangent to both edges. Require a clear approach along the
  bisector until the cutter touches the original tip. Compare the whole
  result to the original plus the union of all disc positions. The swept
  capsule contains the triangle from tip to both tangencies by convexity.
  Centres are spaced at most 0.0005 mm. Distance to the boundary changes
  by at most 0.00025 mm between a point and its nearest tested centre,
  in addition to the measurement band and flattening error. This checks
  local access from the entry centre, not access from elsewhere on a job.

## Resolution and blind spots

All budgets are in limits.h. The acceptance band is 0.001125 mm, allowing
the 0.001 mm that curves may be off (tol::kCurve) plus two flattenings. Skip membership
where the expected field is within that band or the candidate is within
0.0000625 mm of an edge. A regular cell centre and a deterministic random
point (mt19937 seed 20261221) sample every cell of at most 0.125 mm per
side. Every point in the box lies within 0.08839 mm of a centre. Thus a
disc of disagreement of radius 0.09 mm **outside the skipped bands** in
the box must be hit. Narrower defects can escape. Supplement this with
all flattened vertices and midpoints. Divide each edge into intervals
no longer than 0.125 mm and also test each interval midpoint, giving
at most 0.0625 mm between probes. Sample on both sides at 0.00225 and about 0.04167 mm. A missing strip
only 0.008 mm wide and a clipped corner 0.01 mm deep are negative controls.
A radius error is not always an outline error of the same size. Near 136°
a dogbone radius 0.004 mm too large can pass because the exposed arc
still moves less than the acceptance band.

This is sampled evidence. It cannot certify exact topology, distinguish
all coincident duplicates, verify arc identity or guarantee detection of
a local defect between probes. Check segment kinds and counts separately.
A result with no measurable interior can be indistinguishable from empty.
Use hand cases for exact tangencies and the final vanishing threshold.
Never treat this as machine safety validation.

Limits per fixture are 512 cells per axis (64 mm including padding),
16384 flattened edges per region, 32 subdivision levels, 20 mm of cutter
travel, and coordinate magnitudes up to 1000000 mm. Use small local
fixtures, including translated ones. Zero-length lines, nonfinite data,
open contours and fewer than three flattened edges are inconclusive.

# Offset with sharp and bevelled corners

`corners.h` judges `offset(region, distance, corners)` by this definition.
The region is what the objects cover, holes left out. Its boundary has a
corner where one edge does not end in the direction in which the next one
starts. d is the distance, above 0.

- Outwards: the region, all that lies at a right angle to an edge on its
  outer side and no farther than d from it, and a piece at each corner that
  points out.
- Inwards: the region without all that lies at a right angle to an edge on
  its inner side and no farther than d from it, and without a piece at each
  corner that points in.
- What an arc sweeps towards its centre ends at the centre. A cubic counts as
  the lines that follow it within `tol::kCurve`. Between two of those the line
  at a right angle turns from one to the other, and what it passes over
  belongs to it, to whichever side it turns.
- The two edges at a corner c, moved by d, end in the points a and b.
  - Round: the piece is the sector around c from a to b. All together that is
    the same as "within d of the region".
  - Bevel: the triangle c, a, b.
  - Sharp: the edges go straight on from a and b, up to the tip where they
    meet. The tip is d / cos(t / 2) from c, with t the angle by which the
    outline turns there. Were that more than 10 d (below about 11.5 degrees
    between the edges), the piece is cut off 10 d from c, at a right angle to
    the line from c to the tip.
- At any other corner the moved edges cross and the choice changes nothing.

`tst_oracle_corners` tests the
oracle with cases worked out by hand and with wrong results that it must
refuse. `tst_offset_oracle` judges the kernel, and is the only program here
that links the geometry library:

    tst_offset_oracle [random shapes = 60] [seed = 1] [part of a label]

It prints source and result of every failure as path data.
With the sanitizers ctest runs only 24 random shapes, the rest is too slow there.

## What is measured

- `covers()` says for one point whether the definition covers it: the region,
  the band of each edge, and the piece at each corner. Lines and arcs are
  evaluated exactly. Cubics are stepped finely. The answer is yes, no or open.
- `offsetCorners()` compares that with the inside of the result, at points
  beside the edges of the result, of the source and of the moved edges, along
  the outlines of the corner pieces, at the tips, and on a jittered grid of 64
  cells per axis.
- A disagreement counts if the answer is the same on a ring around the point:
  0.00001 mm for lines and arcs, 0.001125 mm if the source has a cubic.
- The driver also checks what area cannot show: nullopt, slivers, very short
  segments, node counts where they are known, nodes on a straight run with
  sharp corners, and hairs (spikes and slits) where the source has a cubic.

## Blind spots

- Open, so never a mismatch: what only the lines that follow a cubic sweep far
  past the centre of its bend, a narrow wedge at the end of a cubic, and
  touching points where it depends on which two edges make the corner. The
  hair check looks at the first of these, but only at its shape.
- The grid alone finds only defects of about a cell. Smaller ones are found
  beside edges. In a trial, one node of a result with lines and arcs moved by
  0.0001 mm was seen in 60 of 60 cases. With cubics, 0.006 mm was seen in 35
  of 60, 0.02 mm in 52 and 0.1 mm in 57.
- Whether an arc stayed an arc is not checked.
- Round corners are run to test the oracle. `oracle.h` is the check for them.
