// SPDX-License-Identifier: EUPL-1.2
#include "geom/check.h"

#include "geom/intersect.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
#include <optional>
#include <tuple>
#include <utility>

namespace hobel::geom {

namespace {

// How far apart two lines may be to count as one.
constexpr double kSame = tol::kCurve;

Bounds grown(Bounds box, double by) {
    return {box.min - Vec2{by, by}, box.max + Vec2{by, by}};
}

bool touch(const Bounds& a, const Bounds& b) {
    return a.min.x <= b.max.x && b.min.x <= a.max.x && a.min.y <= b.max.y && b.min.y <= a.max.y;
}

double distanceTo(const Bounds& box, Vec2 p) {
    return length({std::max({box.min.x - p.x, 0.0, p.x - box.max.x}),
                   std::max({box.min.y - p.y, 0.0, p.y - box.max.y})});
}

// Finds the boxes at a place without looking at all of them: a binary tree, each half with
// the boxes on one side of the middle.
class BoxTree {
public:
    explicit BoxTree(std::vector<Bounds> boxes)
        : m_boxes(std::move(boxes)), m_order(m_boxes.size()) {
        std::iota(m_order.begin(), m_order.end(), std::uint32_t{0});
        if (!m_order.empty())
            build(0, std::uint32_t(m_order.size()));
    }

    const Bounds& box(std::size_t i) const { return m_boxes[i]; }

    // visit(i) for every box that touches `where`, until it returns false.
    template <typename Visit> void at(const Bounds& where, Visit visit) const {
        descend([&](const Bounds& box) { return touch(box, where); }, visit);
    }

    // visit(i) for every box nearer to p than reach(), which may shrink meanwhile.
    template <typename Reach, typename Visit> void near(Vec2 p, Reach reach, Visit visit) const {
        descend([&](const Bounds& box) { return distanceTo(box, p) < reach(); },
                [&](std::size_t i) {
                    visit(i);
                    return true;
                });
    }

private:
    static constexpr std::uint32_t kLeaf = 4;

    struct Node {
        Bounds box;
        std::uint32_t begin;
        std::uint32_t end;
        std::uint32_t right; // The left child follows its parent. 0 for a leaf.
    };

    std::uint32_t build(std::uint32_t begin, std::uint32_t end) {
        const auto self = std::uint32_t(m_nodes.size());
        Bounds all;
        Bounds middles;
        for (std::uint32_t i = begin; i < end; ++i) {
            const Bounds& box = m_boxes[m_order[i]];
            all.include(box);
            middles.include(midpoint(box.min, box.max));
        }
        m_nodes.push_back({all, begin, end, 0});
        if (end - begin <= kLeaf)
            return self;
        const bool byX = middles.width() >= middles.height();
        const auto middle = [&](std::uint32_t i) {
            const Vec2 p = midpoint(m_boxes[i].min, m_boxes[i].max);
            return std::pair(byX ? p.x : p.y, i); // the same on every system
        };
        const std::uint32_t half = begin + (end - begin) / 2;
        std::nth_element(m_order.begin() + begin, m_order.begin() + half, m_order.begin() + end,
                         [&](std::uint32_t a, std::uint32_t b) { return middle(a) < middle(b); });
        build(begin, half);
        const std::uint32_t right = build(half, end);
        m_nodes[self].right = right;
        return self;
    }

    template <typename Wanted, typename Visit> void descend(Wanted wanted, Visit visit) const {
        if (m_nodes.empty())
            return;
        std::array<std::uint32_t, 64> open{0}; // deeper than 2^32 boxes make it
        std::size_t count = 1;
        while (count > 0) {
            const Node& node = m_nodes[open[--count]];
            if (!wanted(node.box))
                continue;
            if (node.right != 0) {
                open[count++] = node.right;
                open[count++] = std::uint32_t(&node - m_nodes.data()) + 1;
                continue;
            }
            for (std::uint32_t i = node.begin; i < node.end; ++i)
                if (wanted(m_boxes[m_order[i]]) && !visit(std::size_t(m_order[i])))
                    return;
        }
    }

