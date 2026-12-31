// SPDX-License-Identifier: EUPL-1.2
#include "hobel/ghostscript.h"

#include "geom/bounds.h"
#include "geom/compare.h"
#include "io/pdf_read.h"

#include <QDir>
#include <QFileInfo>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string_view>
#include <utility>

namespace hobel::host {
namespace {

using doc::Error;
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
// If there is still less, the rough version may only show what lies just outside of a clip, as it
// rounds to whole points. So it is made once more on this page of 50 m, which has room for finer
// dots and still for lines that a pen moves.
constexpr double kWidestMargin = 70000.0;
// A file whose units are metres makes much of the steps. Such a drawing is made larger instead of
// taking more dots. In millimetres, and at most so many times.
constexpr double kFineStep = 1e-4;
// Around such a drawing. PostScript counts with 24 bits, and a wide margin would take most of them.
// So where it is has to be known better than from the rough version, which needs one more.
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
    "[ 2 index /Install get /stopped cvx /HobelCAMmagnifies cvx 3 1 roll "
    "/HobelCAMends cvx ] cvx put } if "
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
// The cell of a pattern is painted by the same operators, but not where it is seen: its places are
// those of the cell. It has no marks and no bounds. `elsewhere` tells how many are being painted.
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
    "/elsewhere 0 def "
    // As whole numbers, because cvs gives a real only six digits.
    "/number { %2 mul round cvi digits cvs w ( ) w } bind def "
    "/xy { exch number number } bind def "
    // Leaves the name of the mark, or null. With the plain matrix of the page the places come as
    // they are wanted. By way of the scale of the file they would lose digits.
    "/gives { gsave mark { elsewhere 0 gt { stop } if home setmatrix out fileposition "
    "{ (m ) w xy } { (l ) w xy } { (c ) w 6 2 roll 4 2 roll xy xy xy } { (h ) w } pathforall "
    "(e\n) w name 9 10 getinterval cvs length 9 add name 0 3 -1 roll getinterval cvn } stopped "
    "{ cleartomark $error /newerror false put null } { exch pop } ifelse grestore } bind def "
    "/begins { [ exch /BMC systemdict /pdfmark get exec } bind def "
    "/ends { [ /EMC systemdict /pdfmark get exec } bind def end put";
// The rough version is only there for its bounds. It draws the same way, but gives no marks. What
// is smaller than a dot does not come out at all, so the bounds of each path are written instead,
// as far as it is not clipped, if they are not within those before. Many programs first paint all
// of the page white, whatever size it has. That is no drawing, and io::readPdf() leaves it out too.
//
// An "n" stands where the next page of the PDF begins. A page has come out if Ghostscript counts
// more of them than before, by however many, as it counts the copies too. That and the bounds are
// kept where "restore" does not reach, as many files have one after each page.
//
// A letter that is only measured is painted without a page.
const char* const kWritesBounds =
    "userdict /HobelCAM get begin "
    "/least { 2 copy gt { exch } if pop } bind def "
    "/greatest { 2 copy lt { exch } if pop } bind def "
    "/at { dup b least /b exch def t greatest /t exch def "
    "dup l least /l exch def r greatest /r exch def } bind def "
    // "pathbbox" may tell a box that the file has set, far around what is drawn.
    "/measures { /l 1e9 def /b 1e9 def /r -1e9 def /t -1e9 def "
    "{ at } { at } { at at at } { } pathforall "
    "home setmatrix clippath pathbbox t least /t exch def r least /r exch def "
    "b greatest /b exch def l greatest /l exch def "
    "gsave initclip clippath pathbbox grestore "
    "t sub abs 1 gt exch r sub abs 1 gt or exch b sub abs 1 gt or exch l sub abs 1 gt or "
    // What is smaller than a dot can lie beside a clip that goes around it, as both are rounded.
    "l r 1 add le and b t 1 add le and { isSeen { "
    "pages /L 2 copy get l r least least put pages /B 2 copy get b t least least put "
    "pages /R 2 copy get l r greatest greatest put pages /T 2 copy get b t greatest greatest put "
    "[ l r least floor b t least floor l r greatest ceiling b t greatest ceiling ] "
    "{ cvi digits cvs w ( ) w } forall (\n) w } if } if } bind def "
    // Asking for the device takes longer than all the rest, so that is done for new places only.
    "/isSeen { currentpagedevice length 0 ne } bind def "
    "/starts { pages /ended get { isSeen { turns pages /ended false put } if } if } bind def "
    // Takes the matrix that the path is read with.
    "/compares { starts setmatrix "
    "pathbbox pages /T get gt exch pages /R get "
    "gt or exch pages /B get lt or exch pages /L get lt or { measures } if } bind def "
    "/counts { home compares } bind def "
    // Takes everything away down to `pages`. A mark would not do, as a procedure of the file can
    // leave marks of its own.
    "/clears { { dup type /dicttype eq { pages eq { exit } if } { pop } ifelse } loop } bind def "
    "/tries { gsave pages exch stopped { $error /newerror false put } if clears grestore } "
    "bind def "
    // What a procedure of a font paints while its letter is only measured, in a much larger size,
    // is not in the drawing.
    "/isMeasuring false def "
    "/gives { elsewhere 0 le isMeasuring not and { { counts } tries } if null } bind def "
    "/anew { pages /L 1e9 put pages /B 1e9 put pages /R -1e9 put pages /T -1e9 put } bind def "
    "currentglobal true setglobal /pages 6 dict def setglobal "
    "pages /last 0 put pages /ended false put anew "
    "/turns { currentpagedevice /PageCount 2 copy known { get dup pages /last get eq { pop } "
    "{ pages /last 3 -1 roll put (n\n) w anew } ifelse } "
    "{ pop pop } ifelse } bind def end";
// A page ends. In a part of its own, as Ghostscript takes no command of more than 2048 characters.
const char* const kEndsPages =
    "userdict /HobelCAMchecks [ userdict /HobelCAMchecks get /exec cvx "
    "{ //HobelCAM begin mark { turns } stopped "
    "{ cleartomark $error /newerror false put } { pop } ifelse pages /ended true put end } "
    "/exec cvx ] cvx put "
    // A file can also set the end of its pages past what is replaced here.
    "userdict /HobelCAMshowpage { systemdict /showpage get exec "
    "//HobelCAM /pages get /ended true put } bind put userdict /showpage /HobelCAMshowpage cvx put "
    "userdict /HobelCAMcopypage { systemdict /copypage get exec "
    "//HobelCAM /pages get /ended true put } bind put userdict /copypage /HobelCAMcopypage cvx put";
// The letters of a font do not come by the operators above, and small ones have no dots. So their
// outlines are measured too, before they are painted. Letters that the file draws itself, those of
// type 3 and by the procedure of a CIDFont, do come by. Blanks count for nothing.
//
// Measuring takes long, and is only for letters that begin or end outside of what is known. Such
// small ones do not reach far from there. The letters of "show" are in line, so it is enough to
// look at both ends. Where a file spreads them out, each can be anywhere.
//
// The outline of a dot can come down to a single point here, and would then be taken for a blank.
// So outlines are made a thousand times as large around the place of the letter, and read with a
// matrix that takes that back. Those that get too large for Ghostscript are looked at as they are.
//
// A letter of type 3 in a font made of several is drawn by a procedure of the file, also to find
// out its width, and that can give anything a name. So none may run while the names used here are
// on top. The dictionary of the file is there twice then, for one that says "end" too often.
// Letters are measured while others are gone through, so each level has a number of dictionaries of
// its own.
const char* const kMeasuresLetters =
    "userdict /HobelCAM get begin "
    "/level 0 def /depths 8 dict def "
    "/without { end //HobelCAM /level 2 copy get 1 add put "
    "//HobelCAM /depths get //HobelCAM /level get countdictstack put currentdict begin stopped "
    "countdictstack //HobelCAM /depths get //HobelCAM /level get get sub "
    "dup 0 gt { { end } repeat } { pop } ifelse //HobelCAM /level 2 copy get 1 sub put "
    "//HobelCAM begin { stop } if } bind def "
    "/outlined { currentpoint 2 copy transform /dy exch def /dx exch def "
    "newpath translate larger dup scale 0 0 moveto { false charpath } without /isBlank true def "
    "{ pop pop } { pop pop /isBlank false def } { 6 { pop } repeat /isBlank false def } { } "
    "pathforall isBlank not { home [ larger 0 0 larger 1 larger sub dup dx mul exch dy mul ] "
    "matrix concatmatrix compares } if } bind def "
    "/fails { /larger exch def gsave pages exch { exec outlined } stopped /hasFailed exch def "
    "clears grestore hasFailed dup { $error /newerror false put } if } bind def "
    // An outline that may not be read still has a place.
    "/measured { dup 1000 fails { 1 fails { currentpoint newpath moveto 0 0 rlineto counts } if } "
    "{ pop } ifelse } bind def "
    // What a letter of type 3 paints while it is only measured can come by here once more.
    "/looks { isMeasuring { pop } { /isMeasuring true def tries "
    "//HobelCAM /isMeasuring false put } ifelse } bind def "
    "/isLetter { elsewhere 0 le currentfont /FontType get dup 3 ne exch 10 ne and and } bind def "
    // The matrix of a font can move its letters away from their place.
    "/isNew { starts currentfont /FontMatrix get dup 4 get exch 5 get "
    "3 -1 roll add 3 1 roll add exch transform home itransform "
    "dup pages /T get gt exch pages /B get lt or exch "
    "dup pages /R get gt exch pages /L get lt or or } bind def "
    "/keepsText { /text exch cvlit def } bind def "
    "/letters { keepsText { isLetter { currentpoint isNew { true } "
    "{ text { stringwidth } without currentpoint 3 -1 roll add 3 1 roll add exch isNew } ifelse "
    "{ { text } measured } if } if } looks } bind def "
    "/one 1 string def /letter { one 0 code put one } bind def end";
// The same for a letter by its name. Its outline comes by a code that stands for it.
const char* const kMeasuresNamed =
    "userdict /HobelCAM get begin "
    "/named [ 256 { /.notdef } repeat ] def /recodedFont null def "
    "/recoded { currentfont recodedFont ne { /recodedAs currentfont dup length dict begin "
    "{ 1 index /FID eq { pop pop } { def } ifelse } forall /Encoding named def currentdict end "
    "/HobelCAMnamed exch definefont def /HobelCAMnamed undefinefont /recodedFont currentfont def } "
    "if "
    "named 32 glyphName put recodedAs setfont ( ) } bind def "
    "/glyph { isMeasuring { pop } { /glyphName exch def { isLetter { currentpoint isNew "
    "{ { recoded } measured } if } if } looks } ifelse } bind def end";
// The same for letters that a file spreads out.
const char* const kMeasuresSpread =
    "userdict /HobelCAM get begin "
    // Takes a procedure that keeps the operands, and one that tells from them how far it is from a
    // letter to the next. "cshow" knows the letters of all kinds of fonts, and their widths.
    "/walks { isMeasuring { pop pop } { /step exch def /below count 2 sub def stopped "
    "{ count below sub { pop } repeat $error /newerror false put } "
    "{ { isLetter { currentpoint /y exch def /x exch def /nth 0 def "
    "{ //HobelCAM begin /wy exch def /wx exch def /code exch def "
    "x y isNew { { x y moveto { letter } measured } tries } if "
    "step y add /y exch def x add /x exch def /nth nth 1 add def end } text { cshow } without } if "
    "} looks } "
    "ifelse } ifelse } bind def "
    "/spread { /ay exch def /ax exch def } bind def "
    "/special { /char exch def /cy exch def /cx exch def } bind def "
    // In fonts made of several, "cshow" tells only the lower half of a code.
    "/ifSpecial { code char 255 and eq { cy add exch cx add exch } if } bind def "
    // They can also come as numbers in binary form.
    "/keeps { dup type /stringtype eq { token { exch pop } { stop } ifelse } if /steps exch cvlit "
    "def "
    "keepsText } bind def "
    // The procedure of "kshow" can move to anywhere, and show letters of its own. The code of the
    // next letter is kept beside it, as there can be another "kshow" in it.
    "/follows { { 2 copy keepsText pop } { stop } walks "
    "count 2 ge { dup type /stringtype eq 2 index type dup /arraytype eq exch "
    "/packedarraytype eq or and { exch dup xcheck { currentglobal false setglobal exch "
    "[ 1 array dup /HobelCAMkeeps cvx 5 -1 roll /exec cvx 4 -1 roll /HobelCAMnext cvx ] cvx "
    "exch setglobal } if exch } if } if } bind def "
    "/next { isMeasuring { pop } { 0 get /code exch def { isLetter { currentpoint isNew "
    "{ { letter } measured } if } if } looks } ifelse } bind def "
    // Where the font itself can send letters away from the line of the others, or away and back,
    // it takes more than a look at both ends.
    "/strays { dup /Metrics known 1 index /Metrics2 known or 1 index /CDevProc known or "
    "{ pop true } { dup /FontType get 0 eq "
    "{ false exch /FDepVector get { dup /FontMatrix get dup 4 get 0 ne exch 5 get 0 ne or "
    "exch strays or or } forall } { pop false } ifelse } ifelse } bind def "
    "/seenFont null def /line { currentfont seenFont ne { /isStraying false def "
    "{ /isStraying currentfont strays def } tries /seenFont currentfont def } if "
    "isStraying { { dup keepsText } { wx wy } walks pop } { letters } ifelse } bind def "
    "end userdict /HobelCAMkeeps { 0 2 index put } bind put "
    "userdict /HobelCAMnext { //HobelCAM begin next end } bind put";
// What can fail for want of an operand comes before the names used here are on top.
const char* const kPaintsLetters =
    "userdict /HobelCAM%1 { %3 //HobelCAM begin %2 end %1 } bind put "
    "userdict /%1 /HobelCAM%1 cvx put";
constexpr std::array kShowsLetters{
    std::pair{"show", "line"},
    std::pair{"ashow", "{ 3 copy keepsText spread } { wx ax add wy ay add } walks"},
    std::pair{"widthshow", "{ 4 copy keepsText special } { wx wy ifSpecial } walks"},
    std::pair{"awidthshow", "{ 6 copy keepsText spread special } "
                            "{ wx ax add wy ay add ifSpecial } walks"},
    std::pair{"kshow", "follows"},
    std::pair{"xshow", "{ 2 copy keeps } { steps nth get 0 } walks"},
    std::pair{"yshow", "{ 2 copy keeps } { 0 steps nth get } walks"},
    std::pair{"xyshow", "{ 2 copy keeps } "
                        "{ steps nth 2 mul get steps nth 2 mul 1 add get } walks"},
    std::pair{"glyphshow", "glyph"}};
constexpr bool takesOne(std::string_view name) {
    return name == "show" || name == "glyphshow";
}
// Ghostscript clips what a letter of type 3 paints to the box that it gives, and forgets there that
// the matrix of the font can move the letter, or that of a font made of several, which the letter
// cannot ask for its matrix. Without a box nothing is clipped. A letter with a box for two ways of
// writing has two widths, and for the second way a place of its own too, which is forgotten in the
// same way. So that one never keeps its box.
//
// Known limit: a procedure that takes the operator out of systemdict, or makes that the current
// dictionary, gets past this, and what Ghostscript clips of its letter is missing.
const char* const kUnboxesLetters =
    "userdict /HobelCAMstays { currentfont /FontMatrix get dup 4 get 0 eq exch 5 get 0 eq "
    "and currentfont rootfont eq and } bind put "
    "userdict /HobelCAMsetcachedevice { HobelCAMstays "
    "{ setcachedevice } { 4 { pop } repeat setcharwidth } ifelse } bind put "
    "userdict /setcachedevice /HobelCAMsetcachedevice cvx put "
    "userdict /HobelCAMsetcachedevice2 { "
    "rootfont /WMode 2 copy known { get } { pop pop 0 } ifelse 1 eq "
    "{ neg exch neg exch translate 8 2 roll 6 { pop } repeat setcharwidth } "
    "{ HobelCAMstays { setcachedevice2 } { 8 { pop } repeat setcharwidth } ifelse } "
    "ifelse } bind put "
    "userdict /setcachedevice2 /HobelCAMsetcachedevice2 cvx put";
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
// The pattern is a copy in any case, so what is changed here is one too.
const char* const kMarksCells =
    "userdict /HobelCAMmakepattern { 1 index type /dicttype eq "
    "{ 1 index dup rcheck { /PaintProc known } { pop false } ifelse } { false } ifelse "
    "{ exch currentglobal exch dup gcheck setglobal dup length dict copy "
    "dup /PaintProc [ 2 index /PaintProc get /HobelCAMcell cvx ] cvx put "
    "exch setglobal exch } if makepattern } bind put "
    "userdict /HobelCAMcell { //HobelCAM /elsewhere 2 copy get 1 add put stopped "
    "//HobelCAM /elsewhere 2 copy get 1 sub put { stop } if } bind put "
    "userdict /makepattern /HobelCAMmakepattern cvx put";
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
    "/settled << [ /fill /eofill /stroke /ufill /ueofill /ustroke /rectstroke "
    "/makepattern /bind /showpage /copypage /show /ashow /widthshow /awidthshow /kshow /xshow "
    "/yshow /xyshow "
    "/glyphshow /setcachedevice /setcachedevice2 ] "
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
//
// In the same way it can take away what makes the page larger, and then that is the error. It can
// also give back what it was given, even several times. So that this counts once, the depth is kept
// while the page is set up.
const char* const kChecksPlace =
    "userdict /HobelCAMchecks { currentpagedevice /PageOffset known "
    "{ currentpagedevice /PageOffset get aload pop %2 eq exch %1 eq and } { true } ifelse "
    "currentpagedevice /Orientation known "
    "{ currentpagedevice /Orientation get dup null eq exch 0 eq or and } if "
    "not { /setpagedevice /configurationerror signalerror } if "
    "%3 1 ne { currentpagedevice /Install known "
    "{ currentpagedevice /Install get HobelCAMfinds } { false } ifelse "
    "not { /HobelCAMmagnifies /configurationerror signalerror } if } if } bind put "
    "userdict /HobelCAMfinds { dup type dup /arraytype eq exch /packedarraytype eq or "
    "{ dup rcheck { false exch { HobelCAMfinds or } forall } { pop false } ifelse } "
    "{ /HobelCAMmagnifies eq } ifelse } bind put "
    "userdict /HobelCAMdepth 0 put "
    "userdict /HobelCAMmagnifies { userdict /HobelCAMdepth get dup 0 eq { %3 dup scale } if "
    "userdict /HobelCAMdepth 3 -1 roll 1 add put } bind put "
    "userdict /HobelCAMends { userdict /HobelCAMdepth 2 copy get 1 sub put { stop } if } bind put "
    "userdict /quit { HobelCAMchecks systemdict /quit get exec } bind put";

// Where 0, 0 is, with the check at the end of each page. The last line is the usual answer: a page
// comes out unless the device is only given up.
const char* const kPlace = "<< /PageOffset [%1 %2] "
                           "/Install { HobelCAMmagnifies false HobelCAMends } bind "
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
    arguments.prepend(QStringLiteral("--permit-file-write=") + QLatin1String(kPaths));
    arguments << QString::fromLatin1(kWritesPaths)
                     .arg(QLatin1String(kPaths))
                     .arg(pathStepsPerPoint(page) * page.magnified);
    if (!writesPaths) {
        arguments << QLatin1String(kWritesBounds) << QLatin1String(kEndsPages)
                  << QLatin1String(kMeasuresLetters) << QLatin1String(kMeasuresNamed)
                  << QLatin1String(kMeasuresSpread);
        for (const auto& [name, measures] : kShowsLetters)
            arguments << QString::fromLatin1(kPaintsLetters)
                             .arg(QLatin1String(name), QLatin1String(measures),
                                  QLatin1String(takesOne(name) ? "dup" : ""));
    }
    arguments << QLatin1String(kPlainPen) << QLatin1String(kMarksCells)
              << QLatin1String(kUnboxesLetters);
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

// The same for the paths that are written as the PostScript has them. That counts with 24 bits, and
// rounds several times if the file turns and scales what it draws. What is far from 0, 0 of the
// file was rounded there too, however small the page is.
double pathStepOn(const Page& page) {
    constexpr double kRoundings = 4.0;
    const auto size = double(std::max(page.width, page.height));
    const auto farthest =
        float(std::max({std::abs(page.x), std::abs(page.y), std::abs(page.width - page.x),
                        std::abs(page.height - page.y)}));
    const float next = std::nextafter(farthest, std::numeric_limits<float>::max());
    return std::max({1.0 / pathStepsPerPoint(page),
                     kRoundings * size * double(std::numeric_limits<float>::epsilon()),
                     double(next - farthest)});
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

// The rough version with finer dots. They come from making the drawing larger. The resolution
// stays, so that nothing is lost, or drawn otherwise by the file, that only the final one leaves
// out.
Page closerRoughPage(const geom::Bounds& bounds) {
    Page page = pageAround(bounds, kWidestMargin, 0.0);
    const int times = page.resolution / kRoughPage.resolution;
    page.resolution = kRoughPage.resolution;
    page.magnified *= times;
    for (qint64* const size : {&page.x, &page.y, &page.width, &page.height})
        *size *= times;
    return page;
}

// The bounds that kWritesBounds wrote for this page, the first one being 1.
geom::Bounds writtenBounds(const QByteArray& written, qint64 page) {
    geom::Bounds bounds;
    qint64 now = 1;
    const QList<QByteArray> lines = written.split('\n');
    for (const QByteArray& line : lines) {
        if (line == "n")
            ++now;
        const QList<QByteArray> numbers = line.simplified().split(' ');
        if (now != page || numbers.size() != 4)
            continue;
        bounds.include(Vec2{numbers[0].toDouble(), numbers[1].toDouble()});
        bounds.include(Vec2{numbers[2].toDouble(), numbers[3].toDouble()});
    }
    return bounds;
}

qint64 whole(const PdfContent& content) {
    return content.paths - content.clipped;
}

// How many paths a final version surely lacks. The rough one also has what lies just outside of a
// clip, and with its rounding one that is cut by a hair can seem whole. So fewer have to be there
// both of those that are whole and of all.
qint64 missingIn(const PdfContent& fine, const PdfContent& rough) {
    return std::max(qint64(0), std::min(whole(rough) - whole(fine), rough.paths - fine.paths));
}

// The same page with fewer dots, for a file that asks for more than there are, such as by a
// "setbbox" far around what it draws. Nothing if that cannot help.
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
                                 double millimetresPerPoint, qint64 wanted, const PdfReader& read,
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
        if (written.size() > 0) {
            auto paths = folder.take(ghostscript(), QLatin1String(kPaths), mostBytes);
            if (!paths)
                return paths.error();
            converted.paths = std::move(paths.value());
        }
        return converted;
    };
    const auto contentOf = [&](std::optional<Page> page, bool writesPaths) -> Result<PdfContent> {
        while (true) {
            auto converted = convertedTo(*page, writesPaths);
            if (converted) {
                ConvertedPostScript pages = converted.value();
                geom::Bounds painted;
                if (!writesPaths)
                    painted = writtenBounds(std::exchange(pages.paths, {}), wanted);
                const auto found = read(pages);
                if (!found)
                    return found.error();
                PdfContent content = found.value();
                content.bounds.include(painted);
                return content;
            }
            // The drawing has come through without being made larger. So if it is refused now, that
            // is the cause, and not always with words of kChecksPlace.
            const Error& error = converted.error();
            const bool canHelp = error.message.contains(u"limitcheck") ||
                                 (page->magnified > 1 && error.code == u"converter_failed");
            page = coarser(*page);
            if (!page || !canHelp)
                return converted.error();
        }
    };
    const auto rough = contentOf(kRoughPage, false);
    if (!rough)
        return rough.error();
    geom::Bounds bounds = rough.value().bounds;
    PdfContent expected = rough.value();
    double margin = kMargin;
    if (pageAround(bounds, margin, millimetresPerPoint).magnified > 1) {
        // In a unit as large as that, what is drawn is as small as the dots of the rough version.
        const auto closer = contentOf(pageAround(bounds, margin, 0.0), false);
        if (!closer)
            return closer.error();
        if (whole(closer.value()) >= whole(expected)) {
            bounds = closer.value().bounds;
            expected = closer.value();
        } else {
            bounds.include(closer.value().bounds);
        }
        margin = kNarrowMargin;
    }
    qint64 missing = 0;
    for (const double around : {margin, kWideMargin}) {
        const auto fine = contentOf(pageAround(bounds, around, millimetresPerPoint), true);
        if (!fine)
            return fine.error();
        const qint64 now = missingIn(fine.value(), expected);
        missing = geom::isExactly(around, margin) ? now : std::min(missing, now);
        if (missing == 0)
            break;
        if (geom::isExactly(around, margin))
            continue;
        const auto closer = contentOf(closerRoughPage(bounds), false);
        if (closer)
            missing = std::min(missing, missingIn(fine.value(), closer.value()));
        else if (closer.error().code == u"cancelled")
            return closer.error();
    }
    return missing;
}

} // namespace hobel::host
