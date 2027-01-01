// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "io/imported.h"

#include <QHash>
#include <QString>

#include <optional>
#include <span>
#include <utility>
#include <vector>

// What the importers have in common.
namespace hobel::io {

// The sentences for one code of note. %1 is the count and %2 what it is about.
struct ImportText {
    const char* code;
    const char* one;
    const char* many; // empty where the count does not matter
};

// One contour out of the segments of an object, each of which starts about where the one
// before it ends. Pieces no longer than tol::kSamePoint are left out, because they could
// not be moved about: rounding could make their ends one point. The next piece then starts where
// the last one that stayed ends, so no point moves by more than that, however many go.
struct CleanContour {
    std::optional<geom::Contour> contour;
    bool vanished = false; // no contour, because nothing is longer than that
    qint64 tinyPieces = 0;
};
CleanContour cleanContour(const std::vector<geom::Segment>& segments, bool closed);

// Collects the result of an importer, and keeps its limits.
class ImportBuilder {
public:
    // The texts are those the reader has beside the common ones. They must outlive this.
    ImportBuilder(std::span<const ImportText> texts, qint64 mostObjects, qint64 mostSegments)
        : m_texts(texts), m_mostObjects(mostObjects), m_mostSegments(mostSegments) {}

    void note(const char* code, const QString& what = {}, qint64 count = 1);

    void fail(const char* code, const QString& message, std::optional<qint64> offset = {});
    // Fails because there are more of something than allowed. Always false.
    bool stopAt(qint64 measured, qint64 allowed, const QString& of);
    bool failed() const { return m_result.error.has_value(); }

    std::vector<ImportedLayer>& layers() { return m_result.layers; }
    std::vector<std::optional<std::size_t>>& groups() { return m_result.groups; }
    const geom::Bounds& bounds() const { return m_result.bounds; }
    qint64 objects() const { return m_objects; }
    qint64 segmentsLeft() const;
    // For an object that is still being made, so that it cannot grow without end. Fails if not.
    bool hasRoomFor(qint64 segments);

    enum class Added {
        Yes,
        LeftOut, // and noted
        Stopped, // by a limit
    };
    // `kind` is for a note, and `tinyPieces` the number already left out of the object. Its
    // colour is compared with that of the layer.
    Added add(ImportedLayer& layer, const QString& kind, std::vector<geom::Contour> contours,
              qint64 tinyPieces, const std::optional<doc::Colour>& colour);

    // Writes the messages. After a failure without layers.
    Imported take();

private:
    std::span<const ImportText> m_texts;
    qint64 m_mostObjects;
    qint64 m_mostSegments;
    qint64 m_objects = 0;
    qint64 m_segments = 0;
    Imported m_result;
    QHash<std::pair<QString, QString>, std::size_t> m_notes;
};

// A length for a message to people, who need no more than six digits.
QString roundedText(double value);

// "#ff0000", for a layer with all that has this colour.
QString colourName(doc::Colour colour);

} // namespace hobel::io
