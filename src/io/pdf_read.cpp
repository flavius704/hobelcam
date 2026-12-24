// SPDX-License-Identifier: EUPL-1.2
#include "io/pdf_read.h"

#include "io/pdf_content.h"
#include "io/pdf_file.h"
#include "io/pdf_groups.h"

#include <QHash>
#include <QSet>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace hobel::io {
namespace {

using geom::Transform;
using geom::Vec2;

constexpr double kPoint = 25.4 / 72.0; // mm

constexpr std::array kTexts{
    ImportText{"unsupported",
               "1 piece of the kind \"%2\" was left out, because this kind is not read.",
               "%1 pieces of the kind \"%2\" were left out, because this kind is not read."},
    ImportText{"invisible", "1 %2 was left out, because it has neither a line nor a filling.",
               "%1 %2s were left out, because they have neither a line nor a filling."},
    ImportText{"invalid", "1 %2 was left out, because its values are impossible.",
               "%1 %2s were left out, because their values are impossible."},
    ImportText{"vanished", "1 %2 was left out, because it has no length.",
               "%1 %2s were left out, because they have no length."},
    ImportText{"too_far", "1 %2 was left out, because it is too far away or too large.",
               "%1 %2s were left out, because they are too far away or too large."},
    ImportText{"missing_form", "The page uses \"%2\", which is not in the file.",
               "The page uses \"%2\" %1 times, but it is not in the file."},
    ImportText{"recursive_form", "\"%2\" was left out where it is part of itself.",
               "\"%2\" was left out %1 times where it is part of itself."},
    ImportText{"clipped", "1 path shows perhaps only in part in the file. All of it was read.",
               "%1 paths show perhaps only in part in the file. All of them was read."},
    ImportText{"dashed", "1 dashed line was read as a whole one.",
               "%1 dashed lines were read as whole ones."},
    ImportText{"patterns", "1 path is painted with a pattern, which was left out.",
               "%1 paths are painted with patterns, which were left out."},
    ImportText{"layer_rules",
               "1 part of the page shows depending on several layers. It is on the first of them.",
               "%1 parts of the page show depending on several layers. They are on the first of "
               "them."},
    ImportText{"instructions", "1 instruction of the page is not understood and has no effect.",
               "%1 instructions of the page are not understood and have no effect."},
    ImportText{"damaged_parts", "1 part of the page is damaged. What could be read of it is there.",
               "%1 parts of the page are damaged. What could be read of them is there."},
    ImportText{"repaired",
               "The file is damaged. Its contents were searched for, and some may be missing.", ""},
    ImportText{"no_page_size",
               "The file does not say how large the page is. Its lower left corner may be wrong.",
               ""},
    ImportText{"paper_size",
               "The page has the size of %2 paper, so the drawing is perhaps not at full size.",
               ""},
};

struct Paper {
    const char* name;
    int width, height; // in whole mm, as programs round the size to whole points
};
constexpr std::array kPapers{
    Paper{"A5", 148, 210},     Paper{"A4", 210, 297},    Paper{"A3", 297, 420},
    Paper{"A2", 420, 594},     Paper{"A1", 594, 841},    Paper{"A0", 841, 1189},
    Paper{"Letter", 216, 279}, Paper{"Legal", 216, 356}, Paper{"Tabloid", 279, 432}};

std::optional<geom::Bounds> boxFrom(pdf::File& file, const pdf::Value& value) {
    const pdf::Array* const all = value.array();
    if (!all || all->size() < 4)
        return {};
    std::array<double, 4> v{};
    for (std::size_t i = 0; i < v.size(); ++i) {
        const auto number = file.resolved((*all)[i]).number();
        if (!number)
            return {};
        v[i] = *number;
    }
    // Any two opposite corners are allowed.
    geom::Bounds box;
    box.include(Vec2{v[0], v[1]});
    box.include(Vec2{v[2], v[3]});
    return box.width() > 0.0 && box.height() > 0.0 ? std::optional(box) : std::nullopt;
}

struct Sheet {
    Transform toSheet;
    geom::Bounds box;
    bool isSizeKnown = false;
};

// What a viewer shows of the page, turned as it says.
Sheet sheetOf(pdf::File& file, const pdf::Page& page, double scale, Vec2 origin) {
    const auto media = boxFrom(file, page.mediaBox);
    const auto crop = boxFrom(file, page.cropBox);
    geom::Bounds box = media.value_or(crop.value_or(geom::Bounds{{0.0, 0.0}, {612.0, 792.0}}));
    if (media && crop) {
        const geom::Bounds both{
            {std::max(media->min.x, crop->min.x), std::max(media->min.y, crop->min.y)},
            {std::min(media->max.x, crop->max.x), std::min(media->max.y, crop->max.y)}};
        if (both.width() > 0.0 && both.height() > 0.0)
            box = both;
    }
    const double w = box.width();
    const double h = box.height();
    const qint64 quarters = file.resolved(page.rotate).integer().value_or(0) / 90;
    Transform turn; // clockwise, with the corner back at 0, 0
    switch (((quarters % 4) + 4) % 4) {
    case 1:
        turn = {0, -1, 1, 0, 0, w};
        break;
    case 2:
        turn = {-1, 0, 0, -1, w, h};
        break;
    case 3:
        turn = {0, 1, -1, 0, h, 0};
        break;
    default:
        break;
    }
    const Transform toCorner = Transform::translation({-box.min.x, -box.min.y});
    Sheet result;
    result.toSheet = compose(Transform::scaling(scale, scale),
                             compose(Transform::translation(-origin), compose(turn, toCorner)));
    result.box.include(result.toSheet(box.min));
    result.box.include(result.toSheet(box.max));
    result.isSizeKnown = media || crop;
    return result;
}

const char* paperOf(const geom::Bounds& box) {
    const auto rounded = [](double x) { return x < 1e4 ? std::lround(x) : 0; };
    const long low = std::min(rounded(box.width()), rounded(box.height()));
    const long high = std::max(rounded(box.width()), rounded(box.height()));
    for (const Paper& paper : kPapers)
        if (paper.width == low && paper.height == high)
            return paper.name;
    return nullptr;
}

QString hexText(doc::Colour colour) {
    return QStringLiteral("#%1%2%3")
        .arg(colour.red, 2, 16, QLatin1Char('0'))
        .arg(colour.green, 2, 16, QLatin1Char('0'))
        .arg(colour.blue, 2, 16, QLatin1Char('0'));
}

// Puts what a page paints on layers.
class Sorter {
public:
    Sorter(const pdf::Groups& groups, ImportBuilder& builder, bool byColour, bool closesFilled)
        : m_groups(groups), m_builder(builder), m_byColour(byColour), m_closesFilled(closesFilled) {
        if (byColour)
            return;
        builder.layers().emplace_back();
        for (const pdf::Group& group : groups.all()) {
            ImportedLayer& layer = builder.layers().emplace_back();
            layer.name = group.name;
            layer.visible = group.visible;
            layer.locked = group.locked;
        }
        m_hasColour.resize(builder.layers().size());
    }

