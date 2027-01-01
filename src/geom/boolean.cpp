// SPDX-License-Identifier: EUPL-1.2
#include "geom/boolean.h"

#include "geom/compare.h"
#include "geom/intersect.h"
#include "geom/polynomial.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <numbers>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace hobel::geom {

namespace {

// Above this the distance between neighbouring numbers comes too close to
// tol::kSamePoint. About 280 km.
constexpr double kLargest = tol::kSamePoint / std::numeric_limits<double>::epsilon() / 16.0;

// Which part of the work is done after each step, in drawings with many segments.
constexpr double kAdded = 0.05;
constexpr double kFirstPass = 0.5;
constexpr double kCut = 0.85;
constexpr double kEqual = 0.9;
constexpr double kCounted = 0.96;
constexpr double kLinked = 0.98;
// For detail::Asking.
constexpr std::size_t kStep = 100;
constexpr std::size_t kMeeting = 1000;

// Points, where all that are closer than tol::kSamePoint count as the first of them.
// Any two nodes are therefore further apart than that.
class Nodes {
public:
    std::size_t at(Vec2 p) {
        const Cell cell = cellOf(p);
        std::size_t best = m_points.size();
        double nearest = tol::kSamePoint;
        for (std::int64_t x = cell.x - 1; x <= cell.x + 1; ++x)
            for (std::int64_t y = cell.y - 1; y <= cell.y + 1; ++y) {
                const auto found = m_cells.find({x, y});
                if (found == m_cells.end())
                    continue;
                for (std::size_t i : found->second)
                    if (const double d = distance(m_points[i], p); isExactlyAtMost(d, nearest)) {
                        nearest = d;
                        best = i;
                    }
            }
        if (best == m_points.size()) {
            m_points.push_back(p);
            m_cells[cell].push_back(best);
        }
        return best;
    }
    Vec2 operator[](std::size_t i) const { return m_points[i]; }
    std::size_t size() const { return m_points.size(); }

private:
    struct Cell {
        std::int64_t x, y;
        friend bool operator==(const Cell&, const Cell&) = default;
    };
    struct Hash {
        std::size_t operator()(const Cell& c) const {
            constexpr std::uint64_t kOdd = 0x9E3779B97F4A7C15u; // 2^64 / golden ratio
            const std::uint64_t h = static_cast<std::uint64_t>(c.x) * kOdd;
            return static_cast<std::size_t>(((h ^ (h >> 32)) + static_cast<std::uint64_t>(c.y)) *
                                            kOdd);
        }
    };
    static Cell cellOf(Vec2 p) {
        constexpr double kSize = 2.0 * tol::kSamePoint;
        return {static_cast<std::int64_t>(std::floor(p.x / kSize)),
                static_cast<std::int64_t>(std::floor(p.y / kSize))};
    }

    std::vector<Vec2> m_points;
    std::unordered_map<Cell, std::vector<std::size_t>, Hash> m_cells;
};

// The part of a segment between two parameters, moved so that it ends exactly at p
// and q, which are within a few tolerances of it.
Segment partOf(const Segment& s, double from, double to, Vec2 p, Vec2 q) {
    const bool whole = isExactly(from, 0.0) && isExactly(to, 1.0);
    if (whole && p == s.start() && q == s.end())
        return s;
    switch (s.kind()) {
    case Segment::Kind::Line:
        break;
    case Segment::Kind::Arc:
        return Segment::arc(p, q, whole ? s.bulge() : std::tan(0.25 * s.sweep() * (to - from)));
    case Segment::Kind::Cubic: {
        Segment part = to < 1.0 ? s.split(to).first : s;
        if (from > 0.0)
            part = part.split(from / to).second;
        return part.withEnds(p, q);
    }
    }
    return Segment::line(p, q);
}

// Whether no place of the first one is farther than that from the other.
bool staysWithin(const Segment& a, const Segment& b, double most) {
    constexpr int kChecks = 7;
    for (int i = 1; i <= kChecks; ++i) {
        const Vec2 p = a.pointAt(double(i) / (kChecks + 1));
        if (!isSame(p, b.pointAt(nearestParameter(b, p)), most))
            return false;
    }
    return true;
}

// Whether a narrow contour is wider than tol::kSamePoint in some place.
bool isSliver(const Contour& contour) {
    const auto& all = contour.segments();
    for (std::size_t i = 0; i < all.size(); ++i) {
        bool isApart = all.size() > 1;
        for (std::size_t k = 0; isApart && k < all.size(); ++k)
            isApart = k == i || !staysWithin(all[i], all[k], tol::kSamePoint);
        if (isApart)
            return true;
    }
    return false;
}

// Where a segment turns from rising to falling or from left to right.
std::vector<double> turningPoints(const Segment& s) {
    std::vector<double> found;
    if (s.kind() == Segment::Kind::Arc) {
        constexpr double kQuarter = std::numbers::pi / 2.0;
        const Vec2 d = s.startDirection();
        const double first = std::atan2(d.y, d.x) / kQuarter;
        const double last = first + s.sweep() / kQuarter;
        for (double k = std::ceil(std::min(first, last)); k <= std::max(first, last); k += 1.0)
            found.push_back((k - first) / (last - first));
    } else if (s.kind() == Segment::Kind::Cubic) {
        const Vec2 c = s.control1() - s.start();
        const Vec2 b = (s.control2() - s.control1()) - c;
        const Vec2 a = (s.end() - s.control2()) - (s.control2() - s.control1()) - b;
        for (const auto& derivative :
             {std::array{c.x, 2.0 * b.x, a.x}, std::array{c.y, 2.0 * b.y, a.y}})
            for (double t : signChanges(derivative))
                found.push_back(t);
    }
    return found;
}

double along(Vec2 p, bool vertical) {
    return vertical ? p.y : p.x;
}

// Sums of values filed under keys known beforehand, of those with a key above a
// given number, while values come and go. A Fenwick tree over the keys from the top
// down.
class SumAbove {
public:
    using Value = std::array<int, 2>;