    std::vector<Bounds> m_boxes;
    std::vector<std::uint32_t> m_order;
    std::vector<Node> m_nodes;
};

double distanceTo(const Segment& segment, Vec2 p) {
    return distance(segment.pointAt(nearestParameter(segment, p)), p);
}

Segment part(const Segment& segment, double from, double to) {
    Segment rest = to < 1.0 ? segment.split(to).first : segment;
    return from > 0.0 ? rest.split(from / to).second : rest;
}

// The parameters 0 and 1 and some between them. Two curves of these kinds that are close at
// all of them, and at both ends of the stretch they have in common, are close between them.
constexpr std::array kSamples{0.0, 0.125, 0.25, 0.375, 0.5, 0.625, 0.75, 0.875, 1.0};

struct Stretch {
    double length = 0.0;
    double longest = 0.0;
    Vec2 middle; // of the longest
};

// Where a runs along b. Lines, arcs and cubics that are the same for any way at all are the
// same until one of them ends. So only the stretches between ends need a look, and two curves
// that merely touch are not taken for one.
Stretch commonStretch(const Segment& a, const Segment& b) {
    std::array<double, 4> cuts{0.0, nearestParameter(a, b.start()), nearestParameter(a, b.end()),
                               1.0};
    std::ranges::sort(cuts);
    const bool areLines = a.kind() == Segment::Kind::Line && b.kind() == Segment::Kind::Line;
    Stretch all;
    for (std::size_t i = 0; i + 1 < cuts.size(); ++i) {
        const double from = cuts[i];
        const double to = cuts[i + 1];
        if (!(to > from))
            continue;
        const auto isNear = [&](double sample) {
            return distanceTo(b, a.pointAt(from + (to - from) * sample)) <= kSame;
        };
        if (!isNear(0.0) || !isNear(1.0) || (!areLines && !std::ranges::all_of(kSamples, isNear)))
            continue;
        const double size =
            areLines ? distance(a.pointAt(from), a.pointAt(to)) : part(a, from, to).length();
        if (size <= kSame) // b only ends here
            continue;
        all.length += size;
        if (size > all.longest) {
            all.longest = size;
            all.middle = a.pointAt(0.5 * (from + to));
        }
    }
    return all;
}

// The two parameters at which a cubic is at the same place, if it makes a loop.
std::optional<std::pair<double, double>> loopOf(const Segment& cubic) {
    // With B(t) = a t^3 + b t^2 + c t + d and B(s) = B(t), s and t have the sum u and the
    // product v for which a (u^2 - v) + b u + c = 0.
    const Vec2 p0 = cubic.start();
    const Vec2 a = cubic.end() - p0 + (cubic.control1() - cubic.control2()) * 3.0;
    const Vec2 b = (p0 - cubic.control1() * 2.0 + cubic.control2()) * 3.0;
    const Vec2 c = (cubic.control1() - p0) * 3.0;
    const double area = cross(a, b);
    if (area == 0.0) // a parabola or straight
        return {};
    const double u = cross(c, a) / area;
    const double v = u * u + cross(c, b) / area;
    const double inside = u * u - 4.0 * v;
    if (!(inside > 0.0))
        return {};
    const double root = std::sqrt(inside);
    const double s = 0.5 * (u - root);
    const double t = 0.5 * (u + root);
    if (!(s >= 0.0 && t <= 1.0))
        return {};
    return std::pair(s, t);
}

// Whether every corner of the two is as near, so that all between them is, too.
bool areSame(const Segment& a, const Segment& b) {
    if (a.kind() != b.kind() || distance(a.start(), b.start()) > kSame ||
        distance(a.end(), b.end()) > kSame)
        return false;
    if (a.kind() == Segment::Kind::Arc)
        return distance(a.pointAt(0.5), b.pointAt(0.5)) <= kSame;
    return a.kind() == Segment::Kind::Line || (distance(a.control1(), b.control1()) <= kSame &&
                                               distance(a.control2(), b.control2()) <= kSame);
}

class Checker {
public:
    Checker(const std::vector<const Contour*>& contours, const CheckOptions& options,
            const std::function<bool(double)>& goesOn)
        : m_contours(contours), m_options(options), m_goesOn(goesOn), m_segments(boxes()) {}

