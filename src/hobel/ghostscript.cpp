// SPDX-License-Identifier: EUPL-1.2
#include "hobel/ghostscript.h"

#include "geom/bounds.h"
#include "io/pdf_read.h"

#include <QDir>
#include <QFileInfo>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace hobel::host {
namespace {

using doc::Result;
using geom::Vec2;

// Ghostscript counts in 256ths of a dot, in 32 bits.
constexpr double kMostDots = 8.3e6;
constexpr double kFinestStep = 1.0 / 256.0;
constexpr double kPointsPerInch = 72.0;
// More dots mean finer coordinates. It writes 72 / resolution with six digits, so only those for
// which that is enough. With 72000 it leaves out letters without a word.
constexpr std::array kResolutions{7200, 3600, 1440, 720, 360, 144, 72};
// What is outside of the page is left out without a word, and what a file says about its size is
// often wrong. So a rough version comes first, on a page as large as it can be, with 0, 0 in the
// middle. This is 1.4 km in all directions.
constexpr qint64 kMiddle = 4'000'000;
// Around what is drawn, in points. The rough version rounds to a tenth of a point, but the matrix
// that comes with some lines moves them, by 20 and more. Most such are avoided, see "strokes"
// below.
constexpr double kMargin = 50.0;
// The pen of letters that are only outlined keeps its matrix, and a very flat and slanted one moves
// them by hundreds of points. If less comes than in the rough version, this is tried.
constexpr double kWideMargin = 5000.0;
// A file whose units are metres makes much of the steps. Such a drawing is made larger instead of
// taking more dots. In millimetres, and at most so many times.
constexpr double kFineStep = 1e-4;
// Around such a drawing. PostScript counts with 24 bits, and a wide margin would take most of them.
constexpr double kNarrowMargin = 1.0;
constexpr int kLargest = 512;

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
    int magnified = 1; // in the PDF, seen from 0, 0. x and y are that of the larger one
};

constexpr Page kRoughPage{kResolutions.back(), qint64(2) * kMiddle, qint64(2) * kMiddle, kMiddle,
                          kMiddle};

const char* const kIn = "in.ps";
const char* const kOut = "out.pdf";

// A file can move and turn its page too, and then nobody knows where its 0, 0 is. It would also
// be out of the middle, where nothing is lost. So what it says about that is left out. The copy
// goes into the kind of memory where the original is, as global memory cannot hold local things.
// What it wants to do at the end of a page or to scale it comes after what has to be done here.
const char* const kKeepsPlace =
    "userdict /setpagedevice { dup type /dicttype eq { "
    "currentglobal exch dup gcheck setglobal dup length dict copy "
    "dup /EndPage known { dup /EndPage "
    "[ 2 index /EndPage get /exec cvx /HobelCAMchecks cvx 3 1 roll ] cvx put } if "
    "dup /Install known { dup /Install "
    "[ 2 index /Install get /exec cvx /HobelCAMmagnifies cvx 3 1 roll ] cvx put } if "
    "exch setglobal "
    "[ /PageOffset /Orientation /Margins ] { 1 index exch undef } forall } if "
    "systemdict /setpagedevice get exec } bind put";