    explicit SumAbove(std::vector<double> keys) : m_keys(std::move(keys)) {
        std::ranges::sort(m_keys);
        m_keys.erase(std::unique(m_keys.begin(), m_keys.end()), m_keys.end());
        m_tree.assign(m_keys.size() + 1, Value{});
    }
    void add(double key, const Value& value, int factor) {
        const auto at = std::ranges::lower_bound(m_keys, key);
        for (std::size_t i = static_cast<std::size_t>(m_keys.end() - at); i < m_tree.size();
             i += i & (~i + 1))
            for (std::size_t k = 0; k < value.size(); ++k)
                m_tree[i][k] += factor * value[k];
    }
    Value above(double x) const {
        Value sum{};
        const auto first = std::ranges::upper_bound(m_keys, x);
        for (std::size_t i = static_cast<std::size_t>(m_keys.end() - first); i > 0;
             i -= i & (~i + 1))
            for (std::size_t k = 0; k < sum.size(); ++k)
                sum[k] += m_tree[i][k];
        return sum;
    }

private:
    std::vector<double> m_keys;
    std::vector<Value> m_tree;
};

// The closed intervals that hold a number, of those added and not yet removed. A
// segment tree over the interval ends, where each interval is filed in the nodes
// that together cover it. No two of those lie on one path to the root, so a query
// meets each interval once.
class Stabbing {
public:
    Stabbing(std::vector<double> ends, std::size_t count)
        : m_ends(std::move(ends)), m_alive(count) {
        std::ranges::sort(m_ends);
        m_ends.erase(std::unique(m_ends.begin(), m_ends.end()), m_ends.end());
        m_slots = 2 * m_ends.size() + 1;
        m_nodes.resize(2 * m_slots);
    }
    // Both ends must be among those given at the start.
    void add(std::size_t id, double low, double high) {
        m_alive[id] = true;
        std::size_t from = slotOf(low) + m_slots;
        std::size_t to = slotOf(high) + m_slots + 1;
        for (; from < to; from /= 2, to /= 2) {
            if (from % 2 == 1)
                m_nodes[from++].push_back(id);
            if (to % 2 == 1)
                m_nodes[--to].push_back(id);
        }
    }
    // Removed lazily, by the next query that comes across it.
    void remove(std::size_t id) { m_alive[id] = false; }
    template <class Visit> void holding(double x, Visit visit) {
        for (std::size_t i = slotOf(x) + m_slots; i > 0; i /= 2) {
            std::erase_if(m_nodes[i], [&](std::size_t id) { return !m_alive[id]; });
            for (std::size_t id : m_nodes[i])
                visit(id);
        }
    }

private:
    // Slot 2k + 1 is the end k itself, slot 2k the gap below it.
    std::size_t slotOf(double x) const {
        const auto at = std::ranges::lower_bound(m_ends, x);
        const auto k = static_cast<std::size_t>(at - m_ends.begin());
        return at != m_ends.end() && isExactly(*at, x) ? 2 * k + 1 : 2 * k;
    }

    std::vector<double> m_ends;
    std::vector<bool> m_alive;
    std::size_t m_slots = 0;
    std::vector<std::vector<std::size_t>> m_nodes;
};

class Combiner {
public:
    Combiner(const GoesOn& goesOn, PartsLimit& limit, std::vector<Contour>* slivers = nullptr)
        : m_asking(goesOn), m_limit(limit), m_slivers(slivers) {
        m_limit.isExceeded = false;
        m_asking.begin(0.0, 0.0);
    }

    bool add(const Region& region, std::size_t operand);
    std::optional<std::vector<Contour>> run(BooleanOperation operation,
                                            std::array<FillRule, 2> rules);

private:
    // Too many parts, so the work stops as if it had been given up.
    void refuse() {
        m_limit.isExceeded = true;
        m_asking.stop();
    }

    // How often each of the two operands runs along an edge, against its direction
    // counted negative. Also used for winding numbers.
    using Count = std::array<int, 2>;
    static void addTo(Count& sum, const Count& c, int factor) {
        for (std::size_t k = 0; k < sum.size(); ++k)
            sum[k] += factor * c[k];
    }

