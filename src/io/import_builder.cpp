// SPDX-License-Identifier: EUPL-1.2
#include "io/import_builder.h"

#include "geom/compare.h"
#include "geom/number.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>

namespace hobel::io {

using geom::Segment;

namespace {

// So that a damaged file with a new kind of object on every line gives no endless report.
constexpr std::size_t kMostNotes = 200;
constexpr int kLongestName = 100; // in a note

constexpr std::array kCommonTexts{
    ImportText{"unsupported", "1 %2 object was left out, because this kind is not read.",
               "%1 %2 objects were left out, because this kind is not read."},
    ImportText{"invalid", "1 %2 object was left out, because its values are missing or impossible.",
               "%1 %2 objects were left out, because their values are missing or impossible."},
    ImportText{"hidden", "1 %2 object was left out, because it is hidden in the file.",
               "%1 %2 objects were left out, because they are hidden in the file."},
    ImportText{"vanished", "1 %2 object was left out, because it has no length.",
               "%1 %2 objects were left out, because they have no length."},
    ImportText{"too_far", "1 %2 object was left out, because it is too far away or too large.",
               "%1 %2 objects were left out, because they are too far away or too large."},
    ImportText{"colours", "1 object has a colour of its own and gets that of its layer.",
               "%1 objects have a colour of their own and get that of their layer."},
    ImportText{"tiny_pieces", "1 piece without a length was left out of an object.",
               "%1 pieces without a length were left out of objects."},
    ImportText{"open_ends", "1 open line ends where it begins. It was left open.",
               "%1 open lines end where they begin. They were left open."},
    ImportText{"other_units", "The file says its units are %2. Those you gave were used.", ""},
    ImportText{"cut_short", "The file ends before its end. What came after is missing.", ""},
};

bool isTiny(const Segment& segment) {
    if (segment.kind() != Segment::Kind::Cubic)
        return geom::isNothing(segment.length());
    // Never shorter than the curve, and quicker than its length.
    return geom::isNothing(geom::distance(segment.start(), segment.control1()) +
                           geom::distance(segment.control1(), segment.control2()) +
                           geom::distance(segment.control2(), segment.end()));
}

bool isInReach(geom::Vec2 p) {
    return std::abs(p.x) <= doc::kLargestCoordinate && std::abs(p.y) <= doc::kLargestCoordinate;
}

// The control points count as well: a project file holds them, and numbers too large to
// reckon with can make the box of a curve look small.
bool isInReach(const geom::Contour& contour) {
    const geom::Bounds box = contour.bounds();
    return isInReach(box.min) && isInReach(box.max) &&
           std::ranges::all_of(contour.segments(), [](const Segment& s) {
               return s.kind() != Segment::Kind::Cubic ||
                      (isInReach(s.control1()) && isInReach(s.control2()));
           });
}

// Adds `segment` with these ends, which lie at most a tiny piece beside its own. False if nothing
// is left of it then.
bool addMoved(std::vector<Segment>& kept, const Segment& segment, geom::Vec2 start,
              geom::Vec2 end) {
    const double shift =
        geom::distance(segment.start(), start) + geom::distance(segment.end(), end);
    // An arc keeps its shape, so that its far side moves by this much. The ends of nearly a full
    // turn are close together, and a tiny shift would change its size. Its halves have ends that
    // are far apart.
    const bool isDrawnOut = segment.kind() == Segment::Kind::Arc &&
                            geom::isSomething(std::abs(segment.bulge()) / 2.0 * shift);
    if (isDrawnOut && geom::isSomething(segment.length(), 4.0 * geom::tol::kSamePoint)) {
        const auto [first, second] = segment.split(0.5);
        const Segment before = first.withEnds(start, first.end());
        const Segment after = second.withEnds(second.start(), end);
        if (!isTiny(before) && !isTiny(after)) {
            kept.push_back(before);
            kept.push_back(after);
            return true;
        }
    }
    // So short a one has no shape to keep, but would grow over ends that are further apart.
    const Segment moved = isDrawnOut ? Segment::line(start, end) : segment.withEnds(start, end);
    if (isTiny(moved))
        return false;
    kept.push_back(moved);
    return true;
}

bool isFinite(const geom::Bounds& box) {
    return std::isfinite(box.min.x) && std::isfinite(box.min.y) && std::isfinite(box.max.x) &&
           std::isfinite(box.max.y);
}

} // namespace

QString roundedText(double value) {
    return QString::fromStdString(geom::formatNumber(QString::number(value, 'g', 6).toDouble()));
}

QString colourName(doc::Colour colour) {
    return QStringLiteral("#%1%2%3")
        .arg(colour.red, 2, 16, QLatin1Char('0'))
        .arg(colour.green, 2, 16, QLatin1Char('0'))
        .arg(colour.blue, 2, 16, QLatin1Char('0'));
}

CleanContour cleanContour(const std::vector<Segment>& segments, bool closed) {
    CleanContour result;
    std::vector<Segment> kept;
    kept.reserve(segments.size());
    for (const Segment& segment : segments) {
        if (!isFinite(segment.bounds()))
            return result;
        // From the end of the last piece that was kept, or from the beginning, so that many tiny
        // ones add up to one that stays.
        const geom::Vec2 from = kept.empty() ? segments.front().start() : kept.back().end();
        if (!addMoved(kept, segment, from, segment.end()))
            ++result.tinyPieces;
    }
    while (closed && !kept.empty() && kept.back().end() != kept.front().start()) {
        const geom::Vec2 beginning = kept.front().start();
        const Segment last = kept.back();
        kept.pop_back();
        if (addMoved(kept, last, last.start(), beginning))
            break;
        ++result.tinyPieces;
    }
    result.vanished = kept.empty();
    result.contour = geom::Contour::fromSegments(std::move(kept), closed);
    return result;
}

void ImportBuilder::note(const char* code, const QString& what, qint64 count) {
    if (count == 0)
        return;
    std::pair key(QString::fromLatin1(code), what.left(kLongestName));
    auto found = m_notes.constFind(key);
    if (found == m_notes.cend() && m_result.notes.size() >= kMostNotes) {
        key.second = QStringLiteral("other");
        found = m_notes.constFind(key);
    }
    if (found == m_notes.cend()) {
        m_result.notes.push_back({key.first, key.second, 0, {}});
        found = m_notes.insert(key, m_result.notes.size() - 1);
    }
    // A file can ask for more copies than there are numbers.
    qint64& sum = m_result.notes[*found].count;
    sum = count > std::numeric_limits<qint64>::max() - sum ? std::numeric_limits<qint64>::max()
                                                           : sum + count;
}

void ImportBuilder::fail(const char* code, const QString& message, std::optional<qint64> offset) {
    m_result.error = FileError{QString::fromLatin1(code), message, {}};
    m_result.error->offset = offset;
}

bool ImportBuilder::stopAt(qint64 measured, qint64 allowed, const QString& of) {
    fail("limit", QStringLiteral("The drawing has more than %1 %2.").arg(allowed).arg(of));
    m_result.error->measured = measured;
    m_result.error->allowed = allowed;
    return false;
}

qint64 ImportBuilder::segmentsLeft() const {
    return std::max<qint64>(m_mostSegments - m_segments, 0);
}

bool ImportBuilder::hasRoomFor(qint64 segments) {
    return segments <= segmentsLeft() ||
           stopAt(m_segments + segments, m_mostSegments, QStringLiteral("lines and curves"));
}

ImportBuilder::Added ImportBuilder::add(ImportedLayer& layer, const QString& kind,
                                        std::vector<geom::Contour> contours, qint64 tinyPieces,
                                        const std::optional<doc::Colour>& colour) {
    geom::Bounds box;
    qint64 segments = 0;
    for (const geom::Contour& contour : contours) {
        box.include(contour.bounds());
        segments += static_cast<qint64>(contour.segments().size());
    }
    if (!std::ranges::all_of(contours, [](const geom::Contour& c) { return isInReach(c); })) {
        note("too_far", kind);
        return Added::LeftOut;
    }
    m_segments += segments;
    if (++m_objects > m_mostObjects)
        stopAt(m_objects, m_mostObjects, QStringLiteral("objects"));
    else if (m_segments > m_mostSegments)
        stopAt(m_segments, m_mostSegments, QStringLiteral("lines and curves"));
    if (failed())
        return Added::Stopped;

    if (colour && *colour != layer.colour)
        note("colours");
    note("tiny_pieces", {}, tinyPieces);
    for (const geom::Contour& contour : contours)
        if (!contour.closed() && geom::isSame(contour.start(), contour.end()))
            note("open_ends");
    m_result.bounds.include(box);
    layer.objects.emplace_back().contours = std::move(contours);
    return Added::Yes;
}

Imported ImportBuilder::take() {
    for (ImportNote& note : m_result.notes) {
        const auto isIt = [&](const ImportText& t) {
            return note.code == QLatin1StringView(t.code);
        };
        const ImportText* text = nullptr;
        if (const auto own = std::find_if(m_texts.begin(), m_texts.end(), isIt);
            own != m_texts.end())
            text = &*own;
        else if (const auto common = std::find_if(kCommonTexts.begin(), kCommonTexts.end(), isIt);
                 common != kCommonTexts.end())
            text = &*common;
        else
            continue;
        const bool one = note.count == 1 || text->many[0] == '\0';
        // The name comes last: one that contains "%1" must stay as it is.
        note.message = QString::fromLatin1(one ? text->one : text->many);
        if (!one)
            note.message.replace(QStringLiteral("%1"), QString::number(note.count));
        note.message.replace(QStringLiteral("%2"), note.what);
    }
    if (m_result.error)
        m_result.layers.clear();
    return std::move(m_result);
}

} // namespace hobel::io
