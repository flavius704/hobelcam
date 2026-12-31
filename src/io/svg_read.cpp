// SPDX-License-Identifier: EUPL-1.2
#include "io/svg_read.h"

#include "geom/compare.h"
#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "io/hbl_format.h"
#include "io/hbl_read.h"
#include "io/import_builder.h"
#include "io/svg_path.h"
#include "io/svg_style.h"
#include "io/svg_tree.h"
#include "io/svg_values.h"

#include <QSet>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <utility>

namespace hobel::io {

using geom::Transform;
using geom::Vec2;

namespace {

// Of elements in each other, counting those that copies bring in. The tree itself is
// not as deep.
constexpr int kDeepest = 400;

constexpr std::array kTexts{
    ImportText{"unsupported", "1 \"%2\" element was left out, because this kind is not read.",
               "%1 \"%2\" elements were left out, because this kind is not read."},
    ImportText{"invalid",
               "1 \"%2\" element was left out, because its values are missing or impossible.",
               "%1 \"%2\" elements were left out, because their values are missing or "
               "impossible."},
    ImportText{"hidden", "1 \"%2\" element was left out, because it is hidden in the file.",
               "%1 \"%2\" elements were left out, because they are hidden in the file."},
    ImportText{"invisible",
               "1 \"%2\" element was left out, because it has neither a line nor a filling.",
               "%1 \"%2\" elements were left out, because they have neither a line nor a "
               "filling."},
    ImportText{"flattened", "1 \"%2\" element was left out, because it is scaled to nothing.",
               "%1 \"%2\" elements were left out, because they are scaled to nothing."},
    ImportText{"vanished", "1 \"%2\" element was left out, because it has no length.",
               "%1 \"%2\" elements were left out, because they have no length."},
    ImportText{"too_far", "1 \"%2\" element was left out, because it is too far away or too large.",
               "%1 \"%2\" elements were left out, because they are too far away or too large."},
    ImportText{"missing_link",
               "1 copy of the element \"%2\" was left out, because the file lacks it.",
               "%1 copies of the element \"%2\" were left out, because the file lacks it."},
    ImportText{"external_link", "1 copy of \"%2\" was left out, because that is another file.",
               "%1 copies of \"%2\" were left out, because that is another file."},
    ImportText{"recursive_link",
               "1 copy of the element \"%2\" was left out, because it contains itself or is "
               "nested too deep.",
               "%1 copies of the element \"%2\" were left out, because it contains itself or is "
               "nested too deep."},
    ImportText{"clipped", "1 \"%2\" element is clipped in the file. All of it was read.",
               "%1 \"%2\" elements are clipped in the file. All of them were read."},
    ImportText{"unpainted",
               "1 \"%2\" element has neither a line nor a filling. It was read all the same.",
               "%1 \"%2\" elements have neither a line nor a filling. They were read all the "
               "same."},
    ImportText{"dashed", "1 dashed line was read as a whole one.",
               "%1 dashed lines were read as whole ones."},
    ImportText{"markers", "1 line has arrow heads or the like, which were left out.",
               "%1 lines have arrow heads or the like, which were left out."},
    ImportText{"path_errors", "1 \"%2\" element has a mistake and was read up to there.",
               "%1 \"%2\" elements have a mistake and were read up to there."},
    ImportText{"transforms",
               "1 \"%2\" element has a transform that is not understood. It may be in the "
               "wrong place.",
               "%1 \"%2\" elements have a transform that is not understood. They may be in the "
               "wrong place."},
    ImportText{"pixels", "The size is given in pixels. They were taken as 1/96 inch, 0.2646 mm.",
               ""},
    ImportText{"deep_groups",
               "1 group is inside too many others. What it holds is in the one around it.",
               "%1 groups are inside too many others. What they hold is in the ones around them."},
    ImportText{"other_attributes",
               "1 object or layer has something of a newer HobelCAM or of another program, which "
               "was left out.",
               "%1 objects or layers have something of a newer HobelCAM or of another program, "
               "which was left out."},
    ImportText{"styles",
               "The style \"%2\" is not understood. Something may be hidden, or have another "
               "colour.",
               ""},
};

// "Cut_x0020_out" of CorelDRAW and Illustrator, which put other letters of a name that way.
QString decodedId(const QString& id) {
    QString name;
    for (qsizetype at = 0; at < id.size();) {
        if (id.sliced(at).startsWith(u"_x") && at + 3 < id.size()) {
            const qsizetype end = id.indexOf(u'_', at + 2);
            bool read = false;
            const uint code = end > at + 2 && end <= at + 8
                                  ? QStringView(id).sliced(at + 2, end - at - 2).toUInt(&read, 16)
                                  : 0;
            if (read && code >= 0x20 && code <= QChar::LastValidCodePoint) {
                const char32_t letter = code;
                name += QString::fromUcs4(&letter, 1);
                at = end + 1;
                continue;
            }
        }
        name += id[at++];
    }
    return name;
}

// A view that hides what reaches out of it, on the way to an element.
struct Window {
    Transform toSheet;
    SvgBox box; // before `toSheet`
    QString name;
    Window* outer;
    bool isNoted = false;
};

struct Viewport {
    double width = 0;
    double height = 0;
};

// What an element gets from those around it.
struct Around {
    Transform toSheet;
    SvgLook look;
    Viewport viewport;
    Window* window = nullptr;
    std::optional<std::size_t> layer;
    std::optional<std::size_t> group; // of ours
    int groups = 0;                   // around it
    bool hidden = false;
    bool copy = false; // of a "use" element
    int depth = 0;
};

class Reader {
public:
    Reader(QByteArrayView file, const SvgOptions& options)
        : m_file(file), m_options(options),
          m_builder(kTexts, options.mostObjects, options.mostSegments) {}

