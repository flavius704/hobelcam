// SPDX-License-Identifier: EUPL-1.2
#include "geom/doubled.h"

#include "geom/check.h"
#include "geom/compare.h"
#include "geom/order.h"
#include "geom/overlap.h"
#include "geom/path.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <numeric>
#include <tuple>
#include <utility>

namespace hobel::geom {

namespace {

using namespace detail;

// Neither cut away nor left over.
constexpr double kShort = tol::kJoinGap;

// A part of a segment, either on something that stays or not.
struct Piece {
    std::size_t segment; // in the contour
    double from;
    double to;
    double length;
    bool isDoubled; // as found
    bool goes;      // as decided
};

struct Run {
    std::size_t begin;
    std::size_t end;
    double length;
    double doubled; // how much of it was found to be
};

// Neighbours with the same fate. In a closed contour the pieces are turned first, so that no
// run goes over the end.
std::vector<Run> runsOf(std::vector<Piece>& pieces, bool isClosed) {
    if (isClosed) {
        const auto change = std::ranges::adjacent_find(
            pieces, [](const Piece& a, const Piece& b) { return a.goes != b.goes; });
        if (change != pieces.end())
            std::ranges::rotate(pieces, change + 1);
    }
    std::vector<Run> runs;
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        if (i == 0 || pieces[i].goes != pieces[i - 1].goes)
            runs.push_back({i, i, 0.0, 0.0});
        runs.back().end = i + 1;
        runs.back().length += pieces[i].length;
        runs.back().doubled += pieces[i].isDoubled ? pieces[i].length : 0.0;
    }
    return runs;
}

class Remover {
public:
    Remover(const std::vector<const Contour*>& contours, const DoubledOptions& options,
            const std::function<bool(double)>& goesOn)
        : m_contours(contours), m_options(options), m_goesOn(goesOn), m_segments(boxes()),
          m_stays(m_owners.size(), Stays::No) {}

    DoubledOutcome run() {
        m_outcome.contours.resize(m_contours.size());
        m_outcome.isComplete = duplicates() && overlaps();
        std::ranges::sort(m_outcome.cuts, {}, &DoubledCut::contour);
        return std::move(m_outcome);
    }

private:
    struct Owner {
        std::uint32_t contour;
        std::uint32_t segment; // in the contour
    };
    enum class Stays : std::uint8_t { No, Whole, InParts };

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

    void isGone(std::size_t contour) {
        m_outcome.contours[contour] = std::vector<Contour>();
        m_outcome.cuts.push_back(
            {contour, m_contours[contour]->start(), m_contours[contour]->length()});
    }

    // Of the whole work, after the duplicates.
    double partDone() const {
        return std::min(1.0, 0.3 + 0.7 * double(m_done) / double(m_owners.size()));
    }

    bool duplicates() {
        CheckOptions options;
        options.overlapsAndCrossings = false;
        const CheckReport report =
            check(m_contours, options, [&](double part) { return m_goesOn(0.3 * part); });
        for (const Finding& finding : report.findings)
            if (finding.flaw == Flaw::Duplicate)
                isGone(finding.second);
        return report.isComplete;
    }

    bool overlaps() {
        std::vector<double> shortness;
        for (const Contour* contour : m_contours)
            shortness.push_back(-contour->length());
        // Of equally long ones the first, whatever the last digits say.
        const std::vector<std::size_t> ranks = ranksOf(shortness);
        std::vector<std::size_t> order(m_contours.size());
        std::iota(order.begin(), order.end(), std::size_t{0});
        std::ranges::sort(order, {}, [&](std::size_t c) {
            return std::tuple(!m_contours[c]->closed(), ranks[c], c);
        });
        for (std::size_t c : order)
            if (!m_outcome.contours[c] && !lookAt(c))
                return false;
        return true;
    }

    static constexpr std::size_t kEvery = 256;

    bool lookAt(std::size_t contour) {
        const std::vector<Segment>& segments = m_contours[contour]->segments();
        std::vector<Piece> pieces;
        bool isAnyDoubled = false;
        for (std::size_t s = 0; s < segments.size(); ++s) {
            const std::size_t i = m_firstOwner[contour] + s;
            if (m_done++ % kEvery == 0 &&
                !m_goesOn(partDone()))
                return false;
            const auto found = stretchesOn(i);
            if (!found)
                return false;
            isAnyDoubled = isAnyDoubled || !found->empty();
            addPieces(segments[s], s, *found, pieces);
            keep(i, segments[s], pieces);
        }
        if (isAnyDoubled)
            cut(contour, std::move(pieces));
        return true;
    }