    CheckReport run() {
        const bool isDone = openOnes() && tinyOnes() && duplicates() &&
                            (!m_options.overlapsAndCrossings || (loops() && pairs()));
        overlaps();
        crossings();
        std::ranges::stable_sort(
            m_findings, {}, [](const Finding& f) { return std::tuple(f.flaw, f.first, f.second); });
        return {std::move(m_findings), isDone};
    }

private:
    struct Owner {
        std::uint32_t contour;
        std::uint32_t segment; // in the contour
    };
    struct Overlapping {
        std::uint32_t first;
        std::uint32_t second;
        Stretch stretch;
    };
    // Two places on one contour that are at the same point.
    struct Crossing {
        std::uint32_t contour;
        std::uint32_t segmentA, segmentB;
        double ta, tb;
        Vec2 point;
    };

    const Segment& segment(const Owner& owner) const {
        return m_contours[owner.contour]->segments()[owner.segment];
    }

    std::vector<Bounds> boxes() {
        std::vector<Bounds> all;
        for (std::size_t c = 0; c < m_contours.size(); ++c) {
            m_firstOwner.push_back(m_owners.size());
            const auto& segments = m_contours[c]->segments();
            for (std::size_t s = 0; s < segments.size(); ++s) {
                m_owners.push_back({std::uint32_t(c), std::uint32_t(s)});
                all.push_back(segments[s].bounds());
            }
        }
        return all;
    }

    static constexpr std::size_t kEvery = 256;

    // `from` and `to` are the parts that are done at the start and end of a step.
    bool asks(std::size_t i, std::size_t count, double from, double to) {
        return i % kEvery != 0 || m_goesOn(from + (to - from) * double(i) / double(count));
    }

    // ---- One contour by itself

    bool openOnes() {
        struct End {
            std::size_t contour;
            Vec2 point;
        };
        std::vector<End> ends;
        std::vector<Bounds> points;
        for (std::size_t c = 0; c < m_contours.size(); ++c) {
            const Contour& contour = *m_contours[c];
            if (contour.closed())
                continue;
            m_findings.push_back(
                {Flaw::Open, c, c, contour.start(), distance(contour.start(), contour.end()), 1});
            for (Vec2 p : {contour.start(), contour.end()}) {
                ends.push_back({c, p});
                points.push_back({p, p});
            }
        }
        // Only with the nearest one: where many meet, all pairs would be too many.
        const BoxTree tree(std::move(points));
        std::vector<std::pair<std::size_t, std::size_t>> found;
        for (std::size_t i = 0; i < ends.size(); ++i) {
            if (!asks(i, ends.size(), 0.0, 0.1))
                return false;
            // One with exactly this gap counts.
            double nearest = std::nextafter(m_options.gap, std::numeric_limits<double>::infinity());
            std::optional<std::size_t> other;
            tree.near(
                ends[i].point, [&] { return nearest; },
                [&](std::size_t k) {
                    if (k == i)
                        return;
                    nearest = distance(ends[i].point, ends[k].point);
                    other = k;
                });
            if (other)
                found.push_back(std::minmax(i, *other));
        }
        std::ranges::sort(found);
        const auto repeated = std::ranges::unique(found);
        found.erase(repeated.begin(), repeated.end());
        for (const auto& [a, b] : found)
            m_findings.push_back({Flaw::Gap, ends[a].contour, ends[b].contour, ends[a].point,
                                  distance(ends[a].point, ends[b].point), 1});
        return true;
    }