// Ghostscript leaves out the closepath before a filling, makes one line of several in the same
// direction, and rounds to the dots. So each path that is painted is also written to a file of its
// own as the PostScript has it, and stands in the PDF between marks that say where it begins there.
// io::PdfOptions::paths tells what is in that file. All it costs if something goes wrong here,
// such as a path that may not be read, is that this path has no marks. The same goes for what does
// not come by here, such as letters of a font and paintings under their full name.
//
// The names of the operators get names and not procedures as their values. A file can put the value
// of "fill" into a procedure of its own, and there a procedure would not run but be left lying.
const char* const kPaths = "paths.txt";
const char* const kWritesPaths =
    "userdict /HobelCAM 20 dict dup begin "
    "/out null def mark { (%1) (w) file /out exch def } stopped "
    "cleartomark $error /newerror false put "
    "/digits 20 string def /name (HobelPath0123456789) def "
    "/a matrix def /c matrix def "
    // The file can give its page another scale, and only this fits what is in the PDF then.
    "/home matrix currentmatrix def "
    "/w { out exch writestring } bind def "
    // As whole numbers, because cvs gives a real only six digits.
    "/number { %2 mul round cvi digits cvs w ( ) w } bind def "
    "/xy { exch number number } bind def "
    // Leaves the name of the mark, or null. With the plain matrix of the page the places come as
    // they are wanted. By way of the scale of the file they would lose digits.
    "/gives { gsave mark { home setmatrix out fileposition "
    "{ (m ) w xy } { (l ) w xy } { (c ) w 6 2 roll 4 2 roll xy xy xy } { (h ) w } pathforall "
    "(e\n) w name 9 10 getinterval cvs length 9 add name 0 3 -1 roll getinterval cvn } stopped "
    "{ cleartomark $error /newerror false put null } { exch pop } ifelse grestore } bind def "
    "/begins { [ exch /BMC systemdict /pdfmark get exec } bind def "
    "/ends { [ /EMC systemdict /pdfmark get exec } bind def end put";
// The rough version is only there for its bounds. It draws the same way, but writes nothing.
const char* const kWritesNoPaths = "userdict /HobelCAM get /gives { null } put";
// Only the path of a line counts and not the form of the pen. If the pen is scaled unevenly,
// Ghostscript writes it with a matrix of six digits, and that moves the line: by many points on
// the page of the rough version, and then it may lie outside of the final one. So all lines are
// drawn with the plain matrix of the page. The path is no longer changed by that. The width and
// the dashes are numbers in the scale of the file, and with a pen that is far too wide Ghostscript
// leaves lines out. Whether there are dashes has to stay, as the user is told of them.
const char* const kPlainPen =
    "userdict /HobelCAM get begin "
    "/thin { 1 setlinewidth currentdash pop length 0 eq { [] } { [1] } ifelse 0 setdash } bind def "
    "/strokes { gsave { //HobelCAM /home get setmatrix //HobelCAM /thin get exec stroke } stopped "
    "grestore "
    "{ stop } if newpath } bind def "
    // Whether the last operand is a matrix, which changes only the pen here.
    "/pen? { dup type dup /arraytype eq exch /packedarraytype eq or { dup rcheck "
    "{ dup length 6 eq { true 1 index "
    "{ type dup /realtype eq exch /integertype eq or and } forall } "
    "{ false } ifelse } { false } ifelse } { false } ifelse } bind def "
    // Takes it away, and puts it back if the painting fails. It may be executable.
    "/takes { /pen null def pen? not { null } if /pen exch def } bind def "
    "/returns { /pen load dup null eq { pop } if } bind def "
    // Leaves the matrix that makes the pen of "rectstroke" the plain one.
    "/plain { mark { home a currentmatrix c invertmatrix matrix concatmatrix } stopped "
    "{ cleartomark $error /newerror false put matrix } { exch pop } ifelse } bind def end "
    "userdict /HobelCAMrectstroke { //HobelCAM begin { takes } stopped end { stop } if "
    "gsave { //HobelCAM begin thin plain end rectstroke } stopped grestore "
    "{ pop //HobelCAM begin returns end stop } if } bind put userdict /rectstroke "
    "/HobelCAMrectstroke cvx put";
const char* const kPaintsBetweenMarks =
    "userdict /HobelCAM%1 { //HobelCAM begin gives end dup null eq { pop %2 } "
    "{ //HobelCAM /begins get exec %2 //HobelCAM /ends get exec } ifelse } bind put "
    "userdict /%1 /HobelCAM%1 cvx put";
constexpr std::array kPaintsPath{std::pair{"fill", "fill"}, std::pair{"eofill", "eofill"},
                                 std::pair{"stroke", "//HobelCAM /strokes get exec"}};