    // Where segment i lies on what stays, in order and without overlaps. Nothing if this took
    // too long.
    std::optional<std::vector<Stretch>> stretchesOn(std::size_t i) {
        const Segment& segment = segmentOf(i);
        std::vector<Stretch> found;
        bool goesOn = true;
        m_segments.at(grown(m_segments.box(i), tol::kCurve), [&](std::size_t k) {
            if (m_stays[k] == Stays::No)
                return true;
            ++m_pairs;
            goesOn = m_pairs <= m_options.mostPairs &&
                     (m_pairs % kEvery != 0 ||
                      m_goesOn(partDone()));
            const auto along = [&](const Segment& other) {
                if (!canOverlap(segment, m_segments.box(i), other, m_segments.box(k)))
                    return;
                const auto common = commonStretches(segment, other);
                found.insert(found.end(), common.begin(), common.end());
            };
            if (m_stays[k] == Stays::Whole)
                along(segmentOf(k));
            else
                std::ranges::for_each(m_parts.at(k), along);
            return goesOn;
        });
        if (!goesOn)
            return {};
        std::ranges::sort(found, {}, [](const Stretch& s) { return std::pair(s.from, s.to); });
        std::vector<Stretch> merged;
        for (const Stretch& stretch : found) {
            if (merged.empty() || stretch.from > merged.back().to)
                merged.push_back(stretch);
            else
                merged.back().to = std::max(merged.back().to, stretch.to);
        }
        return merged;
    }

    static void addPieces(const Segment& segment, std::size_t s, const std::vector<Stretch>& found,
                          std::vector<Piece>& pieces) {
        const auto add = [&](double from, double to, bool isDoubled) {
            if (to > from)
                pieces.push_back(
                    {s, from, to, part(segment, from, to).length(), isDoubled, isDoubled});
        };
        double done = 0.0;
        for (const Stretch& stretch : found) {
            add(done, stretch.from, false);
            add(stretch.from, stretch.to, true);
            done = stretch.to;
        }
        add(done, 1.0, false);
    }

    // Notes which parts of segment i stay, the last of `pieces`.
    void keep(std::size_t i, const Segment& segment, const std::vector<Piece>& pieces) {
        const std::size_t s = m_owners[i].segment;
        std::vector<Segment> parts;
        for (std::size_t k = pieces.size(); k-- > 0 && pieces[k].segment == s;) {
            if (isExactly(pieces[k].from, 0.0) && isExactly(pieces[k].to, 1.0)) {
                m_stays[i] = pieces[k].goes ? Stays::No : Stays::Whole;
                return;
            }
            if (!pieces[k].goes)
                parts.push_back(part(segment, pieces[k].from, pieces[k].to));
        }
        m_stays[i] = Stays::InParts;
        m_parts[i] = std::move(parts);
    }