    bool tinyOnes() {
        for (std::size_t c = 0; c < m_contours.size(); ++c) {
            if (!asks(c, m_contours.size(), 0.1, 0.15))
                return false;
            Finding tiny{Flaw::TinySegments, c, c, {}, 0.0, 0};
            const auto& segments = m_contours[c]->segments();
            for (std::size_t s = 0; s < segments.size(); ++s) {
                // The length of a cubic takes long, and this rules out nearly all.
                const Bounds& box = m_segments.box(m_firstOwner[c] + s);
                if (std::max(box.width(), box.height()) >= m_options.smallest)
                    continue;
                const double size = segments[s].length();
                if (size >= m_options.smallest)
                    continue;
                if (tiny.count++ == 0) {
                    tiny.at = segments[s].start();
                    tiny.size = size;
                }
                tiny.size = std::min(tiny.size, size);
            }
            if (tiny.count > 0)
                m_findings.push_back(tiny);
        }
        return true;
    }

    bool loops() {
        for (std::size_t i = 0; i < m_owners.size(); ++i) {
            if (!asks(i, m_owners.size(), 0.3, 0.35))
                return false;
            const Owner& owner = m_owners[i];
            const Segment& cubic = segment(owner);
            if (cubic.kind() != Segment::Kind::Cubic || isRepeated(owner.contour))
                continue;
            if (const auto loop = loopOf(cubic))
                m_crossings.push_back({owner.contour, owner.segment, owner.segment, loop->first,
                                       loop->second, cubic.pointAt(loop->first)});
            if (isFull())
                return false;
        }
        return true;
    }

    // ---- Duplicates

    bool duplicates() {
        std::vector<Bounds> corners;
        std::vector<Bounds> whole;
        for (std::size_t c = 0; c < m_contours.size(); ++c) {
            m_original.push_back(std::uint32_t(c));
            whole.push_back(m_contours[c]->bounds());
            corners.push_back({whole.back().min, whole.back().min});
        }
        const BoxTree tree(std::move(corners));
        for (std::size_t c = 0; c < m_contours.size(); ++c) {
            if (!asks(c, m_contours.size(), 0.15, 0.3))
                return false;
            std::vector<std::size_t> earlier;
            tree.at(grown({whole[c].min, whole[c].min}, kSame), [&](std::size_t other) {
                if (other < c && m_original[other] == other &&
                    distance(whole[c].max, whole[other].max) <= 2.0 * kSame)
                    earlier.push_back(other);
                return true;
            });
            std::ranges::sort(earlier);
            for (std::size_t other : earlier) {
                if (!isDuplicate(other, c))
                    continue;
                m_original[c] = std::uint32_t(other);
                m_findings.push_back(
                    {Flaw::Duplicate, other, c, m_contours[other]->start(), 0.0, 1});
                break;
            }
        }
        return true;
    }

    bool isRepeated(std::size_t contour) const { return m_original[contour] != contour; }

    bool isDuplicate(std::size_t one, std::size_t two) const {
        const Contour& a = *m_contours[one];
        const Contour& b = *m_contours[two];
        if (a.closed() != b.closed())
            return false;
        const auto meet = [](Vec2 p, Vec2 q) { return distance(p, q) <= kSame; };
        if (!a.closed() && !(meet(a.start(), b.start()) && meet(a.end(), b.end())) &&
            !(meet(a.start(), b.end()) && meet(a.end(), b.start())))
            return false;
        return hasSameSegments(a, b) || hasSameSegments(a, b.reversed()) ||
               (liesOn(one, two) && liesOn(two, one));
    }