// These paint the path in their operand, and do it here in the steps that the PostScript manual
// gives for them. If one fails, the state of the graphics and the operands are as before.
constexpr std::array kPaintsOperand{std::array{"ufill", "/pen null def", "fill"},
                                    std::array{"ueofill", "/pen null def", "eofill"},
                                    std::array{"ustroke", "takes", "stroke"}};
const char* const kInSteps =
    "//HobelCAM /path null put //HobelCAM /depth 0 put "
    "userdict /HobelCAM%1 { //HobelCAM begin "
    "{ %2 dup /path exch def /depth count 1 sub def } stopped dup { pop returns true } if end "
    "{ stop } if "
    "gsave { newpath uappend HobelCAM%3 } stopped grestore "
    // The path is still there if it could not be read.
    "{ //HobelCAM begin count depth lt { /path load } if returns end stop } if } "
    "bind put userdict /%1 /HobelCAM%1 cvx put";
// "bind" settles for good what an operator in a procedure means, also if the file gives its name
// to something else later, which may well use that procedure. It does so only for true operators,
// so before that the names from above are put in place of theirs. A packed procedure cannot be
// changed, and a copy takes its place.
const char* const kBindsPaints =
    "//HobelCAM begin "
    "/settled << [ /fill /eofill /stroke /ufill /ueofill /ustroke /rectstroke /bind ] "
    "{ dup 30 string cvs (HobelCAM) length 1 index length add string "
    "dup 0 (HobelCAM) putinterval dup 8 4 -1 roll putinterval cvn cvx } forall >> def "
    "/copied { currentglobal exch dup gcheck setglobal dup length array copy cvx "
    "exch setglobal } bind def "
    // Packed ones are copied, and each can be in many places: without the copies made before,
    // twenty inside each other can be a million. Such a key is slow to find, so only some are kept.
    "/most 100 def "
    // What is global cannot hold what is local.
    "/forgets { currentglobal false setglobal /copies most dict def setglobal } bind def forgets "
    // A copy takes as long as many other steps.
    "/again { copies 1 index known { copies exch get } { /left left 50 sub def dup settles "
    "readonly "
    "copies length most ge { forgets } if "
    "copies 3 -1 roll 2 index put } ifelse } bind def "
    // Many that share each other can still be billions of steps.
    "/settles { dup rcheck { /left left 2 index length sub def left 0 lt { stop } if "
    "0 1 2 index length 1 sub { 1 index 1 index get "
    "dup type /nametype eq "
    "{ dup xcheck { settled 1 index known { dup load settled 2 index get eq "
    "{ settled exch get } if } if } if } "
    // As "bind" does it: one inside may not be written afterwards, and one that may not be is
    // done. So one that contains itself comes to an end.
    // Numbers and operators cannot be asked for that.
    "{ dup type /arraytype eq { dup wcheck } { dup type /packedarraytype eq } ifelse "
    "1 index xcheck and { 2 index wcheck 1 index wcheck and { 3 copy readonly put } if "
    "dup type /packedarraytype eq { again } { settles readonly } ifelse } if } ifelse "
    "2 index 2 index get 1 index eq { pop pop } "
    "{ 2 index wcheck not { 3 -1 roll copied 3 1 roll } if 2 index 3 1 roll put } ifelse "
    "} for bind } if } bind def end "
    // If that fails, as with thousands inside each other or after too many steps, "bind" alone has
    // to do.
    "userdict /HobelCAMbind { dup type dup /arraytype eq exch /packedarraytype eq or "
    "{ dup mark exch //HobelCAM begin /left 2000000 def forgets { settles } stopped end "
    "{ cleartomark $error /newerror false put } { exch pop exch pop } ifelse } if bind } bind put "
    "userdict /bind /HobelCAMbind cvx put";

// An error if 0, 0 is no longer where it was put, or the page is turned. Both can still be done
// by calling what is replaced above under its full name. A device without pages has neither. A file
// may also end itself, without the end of a page.
const char* const kChecksPlace =
    "userdict /HobelCAMchecks { currentpagedevice /PageOffset known "
    "{ currentpagedevice /PageOffset get aload pop %2 eq exch %1 eq and } { true } ifelse "
    "currentpagedevice /Orientation known "
    "{ currentpagedevice /Orientation get dup null eq exch 0 eq or and } if "
    "not { /setpagedevice /configurationerror signalerror } if } bind put "
    "userdict /HobelCAMmagnifies { %3 dup scale } bind put "
    "userdict /quit { HobelCAMchecks systemdict /quit get exec } bind put";

