// SPDX-License-Identifier: EUPL-1.2
#include "text/anchors.h"

#include "geom/compare.h"
#include "text/font_table.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <ranges>
#include <utility>

namespace hobel::text {

namespace {

// Of all kinds. Fonts have up to some hundreds. A broken one could name the same few billions of
// times, and nobody can stop what is done here.
constexpr int kMostSubtables = 2048;

// Letters that are joined to one. Broken fonts can have more here, too.
constexpr qsizetype kMostJoined = 256;

// Of the search for places, for a whole text: less than a second. The largest table seen here has
// 174 subtables for accents, and so takes some hundred steps for each of them.
constexpr qsizetype kMostSteps = 10'000'000;

// An accent stands on the letter or accent before it, or on one a little further back: accents in
// between can belong to another side of the letter, and signs that nobody sees to no side.
constexpr std::ptrdiff_t kFarthest = 8;

// In units of the font. The point is where the anchor is, but for a unit in some fonts.
constexpr double kNear = 1.5;

} // namespace

Anchors::Anchors(QByteArray gpos) : m_gpos(std::move(gpos)) {
    const qsizetype lookups = number(8);
    if (lookups == 0)
        return;
    int seen = 0;
    for (qsizetype i = 0; i < number(lookups); ++i) {
        const qsizetype lookup = lookups + number(lookups + 2 + 2 * i);
        for (qsizetype k = 0; k < number(lookup + 4); ++k) {
            if (++seen > kMostSubtables)
                return;
            qsizetype kind = number(lookup);
            qsizetype at = lookup + number(lookup + 6 + 2 * k);
            // One that only says where the real one is, further away than 16 bits reach.
            constexpr qsizetype kElsewhere = 9;
            if (kind == kElsewhere) {
                kind = number(at + 2);
                at += 65536 * number(at + 4) + number(at + 6);
            }
            if (kind < 4 || kind > 6 || number(at) != 1)
                continue;
            m_subtables.push_back(
                {kind == 4 ? On::Letter : (kind == 5 ? On::Joined : On::Accent), at});
        }
    }
}

qsizetype Anchors::number(qsizetype at) const {
    return numberIn(m_gpos, at);
}

double Anchors::signedNumber(qsizetype at) const {
    const qsizetype value = number(at);
    return static_cast<double>(value < 32768 ? value : value - 65536);
}

// The place of a glyph in a list of glyphs, or -1.
qsizetype Anchors::covered(qsizetype coverage, quint32 glyph) const {
    const qsizetype wanted = static_cast<qsizetype>(glyph);
    const bool isRanges = number(coverage) == 2;
    if (!isRanges && number(coverage) != 1)
        return -1;
    const qsizetype size = isRanges ? 6 : 2;
    qsizetype from = 0;
    qsizetype to = number(coverage + 2);
    while (from < to) {
        const qsizetype middle = (from + to) / 2;
        const qsizetype entry = coverage + 4 + size * middle;
        const qsizetype first = number(entry);
        const qsizetype last = isRanges ? number(entry + 2) : first;
        if (wanted < first)
            to = middle;
        else if (wanted > last)
            from = middle + 1;
        else
            return isRanges ? number(entry + 4) + wanted - first : middle;
    }
    return -1;
}

Anchors::Anchor Anchors::anchor(qsizetype at) const {
    return {signedNumber(at + 2), signedNumber(at + 4), number(at) == 2};
}

bool Anchors::isAccent(quint32 glyph) const {
    return std::ranges::any_of(m_subtables, [&](const Subtable& table) {
        return covered(table.at + number(table.at + 2), glyph) >= 0;
    });
}

// Whether the font has places for accents on it. Many signs have none, and those that nobody sees.
bool Anchors::isLetter(quint32 glyph) const {
    return std::ranges::any_of(m_subtables, [&](const Subtable& table) {
        return table.on != On::Accent && covered(table.at + number(table.at + 4), glyph) >= 0;
    });
}

// Where accents of this kind go on a glyph. Several for joined letters, one for each.
std::vector<Anchors::Anchor> Anchors::anchorsOf(const Subtable& table, quint32 glyph,
                                                qsizetype kind) const {
    const qsizetype index = covered(table.at + number(table.at + 4), glyph);
    const qsizetype kinds = number(table.at + 6);
    const qsizetype all = table.at + number(table.at + 10);
    if (index < 0 || index >= number(all) || kind >= kinds)
        return {};
    qsizetype from = all; // what the places of the anchors are counted from
    qsizetype row = all + 2 + 2 * kinds * index;
    qsizetype rows = 1;
    if (table.on == On::Joined) {
        from = all + number(all + 2 + 2 * index);
        row = from + 2;
        rows = std::min(number(from), kMostJoined);
    }
    std::vector<Anchor> found;
    for (qsizetype i = 0; i < rows; ++i)
        if (const qsizetype at = number(row + 2 * (kinds * i + kind)); at != 0)
            found.push_back(anchor(from + at));
    return found;
}

QList<QPointF> Anchors::setRight(const QList<quint32>& glyphs, const QList<qsizetype>& starts,
                                 QList<QPointF> positions) {
    const qsizetype count = std::min({glyphs.size(), starts.size(), positions.size()});
    if (m_subtables.empty())
        return positions;

    // How far a glyph has to go up, if it stands on the other one. Nothing if it does not.
    const auto lift = [&](qsizetype accent, qsizetype other,
                          const Subtable& table) -> std::optional<double> {
        const qsizetype index = covered(table.at + number(table.at + 2), glyphs[accent]);
        const qsizetype accents = table.at + number(table.at + 8);
        if (index < 0 || index >= number(accents))
            return std::nullopt;
        const qsizetype record = accents + 2 + 4 * index;
        const Anchor own = anchor(accents + number(record + 2));
        const QPointF way = positions[accent] - positions[other];
        std::optional<double> wrong;
        const std::vector<Anchor> places = anchorsOf(table, glyphs[other], number(record));
        m_steps += 1 + std::ssize(places);
        for (const Anchor& at : places) {
            if (!geom::isSame(way.x(), at.x - own.x, kNear))
                continue;
            const double right = at.y - own.y;
            if (geom::isSame(-way.y(), right, kNear))
                return 0.0;
            const double qts = (at.namesPoint ? -at.y : at.y) - (own.namesPoint ? -own.y : own.y);
            if (geom::isSame(-way.y(), qts, kNear))
                wrong = right - qts;
        }
        return wrong;
    };

    // What a font says later counts, but an accent that is right somewhere stays there.
    struct Move {
        qsizetype on = 0;
        double up = 0.0;
    };
    const auto moveOf = [&](qsizetype accent, const std::vector<qsizetype>& letters,
                            const std::vector<qsizetype>& accents) {
        std::optional<Move> move;
        for (const Subtable& table : m_subtables | std::views::reverse) {
            ++m_steps;
            if (covered(table.at + number(table.at + 2), glyphs[accent]) < 0)
                continue;
            const std::vector<qsizetype>& others = table.on == On::Accent ? accents : letters;
            for (const qsizetype on : others | std::views::reverse | std::views::take(kFarthest)) {
                const std::optional<double> up = lift(accent, on, table);
                if (up && geom::isExactly(*up, 0.0))
                    return std::optional(Move{on, 0.0});
                if (up && !move)
                    move = {on, *up};
            }
        }
        return move;
    };

    QList<QPointF> result = positions;
    for (qsizetype first = 0, end = 0; first < count; first = end) {
        while (end < count && starts[end] == starts[first])
            ++end;
        if (end - first < 2)
            continue;
        if (m_steps > kMostSteps)
            break;
        std::vector<bool> areAccents;
        for (qsizetype i = first; i < end; ++i)
            areAccents.push_back(isAccent(glyphs[i]));
        m_steps += (end - first) * std::ssize(m_subtables);
        // From the letter to its accents, whichever way the text is read.
        bool isTurned = areAccents.front() && !areAccents.back();
        const auto accent = std::ranges::find(areAccents, true) - areAccents.begin();
        if (!areAccents.front() && !areAccents.back() && accent < end - first) {
            // Signs that carry no accents can stand at both ends, and say nothing about the way.
            const auto hasLetter = [&](qsizetype from, qsizetype to) {
                m_steps += (to - from) * std::ssize(m_subtables);
                return std::ranges::any_of(glyphs.sliced(from, to - from),
                                           [&](quint32 glyph) { return isLetter(glyph); });
            };
            isTurned = !hasLetter(first, first + accent) && hasLetter(first + accent, end);
        }
        const auto at = [&](qsizetype step) { return isTurned ? end - 1 - step : first + step; };
        std::vector<qsizetype> letters;
        std::vector<qsizetype> accents;
        for (qsizetype step = 0; step < end - first; ++step) {
            const qsizetype i = at(step);
            const bool isAccentHere = areAccents[static_cast<std::size_t>(i - first)];
            if (isAccentHere && m_steps <= kMostSteps)
                if (const std::optional<Move> move = moveOf(i, letters, accents))
                    result[i].ry() += result[move->on].y() - positions[move->on].y() - move->up;
            // The font can place accents on one that it places nowhere itself.
            accents.push_back(i);
            if (!isAccentHere)
                letters.push_back(i);
        }
    }
    return result;
}

} // namespace hobel::text