    // Most duplicates are copies, and this is much faster than looking for the nearest points.
    static bool hasSameSegments(const Contour& a, const Contour& b) {
        const auto& as = a.segments();
        const auto& bs = b.segments();
        if (as.size() != bs.size())
            return false;
        int tries = 0;
        for (std::size_t shift = 0; shift < (b.closed() ? bs.size() : 1); ++shift) {
            if (!areSame(as.front(), bs[shift]))
                continue;
            std::size_t i = 1;
            while (i < as.size() && areSame(as[i], bs[(i + shift) % bs.size()]))
                ++i;
            if (i == as.size())
                return true;
            if (++tries == 4) // or tiny segments make it slow
                return false;
        }
        return false;
    }

    // Whether every place of the first contour is on the second.
    bool liesOn(std::size_t one, std::size_t two) const {
        return std::ranges::all_of(m_contours[one]->segments(), [&](const Segment& segment) {
            return std::ranges::all_of(kSamples, [&](double sample) {
                const Vec2 p = segment.pointAt(sample);
                bool isOn = false;
                m_segments.at(grown({p, p}, kSame), [&](std::size_t i) {
                    isOn = m_owners[i].contour == two &&
                           distanceTo(this->segment(m_owners[i]), p) <= kSame;
                    return !isOn;
                });
                return isOn;
            });
        });
    }

    // ---- Two segments

    bool isFull() const { return m_overlaps.size() + m_crossings.size() >= m_options.mostKept; }

    bool pairs() {
        std::size_t count = 0;
        for (std::size_t i = 0; i < m_owners.size(); ++i) {
            if (isRepeated(m_owners[i].contour))
                continue;
            const double part = 0.35 + 0.65 * double(i) / double(m_owners.size());
            bool goesOn = i % kEvery != 0 || m_goesOn(part);
            if (goesOn)
                m_segments.at(grown(m_segments.box(i), kSame), [&](std::size_t k) {
                    if (k <= i || isRepeated(m_owners[k].contour))
                        return true;
                    ++count;
                    pair(i, k);
                    goesOn = count < m_options.mostPairs && !isFull() &&
                             (count % kEvery != 0 || m_goesOn(part));
                    return goesOn;
                });
            if (!goesOn)
                return false;
        }
        return true;
    }

    void pair(std::size_t i, std::size_t k) {
        const Owner a = m_owners[i];
        const Owner b = m_owners[k];
        const bool isOne = a.contour == b.contour;
        const Stretch stretch =
            canOverlap(i, k) ? commonStretch(segment(a), segment(b)) : Stretch{};
        if (stretch.length > 0.0)
            m_overlaps.push_back({a.contour, b.contour, stretch});
        if (!isOne || stretch.length > 0.0)
            return;
        const Contour& contour = *m_contours[a.contour];
        const bool follows = b.segment == a.segment + 1;
        const bool closes =
            contour.closed() && a.segment == 0 && b.segment + 1 == contour.segments().size();
        for (const Meeting& meeting : meetings(segment(a), segment(b)))
            // Nearly all there are, so they are not kept even for a while.
            if (!(follows && meeting.ta == 1.0 && meeting.tb == 0.0) &&
                !(closes && meeting.ta == 0.0 && meeting.tb == 1.0))
                m_crossings.push_back(
                    {a.contour, a.segment, b.segment, meeting.ta, meeting.tb, meeting.point});
    }

    // A stretch in common ends where one of the two does. So two of the four ends have to be at
    // the other one, which rules out nearly all that cross.
    bool canOverlap(std::size_t i, std::size_t k) const {
        const auto endsIn = [&](std::size_t from, std::size_t in) {
            const Bounds box = grown(m_segments.box(in), 2.0 * kSame);
            const Segment& ends = segment(m_owners[from]);
            return int(touch(box, {ends.start(), ends.start()})) +
                   int(touch(box, {ends.end(), ends.end()}));
        };
        return endsIn(i, k) + endsIn(k, i) >= 2;
    }

