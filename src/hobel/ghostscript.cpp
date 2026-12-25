// SPDX-License-Identifier: EUPL-1.2
#include "hobel/ghostscript.h"

#include "geom/bounds.h"
#include "io/pdf_read.h"

#include <QDir>
#include <QFileInfo>

#include <algorithm>
#include <array>
#include <cmath>

namespace hobel::host {
namespace {

using doc::Result;
using geom::Vec2;

// Ghostscript counts in 256ths of a dot, in 32 bits.
constexpr double kMostDots = 8.3e6;
constexpr double kFinestStep = 1.0 / 256.0;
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

const char* const kIn = "in.ps";
const char* const kOut = "out.pdf";

// A file can move and turn its page too, and then nobody knows where its 0, 0 is. It would also
// be out of the middle, where nothing is lost. So what it says about that is left out. The copy
// goes into the kind of memory where the original is, as global memory cannot hold local things.
const char* const kKeepsPlace =
    "userdict /setpagedevice { dup type /dicttype eq { "
    "currentglobal exch dup gcheck setglobal dup length dict copy exch setglobal "
    "[ /PageOffset /Orientation /Margins ] { 1 index exch undef } forall } if "
    "systemdict /setpagedevice get exec } bind put";

// Ghostscript leaves out the closepath before a filling, makes one line of several in the same
// direction, and rounds to the dots. So each path that is painted is also written to a file of its
// own as the PostScript has it, and stands in the PDF between marks that say where it begins there.
// io::PdfOptions::paths tells what is in that file. All it costs if something goes wrong here,
// such as a path that may not be read, is that this path has no marks. The same goes for what does
// not come by here, such as letters of a font and paintings under their full name.
const char* const kPaths = "paths.txt";
const char* const kWritesPaths =
    "userdict /HobelCAM 20 dict dup begin "
    "/out null def mark { (%1) (w) file /out exch def } stopped "
    "cleartomark $error /newerror false put "
    "/digits 20 string def /name (HobelPath0123456789) def "
    "/a matrix def /b matrix def /c matrix def /all matrix def "
    "/w { out exch writestring } bind def "
    // As whole numbers, because cvs gives a real only six digits.
    "/number { %2 mul round cvi digits cvs w ( ) w } bind def "
    "/xy { all transform exch number number } bind def "
    // Leaves the name of the mark, or null.
    "/gives { mark { out fileposition "
    "a currentmatrix b defaultmatrix c invertmatrix all concatmatrix pop "
    "{ (m ) w xy } { (l ) w xy } { (c ) w 6 2 roll 4 2 roll xy xy xy } { (h ) w } pathforall "
    "(e\n) w name 9 10 getinterval cvs length 9 add name 0 3 -1 roll getinterval cvn } stopped "
    "{ cleartomark $error /newerror false put null } { exch pop } ifelse } bind def "
    "/begins { [ exch /BMC systemdict /pdfmark get exec } bind def "
    "/ends { [ /EMC systemdict /pdfmark get exec } bind def end put";
const char* const kPaintsBetweenMarks =
    "userdict /%1 { //HobelCAM begin gives end dup null eq { pop %1 } "
    "{ //HobelCAM /begins get exec %1 //HobelCAM /ends get exec } ifelse } bind put";

// An error if 0, 0 is no longer where it was put, or the page is turned. Both can still be done
// by calling what is replaced above under its full name. A device without pages has neither.
const char* const kChecksPlace =
    "currentpagedevice /PageOffset known "
    "{ currentpagedevice /PageOffset get aload pop %2 eq exch %1 eq and } { true } ifelse "
    "currentpagedevice /Orientation known "
    "{ currentpagedevice /Orientation get dup null eq exch 0 eq or and } if "
    "not { /setpagedevice /configurationerror signalerror } if ";

// Where 0, 0 is, with the check at the end of each page. The last line is the usual answer: a page
// comes out unless the device is only given up.
const char* const kPlace = "<< /PageOffset [%1 %2] /EndPage { %3 exch pop 2 ne } bind >> "
                           "setpagedevice";

// Once more after the file: many never say that their page ends, or go on after an error. The
// file may have given the names used here a meaning of its own.
const char* const kAtTheEnd = "systemdict begin clear cleardictstack systemdict begin %1 end";

QStringList argumentsFor(const Page& page, bool writesPaths) {
    const QString checks = QString::fromLatin1(kChecksPlace).arg(page.x).arg(page.y);
    QStringList arguments{
        QStringLiteral("-dSAFER"), QStringLiteral("-dBATCH"), QStringLiteral("-dNOPAUSE"),
        QStringLiteral("-q"), QStringLiteral("-sDEVICE=pdfwrite"),
        QStringLiteral("-r%1").arg(page.resolution),
        // The file may ask for another size of paper, and what is outside would be missing.
        QStringLiteral("-dFIXEDMEDIA"), QStringLiteral("-dDEVICEWIDTHPOINTS=%1").arg(page.width),
        QStringLiteral("-dDEVICEHEIGHTPOINTS=%1").arg(page.height),
        QStringLiteral("-dNoOutputFonts"), QStringLiteral("-dAutoRotatePages=/None"),
        QStringLiteral("-dColorConversionStrategy=/LeaveColorUnchanged"),
        QStringLiteral("-sOutputFile=") + QLatin1String(kOut), QStringLiteral("-c"),
        QString::fromLatin1(kPlace).arg(page.x).arg(page.y).arg(checks),
        QLatin1String(kKeepsPlace)};
    if (writesPaths) {
        arguments.prepend(QStringLiteral("--permit-file-write=") + QLatin1String(kPaths));
        arguments << QString::fromLatin1(kWritesPaths)
                         .arg(QLatin1String(kPaths))
                         .arg(io::PdfOptions::kPathStepsPerPoint);
        for (const char* const paints : {"fill", "eofill", "stroke"})
            arguments << QString::fromLatin1(kPaintsBetweenMarks).arg(QLatin1String(paints));
    }
    arguments << QStringLiteral("-f") << QLatin1String(kIn) << QStringLiteral("-c")
              << QString::fromLatin1(kAtTheEnd).arg(checks);
    return arguments;
}

// What its coordinates are rounded to, in points. It counts in dots and writes them with six
// digits, and those far out as whole and half ones.
double stepOn(const Page& page) {
    const double dot = kPointsPerInch / page.resolution;
    const double dots = double(std::max(page.width, page.height)) / dot;
    return dot * std::clamp(std::pow(10.0, std::ceil(std::log10(dots)) - 6.0), kFinestStep, 1.0);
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
    const ConverterFolder folder;
    if (auto error = folder.put(QLatin1String(kIn), file))
        return std::move(*error);

    const auto convertedTo = [&](const Page& page,
                                 bool writesPaths) -> Result<ConvertedPostScript> {
        const auto done =
            runConverter(context, ghostscript(),
                         {program.value(), argumentsFor(page, writesPaths), folder.path(), limits});
        if (!done)
            return done.error();
        const qint64 mostBytes = std::min(limits.mostWritten, io::PdfOptions{}.mostBytes);
        auto pdf = folder.take(ghostscript(), QLatin1String(kOut), mostBytes);
        if (!pdf)
            return pdf.error();
        ConvertedPostScript converted{
            std::move(pdf.value()), {}, {double(page.x), double(page.y)}, stepOn(page)};
        // Empty if nothing is painted.
        const QFileInfo written(QDir(folder.path()).filePath(QLatin1String(kPaths)));
        if (writesPaths && written.size() > 0) {
            auto paths = folder.take(ghostscript(), QLatin1String(kPaths), mostBytes);
            if (!paths)
                return paths.error();
            converted.paths = std::move(paths.value());
        }
        return converted;
    };
    const auto rough = convertedTo(kRoughPage, false);
    if (!rough)
        return rough.error();
    const auto bounds = measure(rough.value());
    if (!bounds)
        return bounds.error();
    return convertedTo(pageAround(bounds.value()), true);
}

} // namespace hobel::host