    Imported read();

private:
    bool work(qint64 amount = 1);
    // Each of these is false when a limit is passed.
    bool drawChildren(std::size_t node, const Around& around);
    bool draw(std::size_t node, const Around& around);
    bool drawSwitch(std::size_t node, const Around& around);
    bool drawUse(std::size_t node, const Around& around);
    bool drawInView(std::size_t node, Around around, const SvgNode* use);
    bool drawShape(std::size_t node, const Around& around);
    // As it was, if it is one of our paths and only our own transforms are around it.
    void noteOthers(const SvgNode& node, SvgElement element);
    std::shared_ptr<const doc::Path> ownPath(const SvgNode& node, const Around& around,
                                             std::optional<bool>& isUnchanged) const;
    // Of the views that do not show all of it.
    // False when a limit is passed.
    bool noteWindows(const std::vector<geom::Contour>& contours, Window* window);

    std::optional<double> length(const SvgNode& node, QStringView name, double whole) const;
    std::optional<SvgOutline> outlineOf(const SvgNode& node, const Around& around) const;

    std::optional<QString> layerNameOf(const SvgNode& node) const;
    std::size_t addLayer(const SvgNode& node, const QString& name, const Around& around,
                         bool displayed);
    QString freeName(const QString& name, std::optional<std::size_t> parent);

    void placePage();

    QByteArrayView m_file;
    SvgOptions m_options;
    ImportBuilder m_builder;
    SvgTree m_tree;
    std::optional<SvgStyles> m_styles;
    qint64 m_drawn = 0;

    bool m_namedGroups = false; // the groups in the root are layers, by their ids
    std::vector<char> m_layerHasColour;
    std::optional<std::size_t> m_noLayer;
    QSet<QString> m_names;
    QHash<QString, int> m_nextNumber;
    std::vector<std::size_t> m_open; // targets of the copies being drawn

