// SPDX-License-Identifier: EUPL-1.2
#include "hobel/file_reader.h"

#include "doc/session.h"
#include "doc/system_path.h"
#include "geom/compare.h"
#include "geom/tolerance.h"
#include "hobel/cdr.h"
#include "hobel/dwg.h"
#include "hobel/file_error.h"
#include "hobel/ghostscript.h"
#include "io/ai_read.h"
#include "io/clip_svg.h"
#include "io/dxf_read.h"
#include "io/pdf_read.h"
#include "io/svg_read.h"
#include "io/wmf_read.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>

#include <algorithm>
#include <utility>

namespace hobel::host {
namespace {

using doc::Error;
using doc::Result;

constexpr qint64 kBlock = qint64(4) << 20;
constexpr double kMillimetresPerPoint = 25.4 / 72.0;
// Steps in millimetres. With coarser ones, ends that meet in the file can be too far apart for
// joining them without another gap than the usual one.
constexpr double kCoarse = 2.0 * geom::tol::kJoinGap;

Error aboutFile(const char* code, const QString& message, const QString& hint = {}) {
    return {QString::fromLatin1(code), message, hint, QStringLiteral("file")};
}

Error cannotRead(const QString& why) {
    return aboutFile("cannot_read", QStringLiteral("The file cannot be read: %1").arg(why));
}

Error tooLarge(qint64 measured, qint64 allowed) {
    Error error = aboutFile("limit", QStringLiteral("The file is too large."));
    error.data = {{QStringLiteral("measured"), measured}, {QStringLiteral("allowed"), allowed}};
    return error;
}

Result<QByteArray> contentOf(const doc::CommandContext& context, const QString& path,
                             qint64 allowed) {
    // The host has a directory of its own, which the caller does not know.
    if (!QDir::isAbsolutePath(path))
        return aboutFile("invalid_format", QStringLiteral("The path must be absolute."));
    const QFileInfo info(path);
#ifdef Q_OS_WIN
    if (!info.isDir() && !doc::namesOneFile(path))
        return aboutFile(
            "invalid_path", QStringLiteral("Windows takes \"%1\" for another file.").arg(path),
            QStringLiteral("A file or folder on this path has a name that Windows does "
                           "not store, for example with a dot or blank at its end. "
                           "Give it another name first."));
#endif
    if (!info.exists())
        return aboutFile("not_found", QStringLiteral("\"%1\" does not exist.").arg(path));
    if (info.isDir())
        return aboutFile("not_a_file", QStringLiteral("\"%1\" is a folder.").arg(path));
    // Opening a pipe would wait for somebody to write into it.
    if (!info.isFile())
        return aboutFile("not_a_file", QStringLiteral("\"%1\" is not a file.").arg(path));
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return cannotRead(file.errorString());
    if (file.size() > allowed)
        return tooLarge(file.size(), allowed);
    QByteArray bytes;
    bytes.reserve(file.size());
    while (!file.atEnd()) {
        if (!context.goesOn(std::nullopt, QStringLiteral("Reading the file")))
            return doc::CommandContext::cancelled();
        bytes += file.read(kBlock);
        if (file.error() != QFileDevice::NoError)
            return cannotRead(file.errorString());
        // It may still be growing.
        if (bytes.size() > allowed)
            return tooLarge(bytes.size(), allowed);
    }
    return bytes;
}

// SVG is XML, compressed or not and in any of its encodings. No DXF file starts like that.
bool looksLikeSvg(QByteArrayView bytes) {
    for (const QByteArrayView start :
         {QByteArrayView("\x1f\x8b"), QByteArrayView("\xff\xfe"), QByteArrayView("\xfe\xff"),
          QByteArrayView("<\0", 2), QByteArrayView("\0<", 2)})
        if (bytes.startsWith(start))
            return true;
    if (bytes.startsWith("\xef\xbb\xbf"))
        bytes = bytes.sliced(3);
    const auto* const first = std::ranges::find_if_not(
        bytes, [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; });
    return first != bytes.end() && *first == '<';
}

// Layer "0" is in every DXF file, whether anybody uses it or not.
void dropUnusedZero(io::Imported& drawing) {
    std::erase_if(drawing.layers, [](const doc::ImportedLayer& layer) {
        return layer.name == u"0" && layer.objects.empty();
    });
}

Error refused(const io::Imported& drawing) {
    Error error = asError(*drawing.error);
    error.argument = QStringLiteral("file");
    if (error.code == u"unknown_units") {
        error.argument = QStringLiteral("units");
        error.hint = QStringLiteral("Pass units, for example mm.");
        const geom::Bounds& bounds = drawing.bounds;
        if (!bounds.empty()) {
            error.data.insert(QStringLiteral("min"), QJsonArray{bounds.min.x, bounds.min.y});
            error.data.insert(QStringLiteral("max"), QJsonArray{bounds.max.x, bounds.max.y});
        }
    }
    return error;
}

// Whoever asks for a page of a file without pages means another file, or another format.
std::optional<Error> refusedOption(const doc::ImportRequest& request, const QString& format) {
    const auto unsupported = [&](const char* argument, const QString& message) {
        return Error{QStringLiteral("unsupported_option"), message,
                     QStringLiteral("Leave out %1.").arg(QLatin1String(argument)),
                     QString::fromLatin1(argument)};
    };
    if (request.page)
        return unsupported("page", QStringLiteral("%1 files have no pages.").arg(format));
    if (request.layersByColour)
        return unsupported("layers_by",
                           QStringLiteral("%1 files cannot be sorted by colour.").arg(format));
    return std::nullopt;
}

// For the first page, if nobody asked for one and there are others.
void tellOtherPages(doc::ImportedDrawing& drawing, const doc::ImportRequest& request,
                    qint64 pages) {
    if (!request.page && pages > 1)
        drawing.notes.insert(
            drawing.notes.begin(),
            {QStringLiteral("other_pages"),
             {},
             pages - 1,
             QStringLiteral("The file has %1 pages. This is the first. Pass page for another.")
                 .arg(pages)});
}

Result<doc::ImportedDrawing> asResult(io::ImportedPdf read, const doc::ImportRequest& request) {
    if (read.error) {
        Error error = refused(read);
        if (error.code == u"no_such_page") {
            error.argument = QStringLiteral("page");
            error.data.insert(QStringLiteral("pages"), read.pages);
        }
        return error;
    }
    const qint64 pages = read.pages;
    doc::ImportedDrawing drawing(std::move(read));
    drawing.pageCount = pages;
    drawing.canSortByColour = true;
    tellOtherPages(drawing, request, pages);
    return drawing;
}

// Ghostscript itself says nothing in these cases. `step` in millimetres.
void tellPoorResult(doc::ImportedDrawing& drawing, double step, qint64 missing) {
    if (drawing.bounds.empty() && drawing.notes.empty())
        drawing.notes.push_back({QStringLiteral("nothing_drawn"),
                                 {},
                                 1,
                                 QStringLiteral("Ghostscript found nothing drawn in the file.")});
    if (!drawing.bounds.empty() && geom::isExactlyLess(kCoarse, step)) {
        const QString most = QString::number(step / 2.0, 'g', 2);
        drawing.notes.push_back(
            {QStringLiteral("coarse"), most, 1,
             QStringLiteral("Ghostscript rounds places in this file, by up to %1 mm.").arg(most)});
    }
    if (missing > 0)
        drawing.notes.push_back(
            {QStringLiteral("left_out"), QStringLiteral("path"), missing,
             QStringLiteral("Ghostscript left out paths. Compare the drawing with the file.")});
}

Result<doc::ImportedDrawing> readPostScript(const doc::CommandContext& context,
                                            const QByteArray& file, io::PdfOptions options,
                                            const doc::ImportRequest& request) {
    const double unit = options.millimetresPerUnit.value_or(kMillimetresPerPoint);
    io::ImportedPdf best;
    qint64 mostPaths = -1;
    double step = 0.0;
    const auto readOne = [&](const ConvertedPostScript& converted) -> Result<PdfContent> {
        if (!context.goesOn(std::nullopt, QStringLiteral("Reading the drawing")))
            return doc::CommandContext::cancelled();
        io::PdfOptions now = options;
        now.origin = converted.origin;
        now.magnified = converted.magnified;
        if (converted.isRough) {
            now.millimetresPerUnit = 1.0;
        } else {
            now.fromPostScript = true;
            now.paths = converted.paths;
            now.pathSteps = converted.pathSteps;
            now.pathsWithin = 2.0 * converted.step;
        }
        io::ImportedPdf found = io::readPdf(converted.pdf, now);
        if (found.error)
            return asResult(std::move(found), request).error();
        PdfContent content{found.bounds, 0, 0};
        for (const doc::ImportedLayer& layer : found.layers)
            content.paths += qint64(layer.objects.size());
        for (const doc::ImportNote& note : found.notes)
            if (note.code == u"clipped")
                content.clipped += note.count;
        if (!converted.isRough && content.paths > mostPaths) {
            mostPaths = content.paths;
            step = (found.isExact ? converted.pathStep : converted.step) / converted.magnified;
            best = std::move(found);
        }
        return content;
    };
    const auto missing = convertPostScript(context, file, unit, options.page, readOne);
    if (!missing)
        return missing.error();
    auto read = asResult(std::move(best), request);
    if (!read)
        return read;
    doc::ImportedDrawing drawing = std::move(read).value();
    tellPoorResult(drawing, step * unit, missing.value());
    return drawing;
}

Result<doc::ImportedDrawing> readDwg(const doc::CommandContext& context, QByteArrayView file,
                                     const io::DxfOptions& options,
                                     const doc::ImportRequest& request) {
    if (auto unsupported = refusedOption(request, QStringLiteral("DWG")))
        return std::move(*unsupported);
    ConverterLimits limits;
    limits.mostPrinted = qint64(64) << 20; // it has something to say about most objects
    auto converted = dxfFromDwg(context, file, limits);
    if (!converted)
        return converted.error();
    if (!context.goesOn(std::nullopt, QStringLiteral("Reading the drawing")))
        return doc::CommandContext::cancelled();
    io::Imported drawing = io::readDxf(converted.value().dxf, options);
    if (drawing.error)
        return refused(drawing);
    dropUnusedZero(drawing);
    drawing.notes.insert(drawing.notes.end(), converted.value().notes.begin(),
                         converted.value().notes.end());
    return doc::ImportedDrawing(std::move(drawing));
}

Result<doc::ImportedDrawing> readCdr(const doc::CommandContext& context, QByteArrayView file,
                                     io::SvgOptions options, const doc::ImportRequest& request) {
    doc::ImportRequest pageless = request;
    pageless.page.reset();
    if (auto unsupported = refusedOption(pageless, QStringLiteral("CDR")))
        return std::move(*unsupported);
    auto converted = svgFromCdr(context, file, request.page.value_or(1), {});
    if (!converted)
        return converted.error();
    if (!context.goesOn(std::nullopt, QStringLiteral("Reading the drawing")))
        return doc::CommandContext::cancelled();
    // It loses the filling of many shapes, and with it all that there is to see of them.
    options.takesUnpainted = true;
    io::Imported read = io::readSvg(converted.value().svg, options);
    if (read.error)
        return refused(read);
    doc::ImportedDrawing drawing(std::move(read));
    drawing.notes.insert(drawing.notes.end(), converted.value().notes.begin(),
                         converted.value().notes.end());
    drawing.pageCount = converted.value().pages;
    if (drawing.pageCount)
        tellOtherPages(drawing, request, *drawing.pageCount);
    return drawing;
}

} // namespace

Result<doc::ImportedDrawing> readDrawing(const doc::CommandContext& context,
                                         const doc::ImportRequest& request) {
    io::DxfOptions dxf;
    io::SvgOptions svg;
    io::PdfOptions pdf;
    io::WmfOptions wmf;
    io::AiOptions ai;
    dxf.millimetresPerUnit = svg.millimetresPerUnit = pdf.millimetresPerUnit =
        wmf.millimetresPerUnit = ai.millimetresPerUnit = request.millimetresPerUnit;
    pdf.page = request.page.value_or(1);
    pdf.layersByColour = ai.layersByColour = request.layersByColour;
    const auto bytes =
        contentOf(context, request.file, std::max({dxf.mostBytes, svg.mostBytes, pdf.mostBytes}));
    if (!bytes)
        return bytes.error();
    if (!context.goesOn(std::nullopt, QStringLiteral("Reading the drawing")))
        return doc::CommandContext::cancelled();
    if (looksLikeDwg(bytes.value()))
        return readDwg(context, bytes.value(), dxf, request);
    if (looksLikeCdr(bytes.value()))
        return readCdr(context, bytes.value(), svg, request);
    if (io::looksLikeWmf(bytes.value())) {
        io::Imported drawing = io::readWmf(bytes.value(), wmf);
        if (drawing.error)
            return refused(drawing);
        // Its layers are always by colour.
        doc::ImportRequest uncoloured = request;
        uncoloured.layersByColour = false;
        if (auto unsupported = refusedOption(uncoloured, QStringLiteral("WMF")))
            return std::move(*unsupported);
        return doc::ImportedDrawing(std::move(drawing));
    }
    if (io::looksLikeOldAi(bytes.value())) {
        io::Imported drawing = io::readOldAi(bytes.value(), ai);
        if (drawing.error)
            return refused(drawing);
        doc::ImportRequest uncoloured = request;
        uncoloured.layersByColour = false;
        if (auto unsupported = refusedOption(uncoloured, QStringLiteral("Old Illustrator")))
            return std::move(*unsupported);
        doc::ImportedDrawing sortable(std::move(drawing));
        sortable.canSortByColour = true;
        return sortable;
    }
    const bool isSvg = looksLikeSvg(bytes.value());
    if (!isSvg) {
        // Its reader knows best where a PDF file may start, and is quick to say that it is none.
        io::ImportedPdf read = io::readPdf(bytes.value(), pdf);
        // Old PDF files can start like PostScript, so that comes second.
        if (read.error && looksLikePostScript(bytes.value()))
            return readPostScript(context, bytes.value(), pdf, request);
        if (!read.error || read.error->code != u"not_pdf")
            return asResult(std::move(read), request);
    }
    io::Imported drawing =
        isSvg ? io::readSvg(bytes.value(), svg) : io::readDxf(bytes.value(), dxf);
    if (!drawing.error) {
        if (auto unsupported =
                refusedOption(request, isSvg ? QStringLiteral("SVG") : QStringLiteral("DXF")))
            return std::move(*unsupported);
        if (!isSvg)
            dropUnusedZero(drawing);
        return doc::ImportedDrawing(std::move(drawing));
    }
    // The reader of DXF got everything that is not SVG.
    if (drawing.error->code == u"not_dxf")
        return aboutFile(
            "unknown_format",
            QStringLiteral("This is not an SVG, DXF, DWG, PDF, AI, EPS, CDR or WMF file."));
    return refused(drawing);
}

doc::Result<doc::Pasted> readClip(const doc::CommandContext& context,
                                  const doc::ClipRequest& request) {
    QByteArray svg = request.svg.trimmed();
    // What a declaration says of the encoding was true of a file. This came as text.
    if (svg.startsWith("<?xml "))
        if (const qsizetype end = svg.indexOf("?>"); end >= 0)
            svg.remove(0, end + 2);
    if (!request.file.isEmpty()) {
        auto bytes = contentOf(context, request.file, io::SvgOptions{}.mostBytes);
        if (!bytes) {
            Error error = bytes.error();
            // The window puts it in a file of its own, of which nobody knows.
            if (error.code == u"limit")
                error.message = QStringLiteral("The SVG is too large.");
            return error;
        }
        svg = std::move(bytes).value();
    }
    if (!context.goesOn(std::nullopt, QStringLiteral("Reading the SVG")))
        return doc::CommandContext::cancelled();
    if (!looksLikeSvg(svg))
        return Error{QStringLiteral("not_svg"), QStringLiteral("This is not SVG."), {}, {}};
    io::ClipRead read = io::readClipSvg(svg);
    if (read.error)
        return asError(*read.error);
    return std::move(read.pasted);
}

} // namespace hobel::host