    bool add(pdf::PaintedPath&& path);
    bool hasUsedGroups() const { return m_hasUsedGroups; }

private:
    std::size_t layerFor(const pdf::PaintedPath& path, const pdf::Paint& paint);

    const pdf::Groups& m_groups;
    ImportBuilder& m_builder;
    bool m_byColour;
    bool m_closesFilled;
    bool m_hasUsedGroups = false;
    std::vector<char> m_hasColour;
    QHash<std::pair<qint64, QString>, std::size_t> m_byName;
};

std::size_t Sorter::layerFor(const pdf::PaintedPath& path, const pdf::Paint& paint) {
    if (!m_byColour)
        return path.group ? *path.group + 1 : 0;
    QString name = paint.spot.isEmpty() ? hexText(paint.colour) : paint.spot;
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
        const pdf::Group& group = m_groups.all()[*path.group];
        if (!group.name.isEmpty())
            layer.name = group.name + QLatin1Char(' ') + name;
        layer.visible = group.visible;
        layer.locked = group.locked;
    }
    m_hasColour.push_back(0);
    m_byName.insert(key, m_builder.layers().size() - 1);
    return m_builder.layers().size() - 1;
}

bool Sorter::add(pdf::PaintedPath&& path) {
    const QString kind = QStringLiteral("path");
    std::vector<geom::Contour> contours;
    qint64 tinyPieces = 0;
    bool isInvalid = false;
    for (pdf::Subpath& subpath : path.subpaths) {
        if (m_closesFilled && !path.stroke && !subpath.closed && !subpath.segments.empty()) {
            const Vec2 start = subpath.segments.front().start();
            const Vec2 end = subpath.segments.back().end();
            if (start != end)
                subpath.segments.push_back(geom::Segment::line(end, start));
            subpath.closed = true;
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
    m_hasUsedGroups = m_hasUsedGroups || path.group;
    if (path.isClipped)
        m_builder.note("clipped");
    if (path.isDashed)
        m_builder.note("dashed");
    if ((path.stroke && path.stroke->isPattern) || (path.fill && path.fill->isPattern))
        m_builder.note("patterns");
    return true;
}

// Notes, stamps and fields of forms, which lie on the page and are no part of it.
void noteAnnotations(pdf::File& file, const pdf::Page& page, ImportBuilder& builder) {
    const pdf::Value list = file.resolved(*page.dictionary, "Annots");
    const pdf::Array* const all = list.array();
    if (!all)
        return;
    for (const pdf::Value& each : *all) {
        const pdf::Value annotation = file.resolved(each);
        if (!annotation.dictionary())
            continue;
        const pdf::Value looks = file.resolved(*annotation.dictionary(), "AP");
        const qint64 flags = file.resolved(*annotation.dictionary(), "F").integer().value_or(0);
        constexpr qint64 kHidden = 2;
        constexpr qint64 kNotOnScreen = 32;
        if (looks.dictionary() && !pdf::entry(*looks.dictionary(), "N").isNull() &&
            (flags & (kHidden | kNotOnScreen)) == 0 &&
            file.resolved(*annotation.dictionary(), "Subtype").name() != "Popup")
            builder.note("unsupported", QStringLiteral("annotation"));
    }
}

// The layers this page names, as the others belong to other pages.
QSet<std::size_t> groupsOf(pdf::File& file, const pdf::Page& page, const pdf::Groups& groups) {
    QSet<std::size_t> result;
    const pdf::Value resources = file.resolved(page.resources);
    const pdf::Value named = resources.dictionary()
                                 ? file.resolved(*resources.dictionary(), "Properties")
                                 : pdf::Value{};
    if (named.dictionary())
        for (const auto& [name, value] : *named.dictionary())
            if (const auto it = groups.of(file, value))
                result.insert(it->group);
    return result;
}

Imported readPage(pdf::File& file, const PdfOptions& options, bool byColour, bool& hasGroups) {
    ImportBuilder builder(kTexts, options.mostObjects, options.mostSegments);
    const pdf::Page& page = file.pages()[static_cast<std::size_t>(options.page - 1)];
    const pdf::Groups groups(file);

    double unit = file.resolved(*page.dictionary, "UserUnit").number().value_or(1.0);
    if (!(unit > 0.0 && std::isfinite(unit)))
        unit = 1.0;
    const double own = unit * kPoint;
    const Sheet sheet = sheetOf(file, page, options.millimetresPerUnit.value_or(own),
                                options.origin.value_or(Vec2{}));
    if (!sheet.isSizeKnown)
        builder.note("no_page_size");
    if (options.millimetresPerUnit) {
        if (*options.millimetresPerUnit != own)
            builder.note("other_units", unit == 1.0 ? QStringLiteral("points (1/72 in)")
                                                    : roundedText(own) + QStringLiteral(" mm"));
    } else if (const char* const paper =
                   sheet.isSizeKnown && !options.origin ? paperOf(sheet.box) : nullptr) {
        builder.note("paper_size", QString::fromLatin1(paper));
    }

    Sorter sorter(groups, builder, byColour, options.closesFilled);
    const bool isDone =
        pdf::drawPage(file, page, groups, {sheet.toSheet, sheet.box, options.mostWork}, builder,
                      [&](pdf::PaintedPath&& path) { return sorter.add(std::move(path)); });
    if (isDone)
        noteAnnotations(file, page, builder);
    if (file.isRepaired())
        builder.note("repaired");
    if (file.isTooLarge() && !builder.failed())
        builder.fail(
            "limit",
            QStringLiteral("The file unpacks to more than %1 bytes.").arg(options.mostWork));
    hasGroups = sorter.hasUsedGroups();
    Imported result = builder.take();
    if (byColour || result.error)
        return result;

    const QSet<std::size_t> named =
        file.pages().size() > 1 ? groupsOf(file, page, groups) : QSet<std::size_t>();
    std::vector<ImportedLayer> layers;
    for (std::size_t i = 0; i < result.layers.size(); ++i) {
        ImportedLayer& layer = result.layers[i];
        const bool isKept = i > 0 && (file.pages().size() == 1 || named.contains(i - 1));
        if (isKept || !layer.objects.empty())
            layers.push_back(std::move(layer));
    }
    result.layers = std::move(layers);
    return result;
}

ImportedPdf failure(const char* code, const QString& message, qint64 pages = 0) {
    ImportedPdf result;
    result.error = FileError{QString::fromLatin1(code), message, {}};
    result.pages = pages;
    return result;
}

} // namespace

ImportedPdf readPdf(QByteArrayView bytes, const PdfOptions& options) {
    if (bytes.size() > options.mostBytes) {
        ImportedPdf result = failure(
            "limit", QStringLiteral("The file has more than %1 bytes.").arg(options.mostBytes));
        result.error->measured = bytes.size();
        result.error->allowed = options.mostBytes;
        return result;
    }
    pdf::File file(bytes, options.mostWork);
    const pdf::File::Opened opened = file.open();
    if (file.isTooLarge() && opened != pdf::File::Opened::Yes)
        return failure(
            "limit",
            QStringLiteral("The file unpacks to more than %1 bytes.").arg(options.mostWork));
    switch (opened) {
    case pdf::File::Opened::NotPdf:
        return failure("not_pdf", QStringLiteral("This is not a PDF file."));
    case pdf::File::Opened::Encrypted:
        return failure("encrypted",
                       QStringLiteral("The file is encrypted, which is not supported. Save it "
                                      "without a password first."));
    case pdf::File::Opened::Damaged:
        return failure("damaged", QStringLiteral("No page was found in the file."));
    case pdf::File::Opened::Yes:
        break;
    }

    // Again if something turns out not to be where the file says, and by colour if the page
    // does not use the layers there are.
    bool byColour = options.layersByColour;
    while (true) {
        const auto pages = static_cast<qint64>(file.pages().size());
        if (options.page < 1 || options.page > pages)
            return failure("no_such_page",
                           QStringLiteral("There is no page %1. The file has %2.")
                               .arg(options.page)
                               .arg(pages),
                           pages);
        bool hasGroups = false;
        Imported result = readPage(file, options, byColour, hasGroups);
        if (!result.error && file.repair())
            continue;
        if (!result.error && !byColour && !hasGroups) {
            byColour = true;
            continue;
        }
        return {std::move(result), static_cast<qint64>(file.pages().size())};
    }
}

} // namespace hobel::io