    void overlaps() {
        std::ranges::stable_sort(m_overlaps, {}, [](const Overlapping& each) {
            return std::pair(each.first, each.second);
        });
        for (std::size_t i = 0; i < m_overlaps.size();) {
            const Overlapping& first = m_overlaps[i];
            Finding all{Flaw::Overlap, first.first, first.second, {}, 0.0, 1};
            double longest = 0.0;
            for (; i < m_overlaps.size() && m_overlaps[i].first == all.first &&
                   m_overlaps[i].second == all.second;
                 ++i) {
                const Stretch& stretch = m_overlaps[i].stretch;
                all.size += stretch.length;
                if (stretch.longest > longest) {
                    longest = stretch.longest;
                    all.at = stretch.middle;
                }
            }
            if (all.size > tol::kJoinGap)
                m_findings.push_back(all);
        }
    }

    void crossings() {
        std::ranges::stable_sort(m_crossings, {}, &Crossing::contour);
        for (std::size_t i = 0; i < m_crossings.size();) {
            const std::uint32_t contour = m_crossings[i].contour;
            std::size_t end = i;
            while (end < m_crossings.size() && m_crossings[end].contour == contour)
                ++end;
            crossingsOf(contour, i, end);
            i = end;
        }
    }

    // Segments that follow each other meet at their common end, and with tiny ones between them
    // others do, too. That is no crossing: along the contour it is one place, not two.
    // Where it crosses itself in a corner, several pairs of segments find the same crossing.
    void crossingsOf(std::uint32_t index, std::size_t begin, std::size_t end) {
        const Contour& contour = *m_contours[index];
        const auto& segments = contour.segments();
        std::vector<double> starts{0.0};
        for (const Segment& segment : segments)
            starts.push_back(starts.back() + segment.length());
        const double whole = starts.back();
        const auto along = [&](std::uint32_t s, double t) {
            const double size = starts[s + 1] - starts[s];
            double way = starts[s] + t * size;
            if (segments[s].kind() == Segment::Kind::Cubic && t > 0.0 && t < 1.0)
                way = starts[s] + segments[s].split(t).first.length();
            return contour.closed() && whole - way <= tol::kSamePoint ? 0.0 : way;
        };
        struct Place {
            double from, to;
            Vec2 point;
        };
        std::vector<Place> places;
        for (std::size_t i = begin; i < end; ++i) {
            const Crossing& each = m_crossings[i];
            const auto [from, to] =
                std::minmax({along(each.segmentA, each.ta), along(each.segmentB, each.tb)});
            const double back = whole - (to - from);
            // The ends of an open contour at the same place are a gap, as those nearby are.
            if (to - from > kSame && back > kSame)
                places.push_back({from, to, each.point});
        }
        std::ranges::sort(places, {}, [](const Place& p) { return std::pair(p.from, p.to); });
        std::vector<Place> kept;
        for (const Place& place : places) {
            bool isNew = true;
            for (std::size_t k = kept.size(); k-- > 0 && place.from - kept[k].from <= kSame;)
                isNew = isNew && std::abs(place.to - kept[k].to) > kSame;
            if (isNew)
                kept.push_back(place);
        }
        if (!kept.empty())
            m_findings.push_back(
                {Flaw::SelfCrossing, index, index, kept.front().point, 0.0, kept.size()});
    }

    const std::vector<const Contour*>& m_contours;
    const CheckOptions& m_options;
    const std::function<bool(double)>& m_goesOn;
    std::vector<Owner> m_owners;           // of every segment
    std::vector<std::size_t> m_firstOwner; // of every contour
    BoxTree m_segments;                    // made from the two above
    std::vector<std::uint32_t> m_original; // itself, or the one it is a duplicate of
    std::vector<Overlapping> m_overlaps;
    std::vector<Crossing> m_crossings;
    std::vector<Finding> m_findings;
};

} // namespace

CheckReport check(const std::vector<const Contour*>& contours, const CheckOptions& options,
                  const std::function<bool(double)>& goesOn) {
    return Checker(contours, options, goesOn).run();
}

} // namespace hobel::geom