    // Its end nodes are looked up once. Later a node can come up closer to an end,
    // and then neighbouring sources would no longer share it.
    struct Source {
        Segment segment;
        std::size_t operand;
        std::size_t start, end;
    };
    // Part of a source that rises or falls all the way in both x and y, apart from
    // what the tolerance allows. So it cannot come back to where it was, and a line
    // along an axis crosses it at most once.
    struct Piece {
        std::size_t source;
        double from, to;
        std::size_t start, end;
        Segment shape;
        Bounds box;
        Count count{};
        bool checked = false;
    };
    struct Cut {
        double t;
        std::size_t node;
    };
    // A piece on the outline of the result, with the inside on its left.
    struct Step {
        std::size_t piece;
        bool forward;
    };

    void addPieces(std::size_t source, double from, double to, std::size_t start, std::size_t end,
                   std::vector<Cut> cuts, std::vector<Piece>& pieces) const;
    void cutWhereTheyMeet();
    bool cutOnce(bool onlyShorter);
    std::vector<Cut> shortening(const Piece& piece, std::vector<Cut> cuts) const;
    static bool partSlowly(const Piece& a, const Piece& b, const Meeting& meeting);
    bool sameCourse(const Piece& a, const Piece& b) const;
    void mergeEqual();
    std::vector<Count> countRight(double probe);
    void countAlong(bool vertical, double probe, std::vector<Count>& counts);
    std::vector<Step> outline(BooleanOperation operation, std::array<FillRule, 2> rules,
                              double probe);
    bool balanced(const std::vector<Step>& steps) const;
    std::size_t startOf(Step s) const {
        return s.forward ? m_pieces[s.piece].start : m_pieces[s.piece].end;
    }
    std::size_t endOf(Step s) const { return startOf({s.piece, !s.forward}); }
    double angleAt(std::size_t node, std::size_t piece, double radius) const;
    std::vector<std::vector<Step>> link(const std::vector<Step>& steps);
    std::optional<Contour> contourOf(const std::vector<Step>& loop) const;