    void cut(std::size_t index, std::vector<Piece> pieces) {
        const Contour& contour = *m_contours[index];
        const bool isClosed = contour.closed();
        const auto decide = [&](const Run& run, bool goes) {
            for (std::size_t i = run.begin; i < run.end; ++i)
                pieces[i].goes = goes;
        };
        for (const Run& run : runsOf(pieces, isClosed))
            if (isNothing(run.length, kShort))
                decide(run, true);
        std::vector<Run> runs = runsOf(pieces, isClosed);
        if (runs.size() == 1 && pieces.front().goes) {
            isGone(index);
            forget(index);
            return;
        }
        for (const Run& run : runs)
            if (m_options.wholeOnly || isNothing(run.doubled, kShort))
                decide(run, false);
        runs = runsOf(pieces, isClosed);

        forget(index);
        if (runs.size() == 1) {
            for (std::size_t s = 0; s < contour.segments().size(); ++s)
                m_stays[m_firstOwner[index] + s] = Stays::Whole;
            return;
        }
        std::vector<std::vector<Segment>> left;
        DoubledCut lost{index, {}, 0.0};
        double longest = -1.0; // of none yet, so that the shortest one counts too
        for (const Run& run : runs) {
            if (!pieces[run.begin].goes) {
                std::vector<Segment> segments = leftOf(index, pieces, run);
                // What only goes back and forth in between leaves no hole.
                if (!left.empty() && follows(left.back(), segments))
                    append(left.back(), std::move(segments));
                else
                    left.push_back(std::move(segments));
                continue;
            }
            lost.length += run.length;
            for (std::size_t i = run.begin; i < run.end; ++i)
                if (isMore(pieces[i].length, longest)) {
                    longest = pieces[i].length;
                    lost.at = contour.segments()[pieces[i].segment].pointAt(
                        0.5 * (pieces[i].from + pieces[i].to));
                }
        }
        if (isClosed && left.size() > 1 && follows(left.back(), left.front())) {
            append(left.back(), std::move(left.front()));
            left.erase(left.begin());
        }
        std::vector<Contour>& contours = m_outcome.contours[index].emplace();
        for (std::vector<Segment>& segments : left)
            contours.push_back(*Contour::fromSegments(std::move(segments), false));
        // One that went round twice is still closed when it goes round once.
        if (isClosed && contours.size() == 1 &&
            isSame(contours.front().start(), contours.front().end()))
            if (PathOutcome closed = close(contours.front(), tol::kSamePoint);
                closed.result == PathResult::Done)
                contours = {startingAt(contour.start(), closed.contours.front())};
        m_outcome.cuts.push_back(lost);
    }

    void forget(std::size_t contour) {
        for (std::size_t s = 0; s < m_contours[contour]->segments().size(); ++s) {
            m_stays[m_firstOwner[contour] + s] = Stays::No;
            m_parts.erase(m_firstOwner[contour] + s);
        }
    }

    static bool follows(const std::vector<Segment>& one, const std::vector<Segment>& next) {
        return isSame(one.back().end(), next.front().start());
    }

    // Where it started before, if that is still on it: the tool may go in there.
    static Contour startingAt(Vec2 start, const Contour& closed) {
        std::vector<Segment> segments = closed.segments();
        const auto first = std::ranges::find_if(
            segments, [&](const Segment& segment) { return isSame(segment.start(), start); });
        if (first != segments.end())
            std::ranges::rotate(segments, first);
        return Contour::fromSegments(std::move(segments), true).value_or(closed);
    }

    static void append(std::vector<Segment>& one, std::vector<Segment> next) {
        next.front() = next.front().withEnds(one.back().end(), next.front().end());
        std::ranges::move(next, std::back_inserter(one));
    }

    // They follow each other as they did in the contour.
    std::vector<Segment> leftOf(std::size_t index, const std::vector<Piece>& pieces, const Run& run) {
        const Contour& contour = *m_contours[index];
        std::vector<Segment> segments;
        for (std::size_t i = run.begin; i < run.end;) {
            const std::size_t s = pieces[i].segment;
            const double from = pieces[i].from;
            double to = pieces[i].to;
            while (++i < run.end && pieces[i].segment == s && isExactly(pieces[i].from, to))
                to = pieces[i].to;
            segments.push_back(part(contour.segments()[s], from, to));
            const std::size_t owner = m_firstOwner[index] + s;
            m_stays[owner] = Stays::InParts;
            m_parts[owner].push_back(segments.back());
        }
        return segments;
    }

    const Segment& segmentOf(std::size_t i) const {
        return m_contours[m_owners[i].contour]->segments()[m_owners[i].segment];
    }

    const std::vector<const Contour*>& m_contours;
    const DoubledOptions& m_options;
    const std::function<bool(double)>& m_goesOn;
    std::vector<Owner> m_owners;                       // of every segment
    std::vector<std::size_t> m_firstOwner;             // of every contour
    BoxTree m_segments;                                // made from the two above
    std::vector<Stays> m_stays;                        // of what was looked at so far
    std::map<std::size_t, std::vector<Segment>> m_parts; // of those that stay in parts
    std::size_t m_done = 0;
    std::size_t m_pairs = 0;
    DoubledOutcome m_outcome;
};

} // namespace

DoubledOutcome removeDoubled(const std::vector<const Contour*>& contours,
                             const DoubledOptions& options,
                             const std::function<bool(double)>& goesOn) {
    return Remover(contours, options, goesOn).run();
}

} // namespace hobel::geom
