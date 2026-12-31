// SPDX-License-Identifier: EUPL-1.2
#include "geom/check.h"

#include "geom/compare.h"
#include "geom/goes_on.h"
#include "geom/intersect.h"
#include "geom/overlap.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <tuple>
#include <utility>

namespace hobel::geom {

namespace {

using namespace detail;

// The two parameters at which a cubic is at the same place, if it makes a loop.
std::optional<std::pair<double, double>> loopOf(const Segment& cubic) {
    // Rounding would make up a place.
    if (isOnALine(cubic))
        return {};
    // With B(t) = a t^3 + b t^2 + c t + d and B(s) = B(t), s and t have the sum u and the
    // product v for which a (u^2 - v) + b u + c = 0.
    const Vec2 p0 = cubic.start();
    const Vec2 a = cubic.end() - p0 + (cubic.control1() - cubic.control2()) * 3.0;
    const Vec2 b = (p0 - cubic.control1() * 2.0 + cubic.control2()) * 3.0;
    const Vec2 c = (cubic.control1() - p0) * 3.0;
    const double area = cross(a, b);
    if (isExactly(area, 0.0)) // a parabola or straight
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
    // The area of a straight one is often not 0 but rounding, and so are s and t then.
    if (!isSame(cubic.pointAt(s), cubic.pointAt(t), tol::kCurve))
        return {};
    return std::pair(s, t);
}

// Whether every corner of the two is as near, so that all between them is, too.
bool areSame(const Segment& a, const Segment& b) {
    if (a.kind() != b.kind() || !isSame(a.start(), b.start(), tol::kCurve) ||
        !isSame(a.end(), b.end(), tol::kCurve))
        return false;
    if (a.kind() == Segment::Kind::Arc)
        return isSame(a.pointAt(0.5), b.pointAt(0.5), tol::kCurve);
    return a.kind() == Segment::Kind::Line || (isSame(a.control1(), b.control1(), tol::kCurve) &&
                                               isSame(a.control2(), b.control2(), tol::kCurve));
}

class Checker {
public:
    Checker(const std::vector<const Contour*>& contours, const CheckOptions& options,
            const std::function<bool(double)>& goesOn)
        : m_contours(contours), m_options(options), m_goesOn(goesOn), m_segments(boxes()) {}

    CheckReport run() {
        const bool isDone = openOnes() && tinyOnes() && duplicates() &&
                            (!m_options.overlapsAndCrossings || (loops() && pairs()));
        // A limit leaves what was found until then to be told of, a cancelled check nothing.
        const bool isTold = !m_isCancelled && overlaps() && crossings();
        std::ranges::stable_sort(
            m_findings, {}, [](const Finding& f) { return std::tuple(f.flaw, f.first, f.second); });
        return {std::move(m_findings), isDone && isTold};
    }

private:
    struct Owner {
        std::uint32_t contour;
        std::uint32_t segment; // in the contour
    };
    struct Overlapping {
        std::uint32_t first;
        std::uint32_t second;
        std::uint32_t segment; // of the first
        Stretch stretch;
    };
    // Along the first contour, where another one hangs together with it for long enough.
    struct Way {
        std::uint32_t contour;
        double from, to;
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
    static constexpr double kAllPairs = 0.99; // the part that is done then