// Where 0, 0 is, with the check at the end of each page. The last line is the usual answer: a page
// comes out unless the device is only given up.
const char* const kPlace = "<< /PageOffset [%1 %2] /Install /HobelCAMmagnifies load "
                           "/EndPage { HobelCAMchecks exch pop 2 ne } bind >> setpagedevice";

// Once more after the file: many never say that their page ends, or go on after an error. The
// file may have given the names used here a meaning of its own.
const char* const kAtTheEnd = "systemdict begin clear cleardictstack systemdict begin "
                              "userdict /HobelCAMchecks get exec end";

// The places of a path are whole numbers of these, in Ghostscript itself, so writing them like that
// loses nothing.
int pathStepsPerPoint(const Page& page) {
    constexpr int kStepsPerDot = 256;
    return page.resolution / int(kPointsPerInch) * kStepsPerDot;
}

QStringList argumentsFor(const Page& page, bool writesPaths) {
    QStringList arguments{
        QStringLiteral("-dSAFER"), QStringLiteral("-dBATCH"), QStringLiteral("-dNOPAUSE"),
        QStringLiteral("-q"), QStringLiteral("-sDEVICE=pdfwrite"),
        QStringLiteral("-r%1").arg(page.resolution),
        // The file may ask for another size of paper, and what is outside would be missing.
        QStringLiteral("-dFIXEDMEDIA"), QStringLiteral("-dDEVICEWIDTHPOINTS=%1").arg(page.width),
        QStringLiteral("-dDEVICEHEIGHTPOINTS=%1").arg(page.height),
        QStringLiteral("-dNoOutputFonts"), QStringLiteral("-dAutoRotatePages=/None"),
        // Otherwise it draws a form once and then repeats it, with the marks of the first place.
        // Also without marks, or the rough version might show less than what is drawn.
        QStringLiteral("-dUNROLLFORMS"),
        QStringLiteral("-dColorConversionStrategy=/LeaveColorUnchanged"),
        QStringLiteral("-sOutputFile=") + QLatin1String(kOut), QStringLiteral("-c"),
        QString::fromLatin1(kChecksPlace).arg(page.x).arg(page.y).arg(page.magnified),
        QString::fromLatin1(kPlace).arg(page.x).arg(page.y), QLatin1String(kKeepsPlace)};
    if (writesPaths)
        arguments.prepend(QStringLiteral("--permit-file-write=") + QLatin1String(kPaths));
    arguments << QString::fromLatin1(kWritesPaths)
                     .arg(QLatin1String(kPaths))
                     .arg(pathStepsPerPoint(page) * page.magnified);
    if (!writesPaths)
        arguments << QLatin1String(kWritesNoPaths);
    arguments << QLatin1String(kPlainPen);
    for (const auto& [name, paints] : kPaintsPath)
        arguments << QString::fromLatin1(kPaintsBetweenMarks)
                         .arg(QLatin1String(name), QLatin1String(paints));
    for (const auto& [name, takesPen, paints] : kPaintsOperand)
        arguments << QString::fromLatin1(kInSteps).arg(QLatin1String(name), QLatin1String(takesPen),
                                                       QLatin1String(paints));
    arguments << QLatin1String(kBindsPaints);
    arguments << QStringLiteral("-f") << QLatin1String(kIn) << QStringLiteral("-c")
              << QLatin1String(kAtTheEnd);
    return arguments;
}

// What its coordinates are rounded to, in points. It counts in dots and writes them with six
// digits, and those far out as whole and half ones.
double stepOn(const Page& page) {
    const double dot = kPointsPerInch / page.resolution;
    const double dots = double(std::max(page.width, page.height)) / dot;
    return dot * std::clamp(std::pow(10.0, std::ceil(std::log10(dots)) - 6.0), kFinestStep, 1.0);
}

