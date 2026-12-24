// SPDX-License-Identifier: EUPL-1.2
#include "hobel/cdr.h"

#include "io/svg_read.h"

#include <QFileInfo>

#include <algorithm>
#include <optional>
#include <utility>

namespace hobel::host {
namespace {

using doc::Error;
using doc::Result;

const char* const kIn = "in.cdr";
const char* const kPages = "out.xhtml";
const char* const kPage = "out.svg";

Converter converterFor(const QString& name) {
    return {
        name,
        {QStringLiteral("cdr2xhtml"), QStringLiteral("inkscape")},
        // The programs are in Inkscape\bin, whatever the version.
        QStringLiteral("Inkscape"),
        QStringLiteral("."),
#if defined(Q_OS_WIN)
        QStringLiteral("Install Inkscape from inkscape.org."),
#elif defined(Q_OS_MACOS)
        QStringLiteral("Install it with \"brew install libcdr\", or Inkscape from inkscape.org."),
#else
        QStringLiteral("Install the package libcdr, on some systems libcdr-tools, or Inkscape."),
#endif
    };
}

// cdr2xhtml puts the pages into one XHTML file, one after the other, as elements that hold no
// others of that name. In their texts and attributes a < is always written as &lt;.
std::vector<QByteArrayView> pagesIn(QByteArrayView xhtml) {
    constexpr QByteArrayView kStart = "<svg:svg ";
    constexpr QByteArrayView kEnd = "</svg:svg>";
    std::vector<QByteArrayView> pages;
    for (qsizetype at = 0;;) {
        const qsizetype start = xhtml.indexOf(kStart, at);
        const qsizetype end = start < 0 ? -1 : xhtml.indexOf(kEnd, start);
        if (end < 0)
            return pages;
        at = end + kEnd.size();
        pages.push_back(xhtml.sliced(start, at - start));
    }
}

Result<ConvertedCdr> withLibcdr(const doc::CommandContext& context, const ConverterFolder& folder,
                                const QString& program, qint64 page,
                                const ConverterLimits& limits) {
    const Converter converter = converterFor(QStringLiteral("libcdr"));
    const auto printed =
        runConverter(context, converter,
                     {program, {QLatin1String(kIn)}, folder.path(), limits, QLatin1String(kPages)});
    if (!printed)
        return printed.error();
    const auto xhtml = folder.take(converter, QLatin1String(kPages),
                                   std::min(limits.mostWritten, io::SvgOptions{}.mostBytes));
    if (!xhtml)
        return xhtml.error();
    const std::vector<QByteArrayView> pages = pagesIn(xhtml.value());
    if (pages.empty())
        return converterFailed(converter, QStringLiteral("it found no page."));
    const auto count = qint64(pages.size());
    if (page > count) {
        Error error{QStringLiteral("no_such_page"),
                    QStringLiteral("There is no page %1. The file has %2.").arg(page).arg(count),
                    {},
                    QStringLiteral("page")};
        error.data.insert(QStringLiteral("pages"), count);
        return error;
    }
    return ConvertedCdr{pages[std::size_t(page - 1)].toByteArray(), count, {}};
}

Result<ConvertedCdr> withInkscape(const doc::CommandContext& context, const ConverterFolder& folder,
                                  const QString& program, qint64 page,
                                  const ConverterLimits& limits) {
    if (page > 1)
        return Error{QStringLiteral("unsupported_option"),
                     QStringLiteral("Inkscape reads only the first page of CDR files."),
                     QStringLiteral("Install cdr2xhtml from libcdr for the others."),
                     QStringLiteral("page")};
    const Converter converter = converterFor(QStringLiteral("Inkscape"));
    const auto printed = runConverter(
        context, converter,
        {program,
         {QStringLiteral("--export-type=svg"), QStringLiteral("--export-plain-svg"),
          QStringLiteral("--export-filename=") + QLatin1String(kPage), QLatin1String(kIn)},
         folder.path(),
         limits,
         {}});
    if (!printed)
        return printed.error();
    // It ends well even if it could not read the file, but then it writes nothing.
    auto svg = folder.take(converter, QLatin1String(kPage),
                           std::min(limits.mostWritten, io::SvgOptions{}.mostBytes));
    if (!svg)
        return svg.error();
    return ConvertedCdr{std::move(svg.value()),
                        std::nullopt,
                        {{QStringLiteral("first_page_only"),
                          {},
                          1,
                          QStringLiteral("Inkscape read the first page. If the file has others, "
                                         "they need cdr2xhtml from libcdr.")}}};
}

} // namespace

bool looksLikeCdr(QByteArrayView file) {
    // Until version 13 it is a RIFF file, such as CDR9, CDRA or CDRC for version 12. Since then it
    // is a ZIP file that first says what it is.
    if (file.size() >= 12 && file.startsWith("RIFF"))
        return file.sliced(8).startsWith("CDR") || file.sliced(8).startsWith("cdr");
    if (!file.startsWith("PK\x03\x04") || file.size() < 100)
        return false;
    const QByteArrayView type = file.sliced(30, 70);
    return type.startsWith("mimetypeapplication/x-vnd.corel.") && type.contains("draw.");
}

Result<ConvertedCdr> svgFromCdr(const doc::CommandContext& context, QByteArrayView file,
                                qint64 page, const ConverterLimits& limits) {
    const auto program =
        findConverter(converterFor(QStringLiteral("cdr2xhtml from libcdr, or Inkscape")));
    if (!program)
        return program.error();
    const ConverterFolder folder;
    if (auto error = folder.put(QLatin1String(kIn), file))
        return std::move(*error);
    const bool isInkscape =
        QFileInfo(program.value()).baseName().compare(u"inkscape", Qt::CaseInsensitive) == 0;
    return isInkscape ? withInkscape(context, folder, program.value(), page, limits)
                      : withLibcdr(context, folder, program.value(), page, limits);
}

} // namespace hobel::host
