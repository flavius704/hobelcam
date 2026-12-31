// SPDX-License-Identifier: EUPL-1.2
#include "io/pdf_read.h"

#include "geom/compare.h"
#include "io/layer_sorter.h"
#include "io/pdf_content.h"
#include "io/pdf_file.h"
#include "io/pdf_groups.h"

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
    ImportText{"whole_page",
               "The file paints its whole page. That area was left out, as its size means nothing.",
               "The file paints its whole page %1 times. Those areas were left out, as their size "
               "means nothing."},
    ImportText{"clipped", "1 path shows perhaps only in part in the file. All of it was read.",
               "%1 paths show perhaps only in part in the file. All of them were read."},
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

// Whoever makes a page around a drawing leaves more space than this, in units of the page.
constexpr double kEdge = 1.0;

// One line around the page, or its area. A line from corner to corner is a drawing.
bool isAlongAllEdges(const pdf::PaintedPath& path, const geom::Bounds& page, double edge) {
    if (path.subpaths.size() != 1)
        return false;
    const auto isAtOneEdge = [&](const geom::Bounds& line) {
        return std::abs(line.max.x - page.min.x) < edge ||
               std::abs(line.min.x - page.max.x) < edge ||
               std::abs(line.max.y - page.min.y) < edge || std::abs(line.min.y - page.max.y) < edge;
    };
    geom::Bounds box;
    for (const geom::Segment& segment : path.subpaths.front().segments) {
        if (segment.kind() != geom::Segment::Kind::Line || !isAtOneEdge(segment.bounds()))
            return false;
        box.include(segment.bounds());
    }
    return !box.empty() && std::abs(box.min.x - page.min.x) < edge &&
           std::abs(box.min.y - page.min.y) < edge && std::abs(box.max.x - page.max.x) < edge &&
           std::abs(box.max.y - page.max.y) < edge;
}

struct Found {
    bool hasGroups = false;
    bool isExact = true;
};

Imported readPage(pdf::File& file, const PdfOptions& options, bool byColour, Found& found) {
    ImportBuilder builder(kTexts, options.mostObjects, options.mostSegments);
    const pdf::Page& page = file.pages()[static_cast<std::size_t>(options.page - 1)];
    const pdf::Groups groups(file);

    double unit = file.resolved(*page.dictionary, "UserUnit").number().value_or(1.0);
    if (!(unit > 0.0 && std::isfinite(unit)))
        unit = 1.0;
    const double own = unit * kPoint;
    const double scale = options.millimetresPerUnit.value_or(own) / options.magnified;
    const Sheet sheet = sheetOf(file, page, scale, options.origin.value_or(Vec2{}));
    if (!sheet.isSizeKnown)
        builder.note("no_page_size");
    if (options.millimetresPerUnit) {
        if (!geom::isExactly(*options.millimetresPerUnit, own))
            builder.note("other_units", geom::isExactly(unit, 1.0)
                                            ? QStringLiteral("points (1/72 in)")
                                            : roundedText(own) + QStringLiteral(" mm"));
    } else if (const char* const paper =
                   sheet.isSizeKnown && !options.origin ? paperOf(sheet.box) : nullptr) {
        builder.note("paper_size", QString::fromLatin1(paper));
    }

    LayerSorter sorter(builder, byColour, options.fromPostScript);
    for (const pdf::Group& group : groups.all())
        sorter.addLayer(group);
    const double step = 1.0 / options.pathSteps;
    const geom::Transform pathsToSheet = compose(
        sheet.toSheet, compose(geom::Transform::translation(options.origin.value_or(Vec2{})),
                               geom::Transform::scaling(step, step)));
    const bool isDone =
        pdf::drawPage(file, page, groups,
                      {sheet.toSheet, sheet.box, options.mostWork, options.paths, pathsToSheet,
                       options.pathsWithin * scale},
                      builder, [&](pdf::PaintedPath&& path) {
                          if (options.origin && isAlongAllEdges(path, sheet.box, kEdge * scale)) {
                              builder.note("whole_page");
                              return true;
                          }
                          found.isExact = found.isExact && path.isExact;
                          return sorter.add(std::move(path));
                      });
    if (isDone)
        noteAnnotations(file, page, builder);
    if (file.isRepaired())
        builder.note("repaired");
    if (file.isTooLarge() && !builder.failed())
        builder.fail(
            "limit",
            QStringLiteral("The file unpacks to more than %1 bytes.").arg(options.mostWork));
    found.hasGroups = sorter.hasUsedLayers();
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

// Illustrator can save its files without PDF content. The page then only says so, in words. It
// looks the same if all of the drawing is text, and the way out is the same too.
bool isOnlyTextOfIllustrator(pdf::File& file, const PdfOptions& options, const Imported& result) {
    const pdf::Page& page = file.pages()[static_cast<std::size_t>(options.page - 1)];
    const pdf::Value pieces = file.resolved(*page.dictionary, "PieceInfo");
    const pdf::Dictionary* const programs = pieces.dictionary();
    if (!programs || !programs->contains("Illustrator"))
        return false;
    if (std::ranges::any_of(result.layers,
                            [](const auto& layer) { return !layer.objects.empty(); }))
        return false;
    bool hasText = false;
    for (const ImportNote& note : result.notes) {
        if (note.code != u"unsupported")
            continue;
        if (note.what != u"text")
            return false;
        hasText = true;
    }
    return hasText;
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
    const auto tooLarge = [&] {
        return failure(
            "limit",
            QStringLiteral("The file unpacks to more than %1 bytes.").arg(options.mostWork));
    };
    if (file.isTooLarge() && opened != pdf::File::Opened::Yes)
        return tooLarge();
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
        // Not all pages were looked for then.
        if (options.page > pages && file.isTooLarge())
            return tooLarge();
        if (options.page < 1 || options.page > pages)
            return failure("no_such_page",
                           QStringLiteral("There is no page %1. The file has %2.")
                               .arg(options.page)
                               .arg(pages),
                           pages);
        Found found;
        Imported result = readPage(file, options, byColour, found);
        if (!result.error && file.repair())
            continue;
        if (!result.error && !byColour && !found.hasGroups) {
            byColour = true;
            continue;
        }
        if (!result.error && isOnlyTextOfIllustrator(file, options, result))
            return failure(
                "no_pdf_content",
                QStringLiteral("There is only text on the page. Either this Illustrator file was "
                               "saved without PDF content, or its text was not turned into "
                               "outlines. In Illustrator, turn on \"Create PDF Compatible "
                               "File\" when saving."),
                pages);
        return {std::move(result), static_cast<qint64>(file.pages().size()), found.isExact};
    }
}

} // namespace hobel::io
