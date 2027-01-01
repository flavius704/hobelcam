// SPDX-License-Identifier: EUPL-1.2
#include "io/clip_svg.h"

#include "io/hbl_read.h"
#include "io/svg_read.h"

#include <algorithm>
#include <memory>
#include <utility>

namespace hobel::io {

namespace {

using doc::Id;

doc::Pasted fromSheet(SheetSvg read) {
    doc::Pasted result;
    for (const doc::LayerPtr& layer : read.sheet.layers)
        result.layers.push_back({*layer, true});
    result.unchanged = std::move(read.unchanged);
    result.changed = std::move(read.changed);
    for (HblNote& note : read.notes)
        // The layer's own entry counts, and comments never were in the project.
        if (note.code == u"repaired_arcs" || note.code == u"unknown_kind")
            result.notes.push_back(
                {note.code, {}, qint64(note.objects.size()), std::move(note.message)});
    return result;
}

// Puts the objects of a drawing of another program into the groups that were ours.
class Assembler {
public:
    explicit Assembler(Imported drawing) : m_drawing(std::move(drawing)) {}

    doc::Pasted take() {
        for (doc::ImportedLayer& layer : m_drawing.layers) {
            doc::PastedLayer made;
            made.isNamed = !layer.name.isEmpty();
            if (layer.stored) {
                made.layer = *std::move(layer.stored);
            } else {
                made.layer.name = layer.name;
                made.layer.colour = layer.colour;
            }
            // Which another program can have changed.
            made.layer.visible = layer.visible;
            made.layer.locked = made.layer.locked || layer.locked;
            for (doc::ImportedObject& object : layer.objects)
                add(made.layer, std::move(object));
            closeTo(made.layer, 0);
            m_result.layers.push_back(std::move(made));
        }
        m_result.notes = std::move(m_drawing.notes);
        return std::move(m_result);
    }

private:
    struct Open {
        std::size_t group; // in ImportedDrawing::groups
        doc::Group content;
    };

    Id newId() { return QStringLiteral("v%1").arg(++m_last); }

    void put(doc::Layer& layer, doc::Object object) {
        auto shared = std::make_shared<const doc::Object>(std::move(object));
        (m_open.empty() ? layer.objects : m_open.back().content.children)
            .push_back(std::move(shared));
    }

    void closeTo(doc::Layer& layer, std::size_t depth) {
        while (m_open.size() > depth) {
            doc::Group content = std::move(m_open.back().content);
            m_open.pop_back();
            put(layer, {newId(), std::move(content), {}});
        }
    }

    void add(doc::Layer& layer, doc::ImportedObject object) {
        std::vector<std::size_t> groups; // the outermost first
        for (auto group = object.group; group; group = m_drawing.groups[*group])
            groups.push_back(*group);
        std::ranges::reverse(groups);
        std::size_t same = 0;
        while (same < std::min(groups.size(), m_open.size()) && groups[same] == m_open[same].group)
            ++same;
        closeTo(layer, same);
        for (; same < groups.size(); ++same)
            m_open.push_back({groups[same], {}});

        const Id id = newId();
        doc::Path path;
        if (object.live) {
            path = *object.live;
            if (object.isUnchanged)
                (*object.isUnchanged ? m_result.unchanged : m_result.changed).insert(id);
        } else {
            path.contours = std::move(object.contours);
            m_result.wasLive += object.wasLive ? 1 : 0;
        }
        put(layer, {id, std::move(path), {}});
    }

    Imported m_drawing;
    doc::Pasted m_result;
    std::vector<Open> m_open;
    qint64 m_last = 0;
};

} // namespace

ClipRead readClipSvg(QByteArrayView text) {
    // Before a declaration nothing may stand, but a person can have copied more than the SVG.
    while (!text.isEmpty() && (text.front() == ' ' || text.front() == '\t' ||
                               text.front() == '\r' || text.front() == '\n'))
        text = text.sliced(1);

    SheetSvg own = readSheetSvg(text);
    if (!own.error)
        return {std::nullopt, fromSheet(std::move(own))};
    // The other reader would only take longer to say so.
    if (own.error->code == u"limit")
        return {std::move(own.error), {}};

    SvgOptions options;
    options.isClipboard = true;
    Imported drawing = readSvg(text, options);
    const FileError damaged{
        QStringLiteral("damaged"), QStringLiteral("The SVG is damaged or not complete."), {}};
    if (drawing.error) {
        // Its first tag already may be what a chat program changed, for example the quotes.
        if (drawing.error->code == u"not_svg" && text.startsWith("<svg"))
            return {damaged, {}};
        return {std::move(drawing.error), {}};
    }
    if (std::ranges::any_of(drawing.notes, [](const doc::ImportNote& note) {
            return note.code == u"cut_short" || note.code == u"path_errors";
        }))
        return {damaged, {}};
    return {std::nullopt, Assembler(std::move(drawing)).take()};
}

} // namespace hobel::io