    bool goesOn(double part) {
        m_isCancelled = m_isCancelled || !m_goesOn(part);
        return !m_isCancelled;
    }
    // `from` and `to` are the parts that are done at the start and end of a step.
    bool asks(std::size_t i, std::size_t count, double from, double to) {
        return i % kEvery != 0 || goesOn(partOfAll(from, to, double(i) / double(count)));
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
            double nearest = upTo(m_options.gap);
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
        const double smallest = downTo(m_options.smallest);
        for (std::size_t c = 0; c < m_contours.size(); ++c) {
            if (!asks(c, m_contours.size(), 0.1, 0.15))
                return false;
            Finding tiny{Flaw::TinySegments, c, c, {}, 0.0, 0};
            const auto& segments = m_contours[c]->segments();
            for (std::size_t s = 0; s < segments.size(); ++s) {
                // The length of a cubic takes long, and this rules out nearly all.
                const Bounds& box = m_segments.box(m_firstOwner[c] + s);
                if (isExactlyAtMost(smallest, std::max(box.width(), box.height())))
                    continue;
                const double size = segments[s].length();
                if (isExactlyAtMost(smallest, size))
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
            tree.at(grown({whole[c].min, whole[c].min}, tol::kCurve), [&](std::size_t other) {
                if (other < c && m_original[other] == other &&
                    isSame(whole[c].max, whole[other].max, 2.0 * tol::kCurve))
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
        const auto meet = [](Vec2 p, Vec2 q) { return isSame(p, q, tol::kCurve); };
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
                m_segments.at(grown({p, p}, tol::kCurve), [&](std::size_t i) {
                    isOn = m_owners[i].contour == two &&
                           isNothing(distanceTo(this->segment(m_owners[i]), p), tol::kCurve);
                    return !isOn;
                });
                return isOn;
            });
        });
    }

    // ---- Two segments

    bool isFull() const {
        return m_overlaps.size() + m_crossings.size() + m_unsure.size() >= m_options.mostKept;
    }

    bool pairs() {
        std::size_t count = 0;
        for (std::size_t i = 0; i < m_owners.size(); ++i) {
            if (isRepeated(m_owners[i].contour))
                continue;
            const double part = 0.35 + (kAllPairs - 0.35) * double(i) / double(m_owners.size());
            bool isOn = i % kEvery != 0 || goesOn(part);
            if (isOn)
                m_segments.at(grown(m_segments.box(i), tol::kCurve), [&](std::size_t k) {
                    if (k <= i || isRepeated(m_owners[k].contour))
                        return true;
                    ++count;
                    pair(i, k);
                    isOn = count < m_options.mostPairs && !isFull() &&
                           (count % kEvery != 0 || goesOn(part));
                    return isOn;
                });
            if (!isOn)
                return false;
        }
        return true;
    }

    void pair(std::size_t i, std::size_t k) {
        const Owner a = m_owners[i];
        const Owner b = m_owners[k];
        // Every short piece runs along what it crosses. Whether that is an overlap or a crossing
        // can only be told together with the pieces before and after it.
        const std::size_t before = m_overlaps.size();
        if (canOverlap(segment(a), m_segments.box(i), segment(b), m_segments.box(k)))
            for (const Stretch& stretch : commonStretches(segment(a), segment(b)))
                m_overlaps.push_back({a.contour, b.contour, a.segment, stretch});
        if (a.contour != b.contour)
            return;
        std::vector<Crossing>& found = m_overlaps.size() > before ? m_unsure : m_crossings;
        const Contour& contour = *m_contours[a.contour];
        const bool follows = b.segment == a.segment + 1;
        const bool closes =
            contour.closed() && a.segment == 0 && b.segment + 1 == contour.segments().size();
        for (const Meeting& meeting : meetings(segment(a), segment(b)))
            // Nearly all there are, so they are not kept even for a while.
            if (!(follows && isExactly(meeting.ta, 1.0) && isExactly(meeting.tb, 0.0)) &&
                !(closes && isExactly(meeting.ta, 0.0) && isExactly(meeting.tb, 1.0)))
                found.push_back(
                    {a.contour, a.segment, b.segment, meeting.ta, meeting.tb, meeting.point});
    }

    // How far along the contour each segment starts, and the length of all.
    static std::vector<double> startsOf(const Contour& contour) {
        std::vector<double> starts{0.0};
        for (const Segment& segment : contour.segments())
            starts.push_back(starts.back() + segment.length());
        return starts;
    }
    static double along(const Contour& contour, const std::vector<double>& starts, std::uint32_t s,
                        double t) {
        const Segment& segment = contour.segments()[s];
        if (segment.kind() == Segment::Kind::Cubic && t > 0.0 && t < 1.0)
            return starts[s] + segment.split(t).first.length();
        return starts[s] + t * (starts[s + 1] - starts[s]);
    }

