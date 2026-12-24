// SPDX-License-Identifier: EUPL-1.2
#include "hobel/ghostscript.h"

#include "geom/bounds.h"

#include <QFile>
#include <QTemporaryDir>

#include <algorithm>
#include <array>
#include <cmath>

namespace hobel::host {
namespace {

using doc::Error;
using doc::Result;
using geom::Vec2;

// Ghostscript counts in 256ths of a dot, in 32 bits.
constexpr double kMostDots = 8.3e6;
constexpr double kPointsPerInch = 72.0;
// More dots mean finer coordinates. It writes 72 / resolution with six digits, so only those for
// which that is enough.
constexpr std::array kResolutions{7200, 3600, 1440, 720, 360, 144, 72};
// What is outside of the page is left out without a word, and what a file says about its size is
// often wrong. So a rough version comes first, on a page as large as it can be, with 0, 0 in the
// middle. This is 1.4 km in all directions.
constexpr qint64 kMiddle = 4'000'000;
// Around what is drawn, in points. The rough version rounds to a tenth of a point.
constexpr double kMargin = 2.0;

const Converter& ghostscript() {
    static const Converter converter{
        QStringLiteral("Ghostscript"),
#ifdef Q_OS_WIN
        // The one without c opens a window.
        {QStringLiteral("gswin64c"), QStringLiteral("gswin32c"), QStringLiteral("gs")},
#else
        {QStringLiteral("gs")},
#endif
        QStringLiteral("gs"),
        QStringLiteral("bin"),
#if defined(Q_OS_WIN)
        QStringLiteral("Install it from ghostscript.com."),
#elif defined(Q_OS_MACOS)
        QStringLiteral("Install it with \"brew install ghostscript\"."),
#else
        QStringLiteral("Install the package ghostscript."),
#endif
    };
    return converter;
}

struct Page {
    int resolution = 0;
    qint64 width = 0;
    qint64 height = 0;
    qint64 x = 0; // where 0, 0 of the file is
    qint64 y = 0;
};

constexpr Page kRoughPage{kResolutions.back(), qint64(2) * kMiddle, qint64(2) * kMiddle, kMiddle,
                          kMiddle};

// The names in the folder are ours, so nothing in them can mean something to Ghostscript.
const char* const kIn = "in.ps";
const char* const kOut = "out.pdf";

QStringList argumentsFor(const Page& page) {
    return {QStringLiteral("-dSAFER"), QStringLiteral("-dBATCH"), QStringLiteral("-dNOPAUSE"),
            QStringLiteral("-q"), QStringLiteral("-sDEVICE=pdfwrite"),
            QStringLiteral("-r%1").arg(page.resolution),
            // The file may ask for another size of paper, and what is outside would be missing.
            QStringLiteral("-dFIXEDMEDIA"),
            QStringLiteral("-dDEVICEWIDTHPOINTS=%1").arg(page.width),
            QStringLiteral("-dDEVICEHEIGHTPOINTS=%1").arg(page.height),
            QStringLiteral("-dNoOutputFonts"), QStringLiteral("-dAutoRotatePages=/None"),
            QStringLiteral("-dColorConversionStrategy=/LeaveColorUnchanged"),
            QStringLiteral("-sOutputFile=") + QLatin1String(kOut), QStringLiteral("-c"),
            QStringLiteral("<< /PageOffset [%1 %2] >> setpagedevice").arg(page.x).arg(page.y),
            QStringLiteral("-f"), QLatin1String(kIn)};
}

// Around all of it, as finely as it can be.
Page pageAround(geom::Bounds bounds) {
    if (bounds.empty())
        bounds.include(Vec2{});
    const double left = std::floor(bounds.min.x) - kMargin;
    const double bottom = std::floor(bounds.min.y) - kMargin;
    Page page;
    page.x = -qint64(left);
    page.y = -qint64(bottom);
    page.width = qint64(std::ceil(bounds.max.x) + kMargin - left);
    page.height = qint64(std::ceil(bounds.max.y) + kMargin - bottom);
    const double inches = double(std::max(page.width, page.height)) / kPointsPerInch;
    // The last one always fits, as nothing is further out than on the rough page.
    const auto* const fits =
        std::find_if(kResolutions.begin(), kResolutions.end() - 1,
                     [&](int resolution) { return inches * resolution <= kMostDots; });
    page.resolution = *fits;
    return page;
}

Error cannotWrite(const QString& why) {
    return {QStringLiteral("cannot_write"),
            QStringLiteral("A temporary file cannot be written: %1").arg(why),
            {},
            {},
            {}};
}

} // namespace

bool looksLikePostScript(QByteArrayView file) {
    // Drivers for printers put an end of transmission in front.
    return file.startsWith("%!") || file.startsWith("\x04%!") ||
           file.startsWith("\xc5\xd0\xd3\xc6");
}

Result<ConvertedPostScript> pdfFromPostScript(const doc::CommandContext& context,
                                              QByteArrayView file, const PdfMeasure& measure,
                                              const ConverterLimits& limits) {
    const auto program = findConverter(ghostscript());
    if (!program)
        return program.error();
    const QTemporaryDir folder;
    if (!folder.isValid())
        return cannotWrite(folder.errorString());
    QFile in(folder.filePath(QLatin1String(kIn)));
    if (!in.open(QIODevice::WriteOnly) || in.write(file.data(), file.size()) != file.size() ||
        !in.flush())
        return cannotWrite(in.errorString());
    in.close();

    const auto convertedTo = [&](const Page& page) -> Result<ConvertedPostScript> {
        const auto done = runConverter(
            context, ghostscript(), {program.value(), argumentsFor(page), folder.path(), limits});
        if (!done)
            return done.error();
        QFile out(folder.filePath(QLatin1String(kOut)));
        if (!out.open(QIODevice::ReadOnly))
            return converterFailed(ghostscript(), QStringLiteral("it made no file."));
        ConvertedPostScript result{out.readAll(), {double(page.x), double(page.y)}};
        if (out.error() != QFileDevice::NoError)
            return converterFailed(ghostscript(), out.errorString());
        out.close();
        if (!out.remove())
            return cannotWrite(out.errorString());
        return result;
    };
    const auto rough = convertedTo(kRoughPage);
    if (!rough)
        return rough.error();
    const auto bounds = measure(rough.value());
    if (!bounds)
        return bounds.error();
    return convertedTo(pageAround(bounds.value()));
}

} // namespace hobel::host