    Around m_page;
    bool m_known = false; // its size
};

bool Reader::work(qint64 amount) {
    m_drawn += amount;
    const qint64 all = m_drawn + m_styles->work();
    return all <= m_options.mostWork ||
           m_builder.stopAt(all, m_options.mostWork,
                            QStringLiteral("steps to draw, counting those in copies"));
}

std::optional<double> Reader::length(const SvgNode& node, QStringView name, double whole) const {
    const QString* text = node.attribute(name);
    if (!text)
        return {};
    const std::optional<SvgLength> value = svgLength(*text);
    return value ? std::optional(value->of(whole)) : std::nullopt;
}

// Nothing for impossible values. An outline without subpaths draws nothing, and is meant to.
std::optional<SvgOutline> Reader::outlineOf(const SvgNode& node, const Around& around) const {
    const double width = around.viewport.width;
    const double height = around.viewport.height;
    // As far as SVG measures percentages of a radius by it.
    const double diagonal = std::hypot(width, height) / std::sqrt(2.0);
    const auto most = static_cast<std::size_t>(m_builder.segmentsLeft());

    bool wrong = false;
    const auto get = [&](QStringView name, double whole) {
        const std::optional<double> value = length(node, name, whole);
        wrong = wrong || (!value && node.attribute(name));
        return value.value_or(0);
    };
    // Those that say "auto" are missing.
    const auto radius = [&](QStringView name, double whole) {
        const std::optional<double> value = length(node, name, whole);
        return value && *value >= 0 ? value : std::nullopt;
    };
    const auto ellipse = [&](double rx, double ry) -> std::optional<SvgOutline> {
        const Vec2 centre{get(u"cx", width), get(u"cy", height)};
        if (wrong || rx < 0 || ry < 0)
            return {};
        SvgOutline result;
        if (geom::isExactly(rx, 0.0) || geom::isExactly(ry, 0.0))
            return result;
        const std::optional<geom::Contour> contour =
            geom::ellipseOutline(centre, rx, ry, around.toSheet);
        if (!contour)
            return {};
        result.subpaths.push_back({contour->segments(), true});
        return result;
    };

    if (node.name == u"path")
        return svgPath(node.value(u"d"), around.toSheet, most);
    if (node.name == u"polyline" || node.name == u"polygon")
        return svgPoints(node.value(u"points"), node.name == u"polygon", around.toSheet, most);
    if (node.name == u"line") {
        const Vec2 start{get(u"x1", width), get(u"y1", height)};
        const Vec2 end{get(u"x2", width), get(u"y2", height)};
        if (wrong)
            return {};
        return SvgOutline{
            {{{geom::Segment::line(around.toSheet(start), around.toSheet(end))}, false}}, false};
    }
    if (node.name == u"circle") {
        const double r = get(u"r", diagonal);
        return ellipse(r, r);
    }
    if (node.name == u"ellipse") {
        const std::optional<double> rx = radius(u"rx", width);
        const std::optional<double> ry = radius(u"ry", height);
        return ellipse(rx.value_or(ry.value_or(0)), ry.value_or(rx.value_or(0)));
    }
    const Vec2 corner{get(u"x", width), get(u"y", height)};
    const Vec2 size{get(u"width", width), get(u"height", height)};
    if (wrong || size.x < 0 || size.y < 0)
        return {};
    if (geom::isExactly(size.x, 0.0) || geom::isExactly(size.y, 0.0))
        return SvgOutline{};
    const std::optional<double> rx = radius(u"rx", width);
    const std::optional<double> ry = radius(u"ry", height);
    return svgRectangle(corner, size.x, size.y, std::min(rx.value_or(ry.value_or(0)), size.x / 2),
                        std::min(ry.value_or(rx.value_or(0)), size.y / 2), around.toSheet);
}

bool Reader::drawShape(std::size_t index, const Around& around) {
    const SvgNode& node = m_tree.nodes[index];
    const SvgLook& look = around.look;
    if (around.hidden || !look.visible) {
        m_builder.note("hidden", node.name);
        return true;
    }
    const bool filled = look.filled() && node.name != u"line";
    const bool painted = filled || look.stroked();
    if (look.transparent || (!painted && !m_options.takesUnpainted)) {
        m_builder.note("invisible", node.name);
        return true;
    }
    if (!around.toSheet.inverse()) { // SVG says it is not drawn then
        m_builder.note("flattened", node.name);
        return true;
    }
    const std::optional<SvgOutline> outline = outlineOf(node, around);
    if (!outline) {
        m_builder.note("invalid", node.name);
        return true;
    }
    if (outline->wrong)
        m_builder.note("path_errors", node.name);
    if (outline->subpaths.empty())
        return true;

    std::vector<geom::Contour> contours;
    qint64 tinyPieces = 0;
    std::optional<bool> isUnchanged;
    const std::shared_ptr<const doc::Path> own = ownPath(node, around, isUnchanged);
    if (own)
        contours = own->contours;
    for (const SvgSubpath& subpath : own ? std::vector<SvgSubpath>() : outline->subpaths) {
        CleanContour clean = cleanContour(subpath.segments, subpath.closed);
        if (clean.contour) {
            contours.push_back(*std::move(clean.contour));
        } else if (!clean.vanished) {
            m_builder.note("invalid", node.name);
            return true;
        }
        tinyPieces += clean.tinyPieces;
    }
    if (contours.empty()) {
        m_builder.note("vanished", node.name);
        return true;
    }

    if (!noteWindows(contours, around.window))
        return false;

    std::size_t layer = 0;
    if (around.layer) {
        layer = *around.layer;
    } else {
        if (!m_noLayer) {
            m_noLayer = m_builder.layers().size();
            m_builder.layers().emplace_back();
            m_layerHasColour.push_back(0);
        }
        layer = *m_noLayer;
    }
    SvgPaint paint = look.stroked() ? look.stroke : look.fill;
    if (paint.kind == SvgPaint::Kind::Current)
        paint = {SvgPaint::Kind::Colour, look.current};
    std::optional<doc::Colour> colour;
    if (paint.kind == SvgPaint::Kind::Colour)
        colour = paint.colour;
    const std::optional<doc::Colour> before =
        m_layerHasColour[layer] ? std::optional(m_builder.layers()[layer].colour) : std::nullopt;
    if (colour && !before)
        m_builder.layers()[layer].colour = *colour;

    switch (m_builder.add(m_builder.layers()[layer], node.name, std::move(contours), tinyPieces,
                          colour)) {
    case ImportBuilder::Added::Stopped:
        return false;
    case ImportBuilder::Added::LeftOut:
        return true;
    case ImportBuilder::Added::Yes:
        break;
    }
    if (m_options.isClipboard) {
        doc::ImportedObject& added = m_builder.layers()[layer].objects.back();
        added.group = around.group;
        if (own && !std::holds_alternative<std::monostate>(own->live)) {
            added.live = own;
            added.isUnchanged = isUnchanged;
        } else {
            added.wasLive = node.attribute(u"kind", SvgNamespace::Hobel) ||
                            node.attribute(u"params", SvgNamespace::Hobel);
        }
        noteOthers(node, SvgElement::Path);
    }
    if (colour)
        m_layerHasColour[layer] = 1;
    if (!painted)
        m_builder.note("unpainted", node.name);
    if (look.stroked() && look.dashed)
        m_builder.note("dashed");
    const bool canHaveMarkers = node.name == u"path" || node.name == u"line" ||
                                node.name == u"polyline" || node.name == u"polygon";
    if (look.markers && canHaveMarkers)
        m_builder.note("markers");
    return true;
}

bool Reader::drawChildren(std::size_t node, const Around& around) {
    for (std::size_t child = m_tree.nodes[node].firstChild; child != SvgNode::kNone;
         child = m_tree.nodes[child].nextSibling)
        if (!draw(child, around))
            return false;
    return true;
}

// Draws the first child meant for a program that only knows SVG.
bool Reader::drawSwitch(std::size_t node, const Around& around) {
    std::optional<std::size_t> other; // in a language of its own
    for (std::size_t child = m_tree.nodes[node].firstChild; child != SvgNode::kNone;
         child = m_tree.nodes[child].nextSibling) {
        if (!work())
            return false;
        const SvgNode& one = m_tree.nodes[child];
        if (one.space != SvgNamespace::Svg || one.attribute(u"requiredExtensions"))
            continue;
        if (!one.attribute(u"systemLanguage"))
            return draw(child, around);
        if (!other)
            other = child;
    }
    return !other || draw(*other, around);
}

// A nested "svg" or a "symbol", with the size of the "use" element that brought it in, if any.
bool Reader::drawInView(std::size_t index, Around around, const SvgNode* use) {
    const SvgNode& node = m_tree.nodes[index];
    const Viewport outer = around.viewport;
    SvgBox view{0, 0, outer.width, outer.height};
    if (node.is(u"svg")) {
        view.x = length(node, u"x", outer.width).value_or(0);
        view.y = length(node, u"y", outer.height).value_or(0);
        view.width = length(node, u"width", outer.width).value_or(outer.width);
        view.height = length(node, u"height", outer.height).value_or(outer.height);
    }
    if (use) {
        view.width = length(*use, u"width", outer.width).value_or(view.width);
        view.height = length(*use, u"height", outer.height).value_or(view.height);
    }
    Transform inside = Transform::translation({view.x, view.y});
    around.viewport = {view.width, view.height};
    if (const std::optional<SvgBox> box = svgViewBox(node.value(u"viewBox"))) {
        if (!(view.width > 0) || !(view.height > 0)) { // SVG says it is not drawn then
            m_builder.note("hidden", node.name);
            return true;
        }
        inside = svgFit(*box, view, node.value(u"preserveAspectRatio"));
        around.viewport = {box->width, box->height};
    }
    Window window{around.toSheet, view, node.name, around.window};
    if (!around.look.overflows && view.width > 0 && view.height > 0)
        around.window = &window;
    around.toSheet = compose(around.toSheet, inside);
    return drawChildren(index, around);
}

bool Reader::noteWindows(const std::vector<geom::Contour>& contours, Window* window) {
    std::vector<geom::Bounds> boxes;
    if (window)
        for (const geom::Contour& contour : contours)
            boxes.push_back(contour.bounds());
    for (; window; window = window->outer) {
        const std::optional<Transform> back = window->toSheet.inverse();
        if (window->isNoted || !back)
            continue;
        geom::Bounds shown;
        shown.include(geom::Vec2{window->box.x, window->box.y});
        shown.include(
            geom::Vec2{window->box.x + window->box.width, window->box.y + window->box.height});
        // In the units of the view, so that a turned one is right too.
        const double margin =
            geom::tol::kJoinGap / std::sqrt(std::abs(window->toSheet.determinant()));
        const auto shows = [&](const geom::Bounds& all) {
            return geom::isInside(all, shown, margin);
        };
        for (std::size_t i = 0; i < contours.size(); ++i) {
            // Nearly always enough, and it takes no time.
            const geom::Bounds& box = boxes[i];
            geom::Bounds around;
            for (const geom::Vec2 corner :
                 {box.min, geom::Vec2{box.max.x, box.min.y}, box.max, {box.min.x, box.max.y}})
                around.include((*back)(corner));
            if (shows(around))
                continue;
            if (!work(static_cast<qint64>(contours[i].segments().size())))
                return false;
            if (!shows(contours[i].transformed(*back).bounds())) {
                window->isNoted = true;
                m_builder.note("clipped", window->name);
                break;
            }
        }
    }
    return true;
}

bool Reader::drawUse(std::size_t index, const Around& around) {
    const SvgNode& node = m_tree.nodes[index];
    const QString* address = node.attribute(u"href");
    if (!address)
        address = node.attribute(u"href", SvgNamespace::XLink);
    const QString link = address ? address->trimmed() : QString();
    if (!link.startsWith(u'#')) {
        if (link.isEmpty())
            m_builder.note("invalid", node.name);
        else
            m_builder.note("external_link", link);
        return true;
    }
    const QString id = link.sliced(1);
    const auto found = m_tree.byId.constFind(id);
    if (found == m_tree.byId.cend()) {
        m_builder.note("missing_link", id);
        return true;
    }
    const std::size_t target = *found;
    bool inItself =
        around.depth >= kDeepest || std::find(m_open.begin(), m_open.end(), target) != m_open.end();
    for (std::size_t up = index; up != SvgNode::kNone; up = m_tree.nodes[up].parent)
        inItself = inItself || up == target;
    if (inItself) {
        m_builder.note("recursive_link", id);
        return true;
    }

    Around inside = around;
    inside.copy = true;
    inside.toSheet =
        compose(around.toSheet,
                Transform::translation({length(node, u"x", around.viewport.width).value_or(0),
                                        length(node, u"y", around.viewport.height).value_or(0)}));
    m_open.push_back(target);
    bool done = false;
    if (const SvgNode& to = m_tree.nodes[target]; to.is(u"symbol") || to.is(u"svg")) {
        if (!work())
            return false;
        inside.look = m_styles->look(target, around.look);
        inside.toSheet = compose(inside.toSheet, inside.look.transform);
        inside.hidden = inside.hidden || !inside.look.displayed;
        ++inside.depth;
        done = drawInView(target, inside, &node);
    } else {
        done = draw(target, inside);
    }
    m_open.pop_back();
    return done;
}

bool Reader::draw(std::size_t index, const Around& around) {
    // Also for what draws nothing, as a copy can hold a great many of these.
    if (!work())
        return false;
    const SvgNode& node = m_tree.nodes[index];
    if (node.space != SvgNamespace::Svg)
        return true; // of a program, for itself
    // Nothing in these is drawn where it stands.
    static const QSet<QString> kSilent{
        QStringLiteral("defs"),
        QStringLiteral("symbol"),
        QStringLiteral("clipPath"),
        QStringLiteral("mask"),
        QStringLiteral("marker"),
        QStringLiteral("pattern"),
        QStringLiteral("linearGradient"),
        QStringLiteral("radialGradient"),
        QStringLiteral("meshgradient"),
        QStringLiteral("hatch"),
        QStringLiteral("solidcolor"),
        QStringLiteral("filter"),
        QStringLiteral("style"),
        QStringLiteral("script"),
        QStringLiteral("metadata"),
        QStringLiteral("title"),
        QStringLiteral("desc"),
        QStringLiteral("view"),
        QStringLiteral("cursor"),
        QStringLiteral("font"),
        QStringLiteral("font-face"),
        QStringLiteral("color-profile"),
        QStringLiteral("animate"),
        QStringLiteral("animateTransform"),
        QStringLiteral("animateMotion"),
        QStringLiteral("animateColor"),
        QStringLiteral("set"),
    };
    static const QSet<QString> kShapes{
        QStringLiteral("path"),    QStringLiteral("rect"), QStringLiteral("circle"),
        QStringLiteral("ellipse"), QStringLiteral("line"), QStringLiteral("polyline"),
        QStringLiteral("polygon"),
    };
    if (kSilent.contains(node.name))
        return true;

    Around inside = around;
    ++inside.depth;
    inside.look = m_styles->look(index, around.look);
    inside.toSheet = compose(around.toSheet, inside.look.transform);
    if (inside.look.transformWrong)
        m_builder.note("transforms", node.name);

    const bool isGroup = node.name == u"g" || node.name == u"a";
    if (node.name == u"g" && !around.copy && !around.hidden) {
        if (const std::optional<QString> name = layerNameOf(node)) {
            inside.layer = addLayer(node, *name, around, inside.look.displayed);
            inside.look.displayed = true;
            inside.group.reset();
            inside.groups = 0;
        } else if (m_options.isClipboard && node.attribute(u"group", SvgNamespace::Hobel)) {
            noteOthers(node, SvgElement::Group);
            if (inside.groups < doc::kDeepestGroup) {
                inside.group = m_builder.groups().size();
                ++inside.groups;
                m_builder.groups().push_back(around.group);
            } else {
                m_builder.note("deep_groups");
            }
        }
    }
    inside.hidden = around.hidden || !inside.look.displayed;
    if (inside.look.clipped && !inside.hidden)
        m_builder.note("clipped", node.name);

    if (isGroup)
        return drawChildren(index, inside);
    if (kShapes.contains(node.name))
        return drawShape(index, inside);
    if (node.name == u"use")
        return drawUse(index, inside);
    if (node.name == u"svg")
        return drawInView(index, inside, nullptr);
    if (node.name == u"switch")
        return drawSwitch(index, inside);
    m_builder.note(inside.hidden || !inside.look.visible ? "hidden" : "unsupported", node.name);
    return true;
}

// Nothing if the group is no layer.
std::optional<QString> Reader::layerNameOf(const SvgNode& node) const {
    if (node.value(u"groupmode", SvgNamespace::Inkscape) == u"layer") {
        const QString label = node.value(u"label", SvgNamespace::Inkscape);
        return label.trimmed().isEmpty() ? node.id : label;
    }
    const auto named = [&] {
        QString name = node.value(u"data-name");
        if (name.isEmpty())
            name = node.value(u"id", SvgNamespace::Serif);
        return name.isEmpty() ? decodedId(node.id) : name;
    };
    if (node.value(u"layer", SvgNamespace::Illustrator) == u"yes")
        return named();
    if (node.firstChild != SvgNode::kNone) {
        const SvgNode& first = m_tree.nodes[node.firstChild];
        if (first.is(u"metadata") && first.id.startsWith(u"CorelCorpID"))
            return named();
    }
    if (m_namedGroups && node.parent == 0)
        if (const QString name = named(); !name.isEmpty())
            return name;
    return {};
}

// Of the layer around one, to be put before its name.
constexpr qsizetype kLongestBefore = 255;

QString Reader::freeName(const QString& name, std::optional<std::size_t> parent) {
    QString wanted = name.simplified();
    if (wanted.isEmpty())
        wanted = QStringLiteral("Layer");
    // Objects from the clipboard look for the layer of this name, so it stays as it is.
    if (m_options.isClipboard)
        return wanted;
    // A long name before each of many layers would fill the memory.
    if (m_names.contains(wanted) && parent)
        if (const QString& outer = m_builder.layers()[*parent].name; outer.size() <= kLongestBefore)
            wanted = outer + u'/' + wanted;
    QString free = wanted;
    // Starting again at 2 each time would take long for a thousand layers of one name.
    while (m_names.contains(free)) {
        int& number = m_nextNumber[wanted];
        number = std::max(number, 1) + 1;
        free = wanted + u' ' + QString::number(number);
    }
    m_names.insert(free);
    return free;
}

std::size_t Reader::addLayer(const SvgNode& node, const QString& name, const Around& around,
                             bool displayed) {
    ImportedLayer layer;
    layer.name = freeName(name, around.layer);
    layer.visible = displayed;
    layer.locked = node.value(u"insensitive", SvgNamespace::Sodipodi) == u"true";
    if (const QString* entry = node.attribute(u"layer", SvgNamespace::Hobel);
        entry && m_options.isClipboard) {
        layer.stored = readLayerEntry(entry->toUtf8());
        // Another program can have changed the name that it shows.
        const QString* label = node.attribute(u"label", SvgNamespace::Inkscape);
        if (layer.stored && label && *label != layerLabel(layer.stored->name))
            layer.stored->name = layer.name;
        noteOthers(node, SvgElement::Layer);
    }
    std::vector<ImportedLayer>& layers = m_builder.layers();
    if (around.layer) {
        layer.visible = layer.visible && layers[*around.layer].visible;
        layer.locked = layer.locked || layers[*around.layer].locked;
    }
    layers.push_back(std::move(layer));
    m_layerHasColour.push_back(0);
    return layers.size() - 1;
}

// What a project keeps of our own elements without knowing it, but an import does not.
void Reader::noteOthers(const SvgNode& node, SvgElement element) {
    const auto isOurs = [](const SvgAttribute& each) { return each.space == SvgNamespace::Hobel; };
    const auto isNew = [&](const SvgAttribute& each) {
        const QString uri = QLatin1String(kHobelNamespace);
        return isOurs(each) && !isKnownAttribute(element, uri, each.name) &&
               !isClipAttribute(element, uri, each.name);
    };
    if (std::ranges::any_of(node.attributes, isNew) ||
        (node.hasOthers && std::ranges::any_of(node.attributes, isOurs)))
        m_builder.note("other_attributes");
}

std::shared_ptr<const doc::Path> Reader::ownPath(const SvgNode& node, const Around& around,
                                                 std::optional<bool>& isUnchanged) const {
    const auto own = [&](QStringView name) -> std::optional<QByteArray> {
        const QString* value = node.attribute(name, SvgNamespace::Hobel);
        return value ? std::optional(value->toUtf8()) : std::nullopt;
    };
    const Transform& t = around.toSheet;
    if (!m_options.isClipboard || around.copy || node.name != u"path" ||
        (!node.attribute(u"bulges", SvgNamespace::Hobel) &&
         !node.attribute(u"kind", SvgNamespace::Hobel)) ||
        !geom::isSame(Vec2{t.a, t.b}, {1, 0}, geom::tol::kSameWay) ||
        !geom::isSame(Vec2{t.c, t.d}, {0, 1}, geom::tol::kSameWay) ||
        !geom::isSame({t.e, t.f}, Vec2{}))
        return {};
    PathRead read = readPath(
        {node.value(u"d").toUtf8(), own(u"bulges"), own(u"kind"), own(u"params"), own(u"check")});
    if (read.error)
        return {};
    isUnchanged = read.isUnchanged;
    return std::make_shared<const doc::Path>(std::move(read.path));
}

// Where the page of the file comes to on the sheet, and how large it is.
void Reader::placePage() {
    const SvgNode& root = m_tree.nodes.front();
    const std::optional<SvgBox> box = svgViewBox(root.value(u"viewBox"));
    const auto size = [&](QStringView name) -> std::optional<SvgLength> {
        const std::optional<SvgLength> value = svgLength(root.value(name));
        if (!value || !(value->value > 0) || value->unit == SvgLength::Unit::Percent)
            return {};
        return value;
    };
    const std::optional<SvgLength> width = size(u"width");
    const std::optional<SvgLength> height = size(u"height");
    const auto isPhysical = [](const std::optional<SvgLength>& length) {
        return length && length->unit == SvgLength::Unit::Physical;
    };

    // Inkscape had 90 pixels in an inch up to 0.91, and has 96 since.
    double pixel = kSvgPixel;
    SvgScanner version(root.value(u"version", SvgNamespace::Inkscape));
    if (const std::optional<double> number = version.number(); number && *number < 0.92)
        pixel = 25.4 / 90;

    std::optional<double> said; // millimetres for a user unit
    Transform fit;              // from user units to millimetres of the page, still y down
    double tall = 0;            // the page, in millimetres
    if (isPhysical(width) || isPhysical(height)) {
        if (box) {
            // One of them alone goes by the shape of the box.
            const double across =
                isPhysical(width) ? width->value : height->value / box->height * box->width;
            tall = isPhysical(height) ? height->value : width->value / box->width * box->height;
            fit = svgFit(*box, {0, 0, across, tall}, root.value(u"preserveAspectRatio"));
            said = std::min(fit.a, fit.d);
        } else {
            said = pixel;
            fit = Transform::scaling(pixel, pixel);
            if (height)
                tall = isPhysical(height) ? height->value : height->value * pixel;
        }
    }
    std::optional<double> given = m_options.millimetresPerUnit;
    if (m_options.isClipboard && !given && !said) {
        given = pixel;
        // One with a box can be drawn at another size. A percentage says nothing here.
        if (box && (width || height))
            given = pixel * (width ? width->value / box->width : height->value / box->height);
        // Inkscape means it so, and copies nothing else.
        if (!m_tree.namespaces.contains(QLatin1String(kInkscapeNamespace)))
            m_builder.note("pixels");
    }
    m_known = said || given;
    if (given || !said) {
        const double unit = given.value_or(1);
        if (said && std::abs(*said / unit - 1) > 1e-6)
            m_builder.note("other_units", roundedText(*said) + QStringLiteral(" mm"));
        const SvgBox page = box.value_or(SvgBox{0, 0, 0,
                                                !height              ? 0
                                                : isPhysical(height) ? height->value / pixel
                                                                     : height->value});
        tall = page.height * unit;
        fit = {unit, 0, 0, unit, -page.x * unit, -page.y * unit};
    }
    m_page.toSheet = compose(Transform{1, 0, 0, -1, 0, tall}, fit);
    if (box)
        m_page.viewport = {box->width, box->height};
    else
        m_page.viewport = {width ? width->of(0) : 0, height ? height->of(0) : 0};
}

Imported Reader::read() {
    if (m_file.size() > m_options.mostBytes) {
        m_builder.stopAt(m_file.size(), m_options.mostBytes, QStringLiteral("bytes"));
        return m_builder.take();
    }
    if (m_file.startsWith("\x1f\x8b")) {
        m_builder.fail("unsupported",
                       QStringLiteral("This file is compressed. Save it as a plain SVG file."));
        return m_builder.take();
    }
    m_tree = readSvgTree(m_file, m_options.mostNodes);
    if (m_tree.error) {
        Imported result;
        result.error = std::move(m_tree.error);
        return result;
    }
    m_styles.emplace(m_tree);
    for (const QString& what : m_styles->unread())
        m_builder.note("styles", what);

    // These programs give the groups of layers no mark, but every layer has its name as the
    // id. Others number all groups, and those would become layers by the thousand.
    m_namedGroups = m_tree.comments.contains(u"Adobe Illustrator") ||
                    m_tree.namespaces.contains(QStringLiteral("http://www.serif.com/"));
    for (std::size_t child = m_tree.nodes.front().firstChild; child != SvgNode::kNone;
         child = m_tree.nodes[child].nextSibling)
        m_namedGroups = m_namedGroups || (m_tree.nodes[child].is(u"g") &&
                                          m_tree.nodes[child].attribute(u"data-name"));

    placePage();
    m_page.look = m_styles->look(0, SvgLook{});
    m_page.toSheet = compose(m_page.toSheet, m_page.look.transform);
    m_page.hidden = !m_page.look.displayed;
    if (m_page.look.transformWrong)
        m_builder.note("transforms", m_tree.nodes.front().name);
    drawChildren(0, m_page);

    if (m_tree.cutShort)
        m_builder.note("cut_short");
    if (!m_builder.failed() && !m_known && m_builder.objects() > 0) {
        const geom::Bounds& bounds = m_builder.bounds();
        m_builder.fail("unknown_units",
                       QStringLiteral("The file does not say how large it is. The drawing is %1 "
                                      "by %2 of its units large.")
                           .arg(roundedText(bounds.width()), roundedText(bounds.height())));
    }
    return m_builder.take();
}

} // namespace

Imported readSvg(QByteArrayView file, const SvgOptions& options) {
    return Reader(file, options).read();
}

} // namespace hobel::io
