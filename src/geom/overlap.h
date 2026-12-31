// SPDX-License-Identifier: EUPL-1.2
#pragma once

// Finding segments that run along each other, and those near a place. Only for the other files of
// this folder.

#include "geom/compare.h"
#include "geom/goes_on.h"
#include "geom/segment.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <utility>
#include <vector>

namespace hobel::geom::detail {

// How far apart two lines may be to count as one.
inline constexpr double kSame = tol::kCurve;

inline Bounds grown(Bounds box, double by) {
    return {box.min - Vec2{by, by}, box.max + Vec2{by, by}};
}

inline bool touch(const Bounds& a, const Bounds& b) {
    return a.min.x <= b.max.x && b.min.x <= a.max.x && a.min.y <= b.max.y && b.min.y <= a.max.y;
}

inline double distanceTo(const Bounds& box, Vec2 p) {
    return length({std::max({box.min.x - p.x, 0.0, p.x - box.max.x}),
                   std::max({box.min.y - p.y, 0.0, p.y - box.max.y})});
}

// Finds the boxes at a place without looking at all of them: a binary tree, each half with
// the boxes on one side of the middle.
class BoxTree {
public:
    explicit BoxTree(std::vector<Bounds> boxes) : BoxTree(std::move(boxes), nullptr, 0.0) {}
    // Asks while it is built, for the same part of the work all the time. Once that stops, the tree
    // still finds everything, only slowly.
    BoxTree(std::vector<Bounds> boxes, Asking& asking, double part)
        : BoxTree(std::move(boxes), &asking, part) {}

    const Bounds& box(std::size_t i) const { return m_boxes[i]; }

    // visit(i) for every box that touches `where`, until it returns false.
    template <typename Visit> void at(const Bounds& where, Visit visit) const {
        descend([&](const Bounds& box) { return touch(box, where); }, visit);
    }

    // visit(i) for every box nearer to p than reach(), which may shrink meanwhile.
    template <typename Reach, typename Visit> void near(Vec2 p, Reach reach, Visit visit) const {
        descend([&](const Bounds& box) { return isExactlyLess(distanceTo(box, p), reach()); },
                [&](std::size_t i) {
                    visit(i);
                    return true;
                });
    }

    // The same, but nearer boxes come roughly first. Quicker if reach() shrinks to what was found.
    template <typename Reach, typename Visit> void nearest(Vec2 p, Reach reach, Visit visit) const {
        if (m_nodes.empty())
            return;
        std::array<std::pair<double, std::uint32_t>, 64> open;
        open[0] = {distanceTo(m_nodes[0].box, p), 0};
        std::size_t count = 1;
        while (count > 0) {
            const auto [distance, self] = open[--count];
            if (isExactlyAtMost(reach(), distance))
                continue;
            const Node& node = m_nodes[self];
            if (node.right != 0) {
                std::pair left(distanceTo(m_nodes[self + 1].box, p), self + 1);
                std::pair right(distanceTo(m_nodes[node.right].box, p), node.right);
                if (left < right)
                    std::swap(left, right);
                open[count++] = left;
                open[count++] = right;
                continue;
            }
            for (std::uint32_t i = node.begin; i < node.end; ++i)
                if (isExactlyLess(distanceTo(m_boxes[m_order[i]], p), reach()))
                    visit(std::size_t(m_order[i]));
        }
    }

private:
    static constexpr std::uint32_t kLeaf = 4;
    // About the simple steps for each box on each level.
    static constexpr std::size_t kStepsEach = 10;

    BoxTree(std::vector<Bounds> boxes, Asking* asking, double part)
        : m_boxes(std::move(boxes)), m_order(m_boxes.size()) {
        std::iota(m_order.begin(), m_order.end(), std::uint32_t{0});
        if (!m_order.empty())
            build(0, std::uint32_t(m_order.size()), asking, part);
    }

    struct Node {
        Bounds box;
        std::uint32_t begin;
        std::uint32_t end;
        std::uint32_t right; // The left child follows its parent. 0 for a leaf.
    };

    std::uint32_t build(std::uint32_t begin, std::uint32_t end, Asking* asking, double part) {
        const auto self = std::uint32_t(m_nodes.size());
        Bounds all;
        Bounds middles;
        for (std::uint32_t i = begin; i < end; ++i) {
            const Bounds& box = m_boxes[m_order[i]];
            all.include(box);
            middles.include(midpoint(box.min, box.max));
        }
        m_nodes.push_back({all, begin, end, 0});
        if (end - begin <= kLeaf ||
            (asking && !asking->mayGoOn(part, kStepsEach * std::size_t(end - begin))))
            return self;
        const bool byX = isExactlyAtMost(middles.height(), middles.width());
        const auto middle = [&](std::uint32_t i) {
            const Vec2 p = midpoint(m_boxes[i].min, m_boxes[i].max);
            return std::pair(byX ? p.x : p.y, i); // the same on every system
        };
        const std::uint32_t half = begin + (end - begin) / 2;
        std::nth_element(m_order.begin() + begin, m_order.begin() + half, m_order.begin() + end,
                         [&](std::uint32_t a, std::uint32_t b) { return middle(a) < middle(b); });
        build(begin, half, asking, part);
        const std::uint32_t right = build(half, end, asking, part);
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

double distanceTo(const Segment& segment, Vec2 p);

// The piece between two parameters. The ends at 0 and 1 are exactly those of the segment.
Segment part(const Segment& segment, double from, double to);

// The parameters 0 and 1 and some between them. Two curves of these kinds that are close at
// all of them, and at both ends of the stretch they have in common, are close between them.
inline constexpr std::array kSamples{0.0, 0.125, 0.25, 0.375, 0.5, 0.625, 0.75, 0.875, 1.0};

struct Stretch {
    double from; // parameters
    double to;
    double length;
};

// Where a runs along b, in the order of a. Stretches up to kSame long are left out.
std::vector<Stretch> commonStretches(const Segment& a, const Segment& b);

// Whether that can be anywhere at all, which is much faster to tell. The boxes are those of the
// segments, or larger.
bool canOverlap(const Segment& a, const Bounds& boxOfA, const Segment& b, const Bounds& boxOfB);

} // namespace hobel::geom::detail