    std::vector<Source> m_sources;
    std::vector<Piece> m_pieces;
    Nodes m_nodes;
    // Once it says no, every step ends early, and what they made is of no use.
    detail::Asking m_asking;
    PartsLimit& m_limit;
    // What is left out though it is wider than tol::kSamePoint, if anyone asks for it.
    std::vector<Contour>* m_slivers;
    // Two pieces that cancel each other, but are so far apart in some place. The first one stays
    // among the pieces, to see whether anything is around it.
    struct Apart {
        std::size_t piece;
        Segment other;
        Count count; // of the other one, along the first one
    };
    std::vector<Apart> m_apart;
};

bool Combiner::add(const Region& region, std::size_t operand) {
    for (const Contour& contour : region.contours) {
        if (!contour.closed())
            return false;
        const Bounds box = contour.bounds();
        if (!isExactlyLess(std::max({-box.min.x, -box.min.y, box.max.x, box.max.y}), kLargest))
            return false;
        // Nearly every edge makes a part, only those shorter than the tolerance do not. Counted
        // before they take any memory.
        if (contour.segments().size() + m_sources.size() > m_limit.mostWithCuts) {
            refuse();
            return false;
        }
        // Before all others, so that corners of the input stay where they are.
        const std::size_t first = m_sources.size();
        for (const Segment& s : contour.segments()) {
            if (!m_asking.mayGoOn(0.0, kStep))
                return false;
            m_sources.push_back({s, operand, m_nodes.at(s.start()), 0});
        }
        for (std::size_t i = first; i < m_sources.size(); ++i)
            m_sources[i].end =
                i + 1 < m_sources.size() ? m_sources[i + 1].start : m_sources[first].start;
    }
    return true;
}

// Divides one range of a source at the cuts. Leaves out what is shorter than the
// tolerance.
void Combiner::addPieces(std::size_t source, double from, double to, std::size_t start,
                         std::size_t end, std::vector<Cut> cuts, std::vector<Piece>& pieces) const {
    std::ranges::stable_sort(cuts, {}, &Cut::t);
    std::vector<Cut> stops{{from, start}};
    for (const Cut& cut : cuts)
        if (cut.t > stops.back().t && cut.t < to && cut.node != stops.back().node)
            stops.push_back(cut);
    while (stops.size() > 1 && stops.back().node == end)
        stops.pop_back();
    stops.push_back({to, end});
    for (std::size_t i = 1; i < stops.size(); ++i) {
        const Cut& a = stops[i - 1];
        const Cut& b = stops[i];
        if (a.node == b.node)
            continue;
        const Source& s = m_sources[source];
        const Segment shape = partOf(s.segment, a.t, b.t, m_nodes[a.node], m_nodes[b.node]);
        Count count{};
        count[s.operand] = 1;
        pieces.push_back({source, a.t, b.t, a.node, b.node, shape, shape.bounds(), count});
    }
}

// Moving the ends of pieces to common nodes can make them meet others, so this is
// repeated until nothing changes. If it does not settle, the check of the outline
// decides.
void Combiner::cutWhereTheyMeet() {
    constexpr int kPasses = 16;
    // Pieces not much longer than the tolerance may need a cut that leaves none shorter, as a node
    // can lie on the other side of a neighbour. Two passes do not make too many pieces yet.
    constexpr int kFreePasses = 2;
    double begin = kAdded;
    for (int pass = 0; pass < kPasses; ++pass) {
        // Every pass looks only at what the one before it has cut.
        const double end = pass == 0 ? kFirstPass : 0.5 * (begin + kCut);
        m_asking.begin(begin, end);
        if (!cutOnce(pass >= kFreePasses))
            break;
        begin = end;
    }
}

// Whether two pieces with a common node have only run along each other from there to
// where they meet. A cut there would not change the outline, but it would move both
// ends by up to the tolerance. Where two large arcs of nearly the same radius touch,
// that brings them closer beyond the cut, so that the next pass finds another place a
// little further on, up to thousands of times with radii of a few metres.
bool Combiner::partSlowly(const Piece& a, const Piece& b, const Meeting& meeting) {
    // Nearer to the node than any place where the winding numbers are counted, so that
    // these agree on which piece is on which side, even if the two cross on the way.
    constexpr double kNearNode = 0.1;
    constexpr int kChecks = 7;
    const auto fromNode = [&](bool startOfA, bool startOfB) {
        if ((startOfA ? a.start : a.end) != (startOfB ? b.start : b.end))
            return false;
        const double onA = startOfA ? meeting.ta : 1.0 - meeting.ta;
        const double onB = startOfB ? meeting.tb : 1.0 - meeting.tb;
        if (!(onA > 0.0 && onA < kNearNode && onB > 0.0 && onB < kNearNode))
            return false;
        for (int i = 1; i <= kChecks; ++i) {
            const double t = onA * i / (kChecks + 1);
            const Vec2 p = a.shape.pointAt(startOfA ? t : 1.0 - t);
            if (!isSame(p, b.shape.pointAt(nearestParameter(b.shape, p)), 2.0 * tol::kSamePoint))
                return false;
        }
        return true;
    };
    return fromNode(true, true) || fromNode(true, false) || fromNode(false, true) ||
           fromNode(false, false);
}

// The cuts that leave only parts shorter than the piece. Nodes little more than the tolerance
// apart can lie on the pieces between each other: of three, every one on the piece between
// the other two. Cut there, each piece would become the other two and those would be cut
// again, twice as many in every pass.
std::vector<Combiner::Cut> Combiner::shortening(const Piece& piece, std::vector<Cut> cuts) const {
    std::ranges::stable_sort(cuts, {}, &Cut::t);
    const Vec2 end = m_nodes[piece.end];
    const double whole = distance(m_nodes[piece.start], end);
    Cut last{piece.from, piece.start};
    std::erase_if(cuts, [&](const Cut& cut) {
        const Vec2 at = m_nodes[cut.node];
        if (!(cut.t > last.t) || cut.node == last.node ||
            isExactlyAtMost(whole, distance(m_nodes[last.node], at)) ||
            isExactlyAtMost(whole, distance(at, end)))
            return true;
        last = cut;
        return false;
    });
    return cuts;
}

bool Combiner::cutOnce(bool onlyShorter) {
    // Contours that do not even touch can have too many parts as well.
    if (m_pieces.size() > m_limit.mostWithCuts)
        refuse();
    // Once before the sorting and once after it, as with a million pieces each part takes a while.
    if (!m_asking.mayGoOn(0.0, kStep * m_pieces.size()))
        return false;
    std::vector<std::size_t> order(m_pieces.size());
    for (std::size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::ranges::stable_sort(order, {}, [&](std::size_t i) { return m_pieces[i].box.min.x; });
    if (!m_asking.mayGoOn(0.0, kStep * order.size()))
        return false;

    std::vector<std::vector<Cut>> cuts(m_pieces.size());
    std::size_t count = m_pieces.size();
    const auto cut = [&](std::size_t i, double t, std::size_t node) {
        const Piece& p = m_pieces[i];
        if (t <= 0.0 || t >= 1.0 || node == p.start || node == p.end)
            return;
        cuts[i].push_back({std::lerp(p.from, p.to, t), node});
        if (++count > m_limit.mostWithCuts)
            refuse();
    };
    std::vector<std::size_t> active;
    std::size_t done = 0;
    for (std::size_t i : order) {
        const Piece& p = m_pieces[i];
        std::size_t work = active.size();
        std::erase_if(active,
                      [&](std::size_t j) { return isLess(m_pieces[j].box.max.x, p.box.min.x); });
        for (std::size_t j : active) {
            const Piece& q = m_pieces[j];
            if ((p.checked && q.checked) || isLess(q.box.max.y, p.box.min.y) ||
                isLess(p.box.max.y, q.box.min.y))
                continue;
            work += kMeeting;
            for (const Meeting& m : meetings(p.shape, q.shape)) {
                if (partSlowly(p, q, m))
                    continue;
                const std::size_t node = m_nodes.at(m.point);
                cut(i, m.ta, node);
                cut(j, m.tb, node);
            }
        }
        active.push_back(i);
        if (!m_asking.mayGoOn(double(++done) / double(order.size()), work))
            return false;
    }
    bool any = false;
    for (std::size_t i = 0; i < m_pieces.size(); ++i) {
        if (!m_asking.mayGoOn(1.0, kStep))
            return false;
        if (cuts[i].empty())
            continue;
        if (onlyShorter)
            cuts[i] = shortening(m_pieces[i], std::move(cuts[i]));
        any = any || !cuts[i].empty();
    }
    if (!any)
        return false;

    std::vector<Piece> pieces;
    for (std::size_t i = 0; i < m_pieces.size(); ++i) {
        const Piece& p = m_pieces[i];
        if (pieces.size() > m_limit.most)
            refuse();
        if (!m_asking.mayGoOn(1.0, kStep))
            return false;
        if (cuts[i].empty()) {
            pieces.push_back(p);
            pieces.back().checked = true;
        } else {
            addPieces(p.source, p.from, p.to, p.start, p.end, std::move(cuts[i]), pieces);
        }
    }
    m_pieces = std::move(pieces);
    return true;
}

// For pieces between the same two nodes. Both ends were moved by up to the
// tolerance, so the distance in between can be twice that.
bool Combiner::sameCourse(const Piece& a, const Piece& b) const {
    return staysWithin(a.shape, b.shape, 2.0 * tol::kSamePoint);
}

// Replaces pieces on top of each other by the first of them.
void Combiner::mergeEqual() {
    std::map<std::pair<std::size_t, std::size_t>, std::vector<std::size_t>> between;
    std::vector<Piece> kept;
    std::vector<Apart> apart;
    m_asking.begin(kCut, kEqual);
    std::size_t done = 0;
    for (const Piece& p : m_pieces) {
        if (!m_asking.mayGoOn(double(++done) / double(m_pieces.size()), kStep))
            return;
        auto& others = between[std::minmax(p.start, p.end)];
        const auto same =
            std::ranges::find_if(others, [&](std::size_t i) { return sameCourse(p, kept[i]); });
        if (same == others.end()) {
            others.push_back(kept.size());
            kept.push_back(p);
            continue;
        }
        Piece& first = kept[*same];
        const int sign = first.start == p.start ? 1 : -1;
        Count along{};
        addTo(along, p.count, sign);
        addTo(first.count, along, 1);
        if (m_slivers && !staysWithin(p.shape, first.shape, tol::kSamePoint))
            apart.push_back({*same, p.shape, along});
    }
    m_pieces.clear();
    std::ranges::stable_sort(apart, {}, &Apart::piece);
    auto next = apart.begin();
    for (std::size_t i = 0; i < kept.size(); ++i) {
        const auto from = next;
        while (next != apart.end() && next->piece == i)
            ++next;
        const bool isGone = kept[i].count == Count{};
        if (isGone && from == next)
            continue;
        if (isGone)
            for (auto each = from; each != next; ++each)
                m_apart.push_back({m_pieces.size(), each->other, each->count});
        m_pieces.push_back(std::move(kept[i]));
    }
}

// The winding numbers on the right of every piece, next to its point at `probe`.
std::vector<Combiner::Count> Combiner::countRight(double probe) {
    std::vector<Count> counts(m_pieces.size());
    constexpr double kHalf = 0.5 * (kEqual + kCounted);
    m_asking.begin(kEqual, kHalf);
    countAlong(true, probe, counts);
    m_asking.begin(kHalf, kCounted);
    countAlong(false, probe, counts);
    return counts;
}

// Sends a ray to the right from the pieces that are more vertical than horizontal,
// or upwards from the others, and counts what it crosses.
void Combiner::countAlong(bool vertical, double probe, std::vector<Count>& counts) {
    struct Ray {
        std::size_t piece;
        double level; // Coordinate that is the same all along the ray.
        double from;
    };
    std::vector<Ray> rays;
    std::vector<std::size_t> order;
    const auto level = [&](std::size_t node) { return along(m_nodes[node], vertical); };
    const auto across = [&](std::size_t node) { return along(m_nodes[node], !vertical); };
    for (std::size_t i = 0; i < m_pieces.size(); ++i) {
        const Piece& p = m_pieces[i];
        order.push_back(i);
        const Vec2 d = m_nodes[p.end] - m_nodes[p.start];
        if (isExactlyAtMost(std::abs(d.x), std::abs(d.y)) != vertical)
            continue;
        const Vec2 point = p.shape.pointAt(probe);
        rays.push_back({i, along(point, vertical), along(point, !vertical)});
    }
    const auto lowest = [&](std::size_t i) {
        return std::min(level(m_pieces[i].start), level(m_pieces[i].end));
    };
    // Each step before the rays takes a while with many pieces.
    const auto mayStart = [&] { return m_asking.mayGoOn(0.0, kStep * m_pieces.size()); };
    if (!mayStart())
        return;
    std::ranges::stable_sort(rays, {}, &Ray::level);
    if (!mayStart())
        return;
    std::ranges::stable_sort(order, {}, lowest);
    if (!mayStart())
        return;

    // Counts as crossed if it starts on or below the ray and ends above it. Pieces
    // that follow each other share their node, so none is counted twice or missed.
    // A piece beyond the margin on either side of where the ray starts is decided by
    // its ends; only those in between need a closer look.
    constexpr double kMargin = 4.0 * tol::kSamePoint;
    std::vector<double> lows(m_pieces.size());
    std::vector<double> highs(m_pieces.size());
    for (std::size_t i = 0; i < m_pieces.size(); ++i) {
        const double a = across(m_pieces[i].start);
        const double b = across(m_pieces[i].end);
        lows[i] = std::min(a, b) - kMargin;
        highs[i] = std::max(a, b) + kMargin;
    }
    const auto crosses = [&](std::size_t i, const Ray& ray) {
        const Piece& p = m_pieces[i];
        double low = 0.0;
        double high = 1.0;
        if (p.shape.kind() == Segment::Kind::Line) {
            low = (ray.level - level(p.start)) / (level(p.end) - level(p.start));
        } else {
            const bool rises = level(p.end) > level(p.start);
            while (true) {
                const double mid = 0.5 * (low + high);
                if (mid <= low || mid >= high)
                    break;
                const bool above = isExactlyLess(ray.level, along(p.shape.pointAt(mid), vertical));
                (above == rises ? high : low) = mid;
            }
        }
        return isExactlyLess(ray.from, along(p.shape.pointAt(low), !vertical));
    };
    // Seen from the start of the ray, a contour around it runs upwards on the right
    // and to the left above.
    const auto weighted = [&](std::size_t i) {
        const Piece& p = m_pieces[i];
        const int sign = (level(p.end) > level(p.start)) == vertical ? 1 : -1;
        Count c = p.count;
        for (int& k : c)
            k *= sign;
        return c;
    };
    const auto highest = [&](std::size_t i) {
        return std::max(level(m_pieces[i].start), level(m_pieces[i].end));
    };
    std::vector<std::size_t> leaving = order;
    std::ranges::stable_sort(leaving, {}, highest);
    if (!mayStart())
        return;

    // Along a line of text most pieces lie wholly beyond the start of most rays, and
    // these are summed without visiting them one by one.
    SumAbove beyond(lows);
    if (!mayStart())
        return;
    std::vector<double> ends = lows;
    ends.insert(ends.end(), highs.begin(), highs.end());
    Stabbing near(std::move(ends), m_pieces.size());
    if (!mayStart())
        return;
    std::vector<bool> active(m_pieces.size());
    std::size_t next = 0;
    std::size_t gone = 0;
    std::size_t done = 0;
    // There can be very many pieces between two rays.
    const auto mayGoOn = [&](std::size_t work) {
        return m_asking.mayGoOn(double(done) / double(rays.size()), work);
    };
    for (const Ray& ray : rays) {
        std::size_t work = kStep;
        for (; next < order.size() && lowest(order[next]) <= ray.level; ++next) {
            if (!mayGoOn(kStep))
                return;
            const std::size_t i = order[next];
            active[i] = true;
            beyond.add(lows[i], weighted(i), 1);
            near.add(i, lows[i], highs[i]);
        }
        // All of these were added above, since a piece starts no higher than it ends.
        for (; gone < leaving.size() && highest(leaving[gone]) <= ray.level; ++gone) {
            if (!mayGoOn(kStep))
                return;
            const std::size_t i = leaving[gone];
            active[i] = false;
            beyond.add(lows[i], weighted(i), -1);
            near.remove(i);
        }
        Count& count = counts[ray.piece];
        addTo(count, beyond.above(ray.from), 1);
        // A ray starts on its own piece, which is cut where it turns, so this does
        // not happen. Kept so the count never depends on that.
        if (active[ray.piece] && ray.from < lows[ray.piece])
            addTo(count, weighted(ray.piece), -1);
        near.holding(ray.from, [&](std::size_t i) {
            work += kStep;
            if (i != ray.piece && crosses(i, ray))
                addTo(count, weighted(i), 1);
        });
        // The ray starts beyond the piece itself. If that is its left side, the right
        // side lies across it.
        const Piece& own = m_pieces[ray.piece];
        if ((level(own.end) > level(own.start)) != vertical)
            addTo(count, own.count, -1);
        ++done;
        if (!mayGoOn(work))
            return;
    }
}

std::vector<Combiner::Step> Combiner::outline(BooleanOperation operation,
                                              std::array<FillRule, 2> rules, double probe) {
    const auto inside = [&](const Count& winding) {
        std::array<bool, 2> in{};
        for (std::size_t k = 0; k < in.size(); ++k)
            in[k] = rules[k] == FillRule::NonZero ? winding[k] != 0 : winding[k] % 2 != 0;
        switch (operation) {
        case BooleanOperation::Union:
            return in[0] || in[1];
        case BooleanOperation::Intersection:
            return in[0] && in[1];
        case BooleanOperation::Difference:
            break;
        }
        return in[0] && !in[1];
    };
    const std::vector<Count> right = countRight(probe);
    std::vector<Step> steps;
    for (std::size_t i = 0; i < m_pieces.size(); ++i) {
        Count left = right[i];
        for (std::size_t k = 0; k < left.size(); ++k)
            left[k] += m_pieces[i].count[k];
        const bool insideLeft = inside(left);
        if (insideLeft != inside(right[i]))
            steps.push_back({i, insideLeft});
    }
    if (!m_slivers || m_asking.isStopped())
        return steps;
    m_slivers->clear(); // of another probe
    for (const Apart& each : m_apart) {
        const Segment& one = m_pieces[each.piece].shape;
        const bool isBack = one.start() == each.other.end();
        auto sliver =
            Contour::fromSegments({one, isBack ? each.other : each.other.reversed()}, true);
        if (!sliver)
            continue;
        // What is between the two is on the left of the one that is farther to the right.
        const bool isForward = sliver->signedArea() > 0.0;
        Count between = right[each.piece];
        addTo(between, each.count, isForward ? -1 : 1);
        const bool isCovered = inside(between);
        if (isCovered != inside(right[each.piece]))
            m_slivers->push_back(isForward == isCovered ? *sliver : sliver->reversed());
    }
    return steps;
}

// Whether every node is left as often as it is reached. Then any way of linking the
// pieces gives the same area.
bool Combiner::balanced(const std::vector<Step>& steps) const {
    std::vector<int> open(m_nodes.size());
    for (Step s : steps) {
        ++open[startOf(s)];
        --open[endOf(s)];
    }
    return std::ranges::all_of(open, [](int n) { return n == 0; });
}

// Direction from a node to the point where the piece leaves a small circle around
// it. Unlike the tangents this also gives the order of pieces that touch there.
double Combiner::angleAt(std::size_t node, std::size_t piece, double radius) const {
    const Piece& p = m_pieces[piece];
    const Segment shape = p.start == node ? p.shape : p.shape.reversed();
    double low = 0.0;
    double high = 1.0;
    while (true) {
        const double mid = 0.5 * (low + high);
        if (mid <= low || mid >= high)
            break;
        (isExactlyLess(radius, distance(m_nodes[node], shape.pointAt(mid))) ? high : low) = mid;
    }
    const Vec2 d = shape.pointAt(high) - m_nodes[node];
    return std::atan2(d.y, d.x);
}

// Links the pieces to loops that pass every node only once.
std::vector<std::vector<Combiner::Step>> Combiner::link(const std::vector<Step>& steps) {
    std::vector<std::vector<std::size_t>> leaving(m_nodes.size());
    std::vector<double> shortest(m_nodes.size(), std::numeric_limits<double>::infinity());
    for (std::size_t i = 0; i < steps.size(); ++i) {
        const std::size_t from = startOf(steps[i]);
        const std::size_t to = endOf(steps[i]);
        const double chord = distance(m_nodes[from], m_nodes[to]);
        leaving[from].push_back(i);
        shortest[from] = std::min(shortest[from], chord);
        shortest[to] = std::min(shortest[to], chord);
    }

    std::vector<bool> used(steps.size());
    // Following the same area: the first piece clockwise from the way we came.
    const auto follow = [&](std::size_t current) {
        const std::size_t node = endOf(steps[current]);
        std::size_t best = steps.size();
        double least = std::numeric_limits<double>::infinity();
        const bool choice = leaving[node].size() > 1;
        const double radius = 0.5 * shortest[node];
        const double back = choice ? angleAt(node, steps[current].piece, radius) : 0.0;
        for (std::size_t i : leaving[node]) {
            if (used[i])
                continue;
            double turn = choice ? back - angleAt(node, steps[i].piece, radius) : 0.0;
            if (turn < 0.0)
                turn += 2.0 * std::numbers::pi;
            if (isExactlyLess(turn, least)) {
                least = turn;
                best = i;
            }
        }
        return best;
    };

    std::vector<std::vector<Step>> loops;
    constexpr std::size_t kNowhere = std::numeric_limits<std::size_t>::max();
    std::vector<std::size_t> position(m_nodes.size(), kNowhere);
    m_asking.begin(kCounted, kLinked);
    std::size_t done = 0;
    for (std::size_t first = 0; first < steps.size() && !m_asking.isStopped(); ++first) {
        if (used[first])
            continue;
        std::vector<Step> path;
        for (std::size_t i = first; i < steps.size(); i = path.empty() ? steps.size() : follow(i)) {
            used[i] = true;
            if (!m_asking.mayGoOn(double(++done) / double(steps.size()), kStep))
                break;
            position[startOf(steps[i])] = path.size();
            path.push_back(steps[i]);
            const std::size_t begin = position[endOf(steps[i])];
            if (begin == kNowhere)
                continue;
            const auto cut = path.begin() + static_cast<std::ptrdiff_t>(begin);
            loops.emplace_back(cut, path.end());
            path.erase(cut, path.end());
            for (Step s : loops.back())
                position[startOf(s)] = kNowhere;
        }
    }
    return loops;
}

// Puts pieces that follow each other on the same source together again.
std::optional<Contour> Combiner::contourOf(const std::vector<Step>& loop) const {
    const auto continues = [&](Step a, Step b) {
        const Piece& p = m_pieces[a.piece];
        const Piece& q = m_pieces[b.piece];
        return p.source == q.source && a.forward == b.forward &&
               (a.forward ? isExactly(p.to, q.from) : isExactly(p.from, q.to));
    };
    std::size_t first = 0;
    while (first < loop.size() &&
           continues(loop[(first + loop.size() - 1) % loop.size()], loop[first]))
        ++first;
    const auto step = [&](std::size_t k) { return loop[(first + k) % loop.size()]; };
    // Steps i to k as one part of their source, and whether it keeps its shape.
    const auto joined = [&](std::size_t i, std::size_t k) -> std::pair<Segment, bool> {
        const Step a = step(i).forward ? step(i) : step(k);
        const Step b = step(i).forward ? step(k) : step(i);
        const Piece& p = m_pieces[a.piece];
        const Piece& q = m_pieces[b.piece];
        const Segment& source = m_sources[p.source].segment;
        const Segment part = partOf(source, p.from, q.to, m_nodes[p.start], m_nodes[q.end]);
        bool keeps = true;
        // An arc keeps its bulge when its ends move to the nodes. Up to a half turn no
        // point moves more than about three times as far as the ends, as on the
        // pieces. Beyond, it moves by the end shift times diameter over chord, which
        // has no bound: a whole disk can vanish or change its radius.
        if (source.kind() == Segment::Kind::Arc && i != k) {
            const double bulge = std::abs(std::tan(0.25 * source.sweep() * (q.to - p.from)));
            const double shift = distance(part.start(), source.pointAt(p.from)) +
                                 distance(part.end(), source.pointAt(q.to));
            keeps =
                bulge <= 1.0 || isNothing(shift * (1.0 + (1.0 + bulge * bulge) / (2.0 * bulge)));
        }
        return {a.forward ? part : part.reversed(), keeps};
    };
    std::vector<Segment> segments;
    for (std::size_t i = 0; i < loop.size();) {
        std::size_t last = i;
        while (last + 1 < loop.size() && continues(step(last), step(last + 1)))
            ++last;
        // A single piece is taken as it is, so this ends.
        auto [part, keeps] = joined(i, last);
        while (!keeps)
            std::tie(part, keeps) = joined(i, --last);
        segments.push_back(part);
        i = last + 1;
    }
    return Contour::fromSegments(std::move(segments), true);
}

std::optional<std::vector<Contour>> Combiner::run(BooleanOperation operation,
                                                  std::array<FillRule, 2> rules) {
    m_asking.begin(0.0, kAdded);
    for (std::size_t i = 0; i < m_sources.size(); ++i) {
        if (!m_asking.mayGoOn(double(i) / double(m_sources.size()), kStep))
            return std::nullopt;
        const Segment& s = m_sources[i].segment;
        std::vector<Cut> cuts;
        for (double t : turningPoints(s))
            if (t > 0.0 && t < 1.0)
                cuts.push_back({t, m_nodes.at(s.pointAt(t))});
        addPieces(i, 0.0, 1.0, m_sources[i].start, m_sources[i].end, std::move(cuts), m_pieces);
        if (m_pieces.size() > m_limit.mostWithCuts) {
            refuse();
            return std::nullopt;
        }
    }
    cutWhereTheyMeet();
    mergeEqual();

    // Another place on the pieces can help where they run very close to others.
    for (double probe : {0.5, 0.3, 0.8}) {
        if (m_asking.isStopped())
            return std::nullopt;
        const std::vector<Step> steps = outline(operation, rules, probe);
        if (m_asking.isStopped() || !balanced(steps))
            continue;
        const std::vector<std::vector<Step>> loops = link(steps);
        if (m_asking.isStopped())
            return std::nullopt;
        m_asking.begin(kLinked, 1.0);
        std::vector<Contour> result;
        for (const auto& loop : loops) {
            if (!m_asking.mayGoOn(double(result.size()) / double(loops.size()),
                                  kStep * loop.size()))
                return std::nullopt;
            std::optional<Contour> contour = contourOf(loop);
            if (!contour)
                return std::nullopt;
            // What is left between edges that nearly coincide.
            if (isSomething(std::abs(contour->signedArea()), tol::kSamePoint * contour->length()))
                result.push_back(*std::move(contour));
            else if (m_slivers && isSliver(*contour))
                m_slivers->push_back(*std::move(contour));
        }
        return result;
    }
    return std::nullopt;
}

} // namespace

std::optional<std::vector<Contour>> combine(BooleanOperation operation, const Region& a,
                                            const Region& b, const GoesOn& goesOn,
                                            PartsLimit* limit) {
    PartsLimit usual;
    Combiner combiner(goesOn, limit ? *limit : usual);
    if (!combiner.add(a, 0) || !combiner.add(b, 1))
        return std::nullopt;
    return combiner.run(operation, {a.rule, b.rule});
}

std::optional<std::vector<Contour>> mergeOverlaps(const Region& region, const GoesOn& goesOn,
                                                  PartsLimit* limit) {
    return combine(BooleanOperation::Union, region, {}, goesOn, limit);
}

std::optional<std::vector<Contour>>
mergeOverlaps(const Region& region, std::vector<Contour>& slivers, const GoesOn& goesOn) {
    PartsLimit usual;
    Combiner combiner(goesOn, usual, &slivers);
    if (!combiner.add(region, 0))
        return std::nullopt;
    return combiner.run(BooleanOperation::Union, {region.rule, FillRule::NonZero});
}

} // namespace hobel::geom