    // Of these there can be a million, and it takes a while to find where on a curve they are.
    bool goesOnWith(std::size_t i) { return i % kEvery != 0 || goesOn(kAllPairs); }

    bool overlaps() {
        std::ranges::stable_sort(m_overlaps, {}, [](const Overlapping& each) {
            return std::tuple(each.first, each.second, each.segment, each.stretch.from);
        });
        std::vector<Way> overlapping;
        std::vector<double> starts; // of the first contour, which can be long and run along many
        for (std::size_t i = 0; i < m_overlaps.size();) {
            if (i == 0 || m_overlaps[i - 1].first != m_overlaps[i].first)
                starts = startsOf(*m_contours[m_overlaps[i].first]);
            std::size_t end = i;
            while (end < m_overlaps.size() && m_overlaps[end].first == m_overlaps[i].first &&
                   m_overlaps[end].second == m_overlaps[i].second)
                ++end;
            if (!overlapsOf(i, end, starts, overlapping))
                return false;
            i = end;
        }
        // What runs along another for long enough does not cross it there as well.
        std::ranges::sort(overlapping, {},
                          [](const Way& w) { return std::pair(w.contour, w.from); });
        std::ranges::stable_sort(m_unsure, {}, &Crossing::contour);
        for (std::size_t i = 0; i < m_unsure.size(); ++i) {
            if (!goesOnWith(i))
                return false;
            const Crossing& each = m_unsure[i];
            const Contour& contour = *m_contours[each.contour];
            if (i == 0 || m_unsure[i - 1].contour != each.contour)
                starts = startsOf(contour);
            const double way = along(contour, starts, each.segmentA, each.ta);
            // The ones of a contour lie apart from each other, so it can only be in the last one
            // that starts before it.
            const auto after = std::ranges::upper_bound(
                overlapping, std::pair(each.contour, upTo(way, tol::kCurve)), {},
                [](const Way& w) { return std::pair(w.contour, w.from); });
            if (after == overlapping.begin() || std::prev(after)->contour != each.contour ||
                isLess(std::prev(after)->to, way, tol::kCurve))
                m_crossings.push_back(each);
        }
        return true;
    }

    // Of two contours, or of one with itself. Only where the stretches hang together for long
    // enough is it an overlap: what crosses another at many places does not run along it.
    bool overlapsOf(std::size_t begin, std::size_t end, const std::vector<double>& starts,
                    std::vector<Way>& overlapping) {
        const std::uint32_t index = m_overlaps[begin].first;
        const std::uint32_t other = m_overlaps[begin].second;
        const Contour& contour = *m_contours[index];
        struct Chain {
            double from, to;
            double covered; // some of it may be there more than once
            double length;  // with all of that
            double longest;
            Vec2 middle; // of the longest stretch
        };
        std::vector<Chain> chains;
        for (std::size_t i = begin; i < end; ++i) {
            if (!goesOnWith(i))
                return false;
            const Overlapping& each = m_overlaps[i];
            const double from = along(contour, starts, each.segment, each.stretch.from);
            const double to = along(contour, starts, each.segment, each.stretch.to);
            // Stretches shorter than tol::kCurve are not in the list.
            if (chains.empty() || isMore(from, chains.back().to, 2.0 * tol::kCurve))
                chains.push_back({from, from, 0.0, 0.0, 0.0, {}});
            Chain& chain = chains.back();
            chain.covered += std::max(0.0, to - std::max(from, chain.to));
            chain.to = std::max(chain.to, to);
            chain.length += each.stretch.length;
            // Of equally long ones the first, wherever the drawing lies.
            if (isMore(each.stretch.length, chain.longest)) {
                chain.longest = each.stretch.length;
                chain.middle = contour.segments()[each.segment].pointAt(
                    0.5 * (each.stretch.from + each.stretch.to));
            }
        }
        // One may go on over the start of a closed contour.
        const bool goesRound =
            contour.closed() && chains.size() > 1 &&
            isAtMost(chains.front().from + starts.back(), chains.back().to, 2.0 * tol::kCurve);
        const double atStart = chains.front().covered + chains.back().covered;
        Finding all{Flaw::Overlap, index, other, {}, 0.0, 1};
        double longest = 0.0;
        for (std::size_t i = 0; i < chains.size(); ++i) {
            const Chain& chain = chains[i];
            const bool isAtStart = goesRound && (i == 0 || i + 1 == chains.size());
            if (isAtMost((isAtStart ? atStart : chain.covered), tol::kJoinGap))
                continue;
            all.size += chain.length;
            if (isMore(chain.longest, longest)) {
                longest = chain.longest;
                all.at = chain.middle;
            }
            if (index == other)
                overlapping.push_back({index, chain.from, chain.to});
        }
        if (all.size > 0.0)
            m_findings.push_back(all);
        return true;
    }