// The same for the paths that are written as the PostScript has them. That counts with 24 bits,
// and rounds several times if the file turns and scales what it draws.
double pathStepOn(const Page& page) {
    constexpr double kRoundings = 4.0;
    const auto largest = double(std::max(page.width, page.height));
    return std::max(1.0 / pathStepsPerPoint(page),
                    kRoundings * largest * double(std::numeric_limits<float>::epsilon()));
}

// Around all of it, as finely as it can be.
Page pageAround(geom::Bounds bounds, double margin, double millimetresPerPoint) {
    if (bounds.empty())
        bounds.include(Vec2{});
    const double left = std::floor(bounds.min.x) - margin;
    const double bottom = std::floor(bounds.min.y) - margin;
    Page page;
    page.x = -qint64(left);
    page.y = -qint64(bottom);
    page.width = qint64(std::ceil(bounds.max.x) + margin - left);
    page.height = qint64(std::ceil(bounds.max.y) + margin - bottom);
    const double inches = double(std::max(page.width, page.height)) / kPointsPerInch;
    // The last one always fits, as nothing is further out than on the rough page.
    const auto* const fits =
        std::find_if(kResolutions.begin(), kResolutions.end() - 1,
                     [&](int resolution) { return inches * resolution <= kMostDots; });
    page.resolution = *fits;

    int times = 1;
    while (times < kLargest && 2 * times * inches * page.resolution <= kMostDots &&
           millimetresPerPoint / (times * double(pathStepsPerPoint(page))) > kFineStep)
        times *= 2;
    page.magnified = times;
    for (qint64* const size : {&page.x, &page.y, &page.width, &page.height})
        *size *= times;
    return page;
}

// The same with fewer dots, for a file that asks for more than there are, such as by a "setbbox"
// far around what it draws. Nothing if that cannot help.
std::optional<Page> coarser(Page page) {
    if (page.magnified > 1) {
        for (qint64* const size : {&page.x, &page.y, &page.width, &page.height})
            *size /= page.magnified;
        page.magnified = 1;
        return page;
    }
    for (const int resolution : {720, kResolutions.back()})
        if (resolution < page.resolution) {
            page.resolution = resolution;
            return page;
        }
    return std::nullopt;
}

} // namespace

bool looksLikePostScript(QByteArrayView file) {
    // Drivers for printers put an end of transmission in front.
    return file.startsWith("%!") || file.startsWith("\x04%!") ||
           file.startsWith("\xc5\xd0\xd3\xc6");
}

Result<qint64> convertPostScript(const doc::CommandContext& context, QByteArrayView file,
                                 double millimetresPerPoint, const PdfReader& read,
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
            std::move(pdf.value()),  {},           {double(page.x), double(page.y)},
            double(page.magnified),  stepOn(page), pathStepOn(page),
            pathStepsPerPoint(page), !writesPaths};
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
    const auto contentOf = [&](std::optional<Page> page, bool writesPaths) -> Result<PdfContent> {
        while (true) {
            const auto converted = convertedTo(*page, writesPaths);
            if (converted)
                return read(converted.value());
            page = coarser(*page);
            if (!page || !converted.error().message.contains(u"limitcheck"))
                return converted.error();
        }
    };
    const auto rough = contentOf(kRoughPage, false);
    if (!rough)
        return rough.error();
    qint64 missing = 0;
    for (const bool again : {false, true}) {
        const geom::Bounds& bounds = rough.value().bounds;
        Page page = pageAround(bounds, again ? kWideMargin : kMargin, millimetresPerPoint);
        if (!again && page.magnified > 1)
            page = pageAround(bounds, kNarrowMargin, millimetresPerPoint);
        const auto fine = contentOf(page, true);
        if (!fine)
            return fine.error();
        missing = std::max(qint64(0), rough.value().paths - fine.value().paths);
        if (missing == 0)
            break;
    }
    return missing;
}

} // namespace hobel::host
