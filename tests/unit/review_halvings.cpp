// SPDX-License-Identifier: EUPL-1.2
// Review of M4-07: the nearest point of a cubic when it lies where the range is
// halved, for points beside the cubic and on a cusp. The answer may never be farther
// away than the point p was made from.
#include "geom/intersect.h"
#include "geom/tolerance.h"

#include <cstdio>

namespace {
using namespace hobel::geom;

struct Case {
    const char* name;
    Vec2 start, control1, control2, end, p;
    double t; // a point of the cubic at most this near is known
};

const Case kCases[] = {
    {"beside 1/2, first",
     {41.282984042503841, -30.904057580982965},
     {72.59618385780459, -69.602229007029507},
     {-89.284935039501136, 21.467460575794163},
     {-91.568008895008546, -84.29288556288094},
     {-11.305444869746932, -22.76313275612992},
     0.5},
    {"beside 1/2, second",
     {76.574508939707982, 80.807260164462633},
     {99.55252828169921, 77.870385648217365},
     {-1.8020029229779624, -15.533065469577807},
     {-71.111110517427434, -34.245868315233366},
     {40.910977058128886, 24.929722376362491},
     0.5},
    {"beside 1/4",
     {-95.471248770513824, -0.98691440071957004},
     {54.293490574343906, -54.719660830924191},
     {-7.4461693718979802, -79.099419805513733},
     {-7.6443766118137972, 65.769365947911496},
     {-15.158334509672862, -26.786294939334848},
     0.25},
    {"on a cusp at 1/2",
     {67.344604328967904, -37.536754929430863},
     {21.797409076146465, 50.484636273887844},
     {46.852250421851465, 112.61271447940075},
     {42.289762983262904, -99.664833134943777},
     {39.447918225778075, 44.011308024436396},
     0.5},
};
} // namespace

int main() {
    int failed = 0;
    for (const Case& c : kCases) {
        const Segment s = Segment::cubic(c.start, c.control1, c.control2, c.end);
        const double found = distance(c.p, s.pointAt(nearestParameter(s, c.p)));
        const double known = distance(c.p, s.pointAt(c.t));
        if (found > known + tol::kSamePoint) {
            std::printf("%s: found a point at %.6f mm, one at %.6f mm exists\n", c.name, found,
                        known);
            ++failed;
        }
    }
    return failed == 0 ? 0 : 1;
}