    bool crossings() {
        std::ranges::stable_sort(m_crossings, {}, &Crossing::contour);
        for (std::size_t i = 0; i < m_crossings.size();) {
            const std::uint32_t contour = m_crossings[i].contour;
            std::size_t end = i;
            while (end < m_crossings.size() && m_crossings[end].contour == contour)
                ++end;
            if (!crossingsOf(contour, i, end))
                return false;
            i = end;
        }
        return true;
    }

    // Segments that follow each other meet at their common end, and with tiny ones between them
    // others do, too. That is no crossing: along the contour it is one place, not two.
    // Where it crosses itself in a corner, several pairs of segments find the same crossing.
    bool crossingsOf(std::uint32_t index, std::size_t begin, std::size_t end) {
        const Contour& contour = *m_contours[index];
        const std::vector<double> starts = startsOf(contour);
        const double whole = starts.back();
        const auto wayTo = [&](std::uint32_t s, double t) {
            const double way = along(contour, starts, s, t);
            return contour.closed() && isNothing(whole - way) ? 0.0 : way;
        };
        struct Place {
            double from, to;
            Vec2 point;
        };
        std::vector<Place> places;
        for (std::size_t i = begin; i < end; ++i) {
            if (!goesOnWith(i))
                return false;
            const Crossing& each = m_crossings[i];
            const auto [from, to] =
                std::minmax({wayTo(each.segmentA, each.ta), wayTo(each.segmentB, each.tb)});
            const double back = whole - (to - from);
            // The ends of an open contour at the same place are a gap, as those nearby are.
            if (isMore(to, from, tol::kCurve) && isSomething(back, tol::kCurve))
                places.push_back({from, to, each.point});
        }
        std::ranges::sort(places, {}, [](const Place& p) { return std::pair(p.from, p.to); });
        std::vector<Place> kept;
        for (const Place& place : places) {
            bool isNew = true;
            for (std::size_t k = kept.size();
                 k-- > 0 && isAtMost(place.from, kept[k].from, tol::kCurve);)
                isNew = isNew && !isSame(place.to, kept[k].to, tol::kCurve);
            if (isNew)
                kept.push_back(place);
        }
        if (!kept.empty())
            m_findings.push_back(
                {Flaw::SelfCrossing, index, index, kept.front().point, 0.0, kept.size()});
        return true;
    }

    const std::vector<const Contour*>& m_contours;
    const CheckOptions& m_options;
    const std::function<bool(double)>& m_goesOn;
    bool m_isCancelled = false;
    std::vector<Owner> m_owners;           // of every segment
    std::vector<std::size_t> m_firstOwner; // of every contour
    BoxTree m_segments;                    // made from the two above
    std::vector<std::uint32_t> m_original; // itself, or the one it is a duplicate of
    std::vector<Overlapping> m_overlaps;
    std::vector<Crossing> m_crossings;
    std::vector<Crossing> m_unsure; // of pieces that also run along each other
    std::vector<Finding> m_findings;
};

} // namespace

CheckReport check(const std::vector<const Contour*>& contours, const CheckOptions& options,
                  const std::function<bool(double)>& goesOn) {
    return Checker(contours, options, goesOn).run();
}

} // namespace hobel::geom
