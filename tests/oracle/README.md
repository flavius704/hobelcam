# Independent region checks

Run `ctest --preset dev -R tst_oracle` or `ctest --preset asan -R tst_oracle`
after building that preset. Alternatively run `tests/oracle/run.sh` with
a C++20 compiler. The runner builds only
the two files here, with warnings as errors, then with ASan and UBSan.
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
the design's 0.001 mm curve budget plus two flattenings. Skip membership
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
