// SPDX-License-Identifier: EUPL-1.2
#include "io/layer_sorter.h"

namespace hobel::io {

using geom::Vec2;

namespace {

// What a layer gets of a name of the file, when there is one for each colour. The name can be as
// long as the file, and then so would each of thousands be.
QString shortened(const QString& name) {
    constexpr qsizetype kMostLetters = 200;
    if (name.size() <= kMostLetters)
        return name;
    const bool isInPair = name[kMostLetters - 1].isHighSurrogate();
    return name.left(kMostLetters - (isInPair ? 1 : 0)) + QChar(0x2026);
}

} // namespace

LayerSorter::LayerSorter(ImportBuilder& builder, bool byColour, bool fromPostScript)
    : m_builder(builder), m_byColour(byColour), m_fromPostScript(fromPostScript) {
    if (byColour)
        return;
    builder.layers().emplace_back();
    m_hasColour.push_back(0);
}

void LayerSorter::addLayer(const pdf::Group& layer) {
    m_fileLayers.push_back(layer);
    if (m_byColour)
        return;
    ImportedLayer& made = m_builder.layers().emplace_back();
    made.name = layer.name;
    made.visible = layer.visible;
    made.locked = layer.locked;
    m_hasColour.push_back(0);
}

std::size_t LayerSorter::layerFor(const pdf::PaintedPath& path, const pdf::Paint& paint) {
    if (!m_byColour)
        return path.group ? *path.group + 1 : 0;
    QString name = paint.spot.isEmpty() ? colourName(paint.colour) : shortened(paint.spot);
    if (paint.isPattern)
        name = QStringLiteral("pattern");
    if (!path.stroke)
        name += QStringLiteral(" filled");
    const std::pair key(path.group ? qint64(*path.group) : qint64(-1), name);
    if (const auto known = m_byName.constFind(key); known != m_byName.cend())
        return *known;
    ImportedLayer& layer = m_builder.layers().emplace_back();
    layer.name = name;
    if (path.group) {
        const pdf::Group& group = m_fileLayers[*path.group];
        if (!group.name.isEmpty())
            layer.name = shortened(group.name) + QLatin1Char(' ') + name;
        layer.visible = group.visible;
        layer.locked = group.locked;
    }
    m_hasColour.push_back(0);
    m_byName.insert(key, m_builder.layers().size() - 1);
    return m_builder.layers().size() - 1;
}

bool LayerSorter::add(pdf::PaintedPath&& path) {
    const QString kind = QStringLiteral("path");
    std::vector<geom::Contour> contours;
    qint64 tinyPieces = 0;
    bool isInvalid = false;
    for (pdf::Subpath& subpath : path.subpaths) {
        if (m_fromPostScript && !subpath.closed && !subpath.segments.empty()) {
            const Vec2 start = subpath.segments.front().start();
            const Vec2 end = subpath.segments.back().end();
            const bool losesItsSide = !path.stroke && !path.isExact;
            if (start != end && losesItsSide)
                subpath.segments.push_back(geom::Segment::line(end, start));
            subpath.closed = start == end || losesItsSide;
        }
        CleanContour clean = cleanContour(subpath.segments, subpath.closed);
        tinyPieces += clean.tinyPieces;
        isInvalid = isInvalid || (!clean.contour && !clean.vanished);
        if (clean.contour)
            contours.push_back(std::move(*clean.contour));
    }
    if (isInvalid || contours.empty()) {
        m_builder.note(isInvalid ? "invalid" : "vanished", kind);
        return true;
    }
    const pdf::Paint& paint = path.stroke ? *path.stroke : *path.fill;
    const std::size_t which = layerFor(path, paint);
    ImportedLayer& layer = m_builder.layers()[which];
    const std::optional<doc::Colour> colour =
        paint.isPattern ? std::nullopt : std::optional(paint.colour);
    const bool isFirst = colour && !m_hasColour[which];
    const doc::Colour before = layer.colour;
    if (isFirst)
        layer.colour = *colour;
    switch (m_builder.add(layer, kind, std::move(contours), tinyPieces, colour)) {
    case ImportBuilder::Added::Stopped:
        return false;
    case ImportBuilder::Added::LeftOut:
        layer.colour = before;
        return true;
    case ImportBuilder::Added::Yes:
        break;
    }
    if (isFirst)
        m_hasColour[which] = 1;
    m_hasUsedLayers = m_hasUsedLayers || path.group;
    if (path.isClipped)
        m_builder.note("clipped");
    if (path.isDashed)
        m_builder.note("dashed");
    if ((path.stroke && path.stroke->isPattern) || (path.fill && path.fill->isPattern))
        m_builder.note("patterns");
    return true;
}

} // namespace hobel::io
