// SPDX-License-Identifier: EUPL-1.2
#include "shell/path_tools.h"

#include "geom/compare.h"
#include "geom/tolerance.h"
#include "shell/number_text.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStringList>

#include <iterator>

namespace hobel::shell {
namespace {

QString text(const char* latin1) {
    return QString::fromLatin1(latin1);
}

struct Say {
    Q_DECLARE_TR_FUNCTIONS(hobel::shell::PathTool)
};

using Kind = PathField::Kind;
using Range = PathField::Range;
using Unit = PathField::Unit;
using Selects = PathTool::Selects;
using Clicks = PathTool::Clicks;

constexpr PathField kJoinGap[] = {
    {.kind = Kind::Number,
     .name = "number",
     .argument = "gap",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Ends up to this far apart:"),
     .range = Range::NotNegative,
     .usual = geom::tol::kJoinGap}};
// Not remembered: one line on two layers is often meant, to engrave and to cut.
constexpr PathField kDoubled[] = {
    {.kind = Kind::Flag,
     .name = "wholeOnly",
     .argument = "whole_only",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Only &whole outlines"),
     .tip = QT_TRANSLATE_NOOP(
         "hobel::shell::PathTool",
         "Outlines that run along others for a part of their length stay as they are."),
     .isRemembered = false},
    {.kind = Kind::Flag,
     .name = "acrossLayers",
     .argument = "across_layers",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Between layers too"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                              "Otherwise only what is on the same layer is compared."),
     .isRemembered = false},
};
constexpr PathField kLeftover[] = {
    {.kind = Kind::Number,
     .name = "number",
     .argument = "distance",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Safe distance:"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                              "The line comes no nearer than this to anything on the sheet."),
     .range = Range::NotNegative,
     .usual = 20.0},
    {.kind = Kind::Flag,
     .name = "allowCorner",
     .argument = "allow_corner",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Allow &L-shape"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                              "The line may turn once, if that keeps a larger rectangle.")},
};
constexpr PathField kChop[] = {
    {.kind = Kind::Whole,
     .name = "perX",
     .argument = "per_x",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Lines per X:"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                              "Side by side, each from the lower edge of the sheet to the upper "
                              "one. Two make three columns."),
     .unit = Unit::None,
     .range = Range::Between,
     .least = 0.0,
     .most = 100.0,
     .usual = 2.0},
    {.kind = Kind::Whole,
     .name = "perY",
     .argument = "per_y",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Lines per Y:"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                              "One above the other, each from the left edge of the sheet to the "
                              "right one. One makes two rows."),
     .unit = Unit::None,
     .range = Range::Between,
     .least = 0.0,
     .most = 100.0,
     .usual = 1.0},
    {.kind = Kind::Number,
     .name = "number",
     .argument = "clearance",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Safe tolerance:"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                              "No line comes nearer than this to any part. Parts can move a "
                              "little when they are cut free, so take more than the cutter is "
                              "wide."),
     .range = Range::NotNegative,
     .usual = 10.0},
};
constexpr PathField kTolerance[] = {
    {.kind = Kind::Number,
     .name = "number",
     .argument = "tolerance",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Stay within this of the old outline:"),
     .range = Range::Positive,
     .usual = geom::tol::kJoinGap}};
constexpr PathTool kPathTools[] = {
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "By &Coincident Nodes..."),
     .command = "path.join",
     .fixed = "{\"with\":\"move\"}",
     .fields = kJoinGap,
     .selects = Selects::WhatIsLeft,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was joined."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There are no ends to join."),
     .menu = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Join")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "By &Moving Endpoints"),
     .command = "path.join",
     .fixed = "{\"nearest\":true,\"with\":\"move\"}",
     .selects = Selects::WhatIsLeft,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was joined."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There are no ends to join."),
     .menu = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Join")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "With a &Line"),
     .command = "path.join",
     .fixed = "{\"nearest\":true,\"with\":\"line\"}",
     .selects = Selects::WhatIsLeft,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was joined."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There are no ends to join."),
     .menu = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Join")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "With a &Smooth Line"),
     .command = "path.join",
     .fixed = "{\"nearest\":true,\"with\":\"curve\"}",
     .selects = Selects::WhatIsLeft,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was joined."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There are no ends to join."),
     .menu = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Join")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "By &Coincident Nodes..."),
     .command = "path.close",
     .fixed = "{\"with\":\"none\"}",
     .fields = kJoinGap,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was closed."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing to close."),
     .menu = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Close")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "By &Moving Endpoints"),
     .command = "path.close",
     .fixed = "{\"with\":\"move\"}",
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was closed."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing to close."),
     .menu = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Close")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "With a &Line"),
     .command = "path.close",
     .fixed = "{\"with\":\"line\"}",
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was closed."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing to close."),
     .menu = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Close")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "With a &Smooth Line"),
     .command = "path.close",
     .fixed = "{\"with\":\"curve\"}",
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was closed."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing to close."),
     .menu = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Close")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Break Apart into &Outlines"),
     .command = "path.break-apart",
     .fixed = "{\"into\":\"contours\"}",
     .selects = Selects::PiecesToo,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was broken apart."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing to break apart."),
     .made = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Objects from it: %1.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Break Apart into Lines and Curves"),
     .command = "path.break-apart",
     .fixed = "{\"into\":\"segments\"}",
     .selects = Selects::PiecesToo,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was broken apart."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing to break apart."),
     .made = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Objects from it: %1.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Remove Doubled..."),
     .command = "path.remove-doubled",
     .fields = kDoubled,
     .selects = Selects::WhatIsLeft,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was removed."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing is drawn twice.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Simplify..."),
     .command = "path.simplify",
     .fields = kTolerance,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was simplified."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is no point to leave out.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Fit Arcs..."),
     .command = "path.fit-arcs",
     .fields = kTolerance,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "No arcs were fitted."),
     .nothing =
         QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing that arcs could replace.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Cut Lefto&ver..."),
     .command = "path.cut-leftover",
     .fields = kLeftover,
     .selects = Selects::OnlyWhatIsNew,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "No line was drawn."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                                  "No line keeps this distance and leaves a rectangle."),
     .isAboutSheet = true},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "C&hop Contour..."),
     .command = "path.chop-contour",
     .fields = kChop,
     .selects = Selects::OnlyWhatIsNew,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "No lines were drawn."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There are no lines to draw."),
     .isAboutSheet = true},
};

constexpr PathChoice kCutters[] = {
    {kTopmost, QT_TRANSLATE_NOOP("hobel::shell::PathTool", "The topmost of them")},
    {kAllButLowest, QT_TRANSLATE_NOOP("hobel::shell::PathTool", "All but the lowest")},
};
constexpr PathField kSubtract[] = {
    {.kind = Kind::Choice,
     .name = "cutters",
     .argument = "cutters",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "What cuts the others:"),
     .choices = kCutters,
     .isRemembered = false},
    {.kind = Kind::Flag,
     .name = "keepCutters",
     .argument = "keep_cutters",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Keep what cuts"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Otherwise it is removed afterwards."),
     .isRemembered = false},
};
constexpr PathChoice kOffsetSides[] = {
    {"outwards", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Outwards")},
    {"inwards", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Inwards")},
    {"both", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Both sides")},
};
constexpr PathChoice kOffsetCorners[] = {
    {"round", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Round")},
    {"sharp", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Sharp")},
    {"bevel", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Bevelled")},
};
constexpr PathChoice kOffsetLines[] = {
    {"left", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Line on the left")},
    {"right", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Line on the right")},
    {"both", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Lines on both sides")},
    {"outline", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Outline around")},
};
constexpr PathChoice kOffsetEnds[] = {
    {"round", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Round")},
    {"flat", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Flat")},
};
constexpr PathField kOffset[] = {
    {.kind = Kind::Number,
     .name = "number",
     .argument = "distance",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Distance:"),
     .range = Range::Positive,
     .usual = 5.0},
    {.kind = Kind::Choice,
     .name = "side",
     .argument = "side",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Side:"),
     .choices = kOffsetSides},
    {.kind = Kind::Choice,
     .name = "corners",
     .argument = "corners",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Corners:"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                              "Of outer corners on the way out and inner ones on the way in."),
     .choices = kOffsetCorners},
    {.kind = Kind::Choice,
     .name = "lines",
     .argument = "lines",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Open lines:"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                              "What open contours get. Left and right are seen from their start."),
     .choices = kOffsetLines},
    {.kind = Kind::Choice,
     .name = "ends",
     .argument = "ends",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Ends:"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Of the outline around open lines."),
     .choices = kOffsetEnds},
};
constexpr PathField kRadius[] = {{.kind = Kind::Number,
                                  .name = "number",
                                  .argument = "radius",
                                  .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Radius:"),
                                  .range = Range::Positive,
                                  .usual = 5.0}};
constexpr PathField kBevel[] = {
    {.kind = Kind::Number,
     .name = "number",
     .argument = "distance",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "From the corner:"),
     .range = Range::Positive,
     .usual = 5.0}};
constexpr PathChoice kSides[] = {
    {"nesting", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Around parts and in their holes")},
    {"inside", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Inside each outline")},
    {"outside", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Outside each outline")},
};
constexpr PathChoice kEdges[] = {
    {"longer", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "The longer edge")},
    {"shorter", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "The shorter edge")},
    {"horizontal", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "The horizontal edge")},
    {"vertical", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "The vertical edge")},
};
constexpr PathField kDogbone[] = {
    {.kind = Kind::Number,
     .name = "number",
     .argument = "radius",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Radius of the cutter:"),
     .range = Range::Positive,
     .usual = 3.0},
    {.kind = Kind::Number,
     .name = "clearance",
     .argument = "clearance",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Added to it:"),
     .range = Range::NotNegative,
     .usual = 0.0},
    {.kind = Kind::Choice,
     .name = "side",
     .argument = "side",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Where it cuts:"),
     .choices = kSides},
};
constexpr PathField kTBone[] = {
    {.kind = Kind::Number,
     .name = "number",
     .argument = "radius",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Radius of the cutter:"),
     .range = Range::Positive,
     .usual = 3.0},
    {.kind = Kind::Number,
     .name = "clearance",
     .argument = "clearance",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Added to it:"),
     .range = Range::NotNegative,
     .usual = 0.0},
    {.kind = Kind::Choice,
     .name = "side",
     .argument = "side",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Where it cuts:"),
     .choices = kSides},
    {.kind = Kind::Choice,
     .name = "edge",
     .argument = "edge",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Along:"),
     .choices = kEdges},
};
constexpr PathTool kShapeTools[] = {
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Unite"),
     .command = "boolean.union",
     .selects = Selects::WhatIsLeft,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was united."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing to unite."),
     .made = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "They are one path now.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Subtract..."),
     .command = "boolean.subtract",
     .fields = kSubtract,
     .selects = Selects::WhatIsLeft,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was cut."),
     .nothing =
         QT_TRANSLATE_NOOP("hobel::shell::PathTool", "What cuts does not reach the others.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Intersect"),
     .command = "boolean.intersect",
     .selects = Selects::WhatIsLeft,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was changed."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing in common."),
     .made = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "They are one path now.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Offset..."),
     .command = "path.offset",
     .fields = kOffset,
     .selects = Selects::OnlyWhatIsNew,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "No outline was drawn."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing is left at this distance."),
     .made = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "New outlines: %1.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Round Corners..."),
     .command = "corner.fillet",
     .fields = kRadius,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "No corner was rounded."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is no corner to round."),
     .clicks = Clicks::Corner},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Bevel Corners..."),
     .command = "corner.chamfer",
     .fields = kBevel,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "No corner was bevelled."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is no corner to bevel."),
     .clicks = Clicks::Corner},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Dogbones..."),
     .command = "corner.dogbone",
     .fields = kDogbone,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "No corner was cut out."),
     .nothing =
         QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is no corner that the cutter leaves."),
     .clicks = Clicks::Corner},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&T-Bones..."),
     .command = "corner.t-bone",
     .fields = kTBone,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "No corner was cut out."),
     .nothing =
         QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is no corner that the cutter leaves."),
     .clicks = Clicks::Sides},
};

// ---- Transform

constexpr PathField kRotate[] = {
    {.kind = Kind::Number,
     .name = "number",
     .argument = "angle",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Angle:"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                              "Counter-clockwise. An angle below 0 is clockwise."),
     .unit = Unit::Degrees,
     .range = Range::Between,
     .least = -360.0,
     .most = 360.0,
     .usual = 45.0},
};
constexpr PathField kScale[] = {
    {.kind = Kind::Number,
     .name = "number",
     .argument = "x",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Width:"),
     .unit = Unit::Percent,
     .range = Range::Positive,
     .usual = 100.0,
     .isRemembered = false},
    {.kind = Kind::Number,
     .name = "height",
     .argument = "y",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Height:"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "The same as the width if it is left out."),
     .unit = Unit::Percent,
     .range = Range::Positive,
     .isRemembered = false,
     .isOptional = true},
};
constexpr PathField kSlant[] = {
    {.kind = Kind::Number,
     .name = "number",
     .argument = "x",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Vertical lines, to the right:"),
     .unit = Unit::Degrees,
     .range = Range::Between,
     .least = -85.0,
     .most = 85.0,
     .usual = 15.0},
    {.kind = Kind::Number,
     .name = "upwards",
     .argument = "y",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Horizontal lines, upwards:"),
     .unit = Unit::Degrees,
     .range = Range::Between,
     .least = -85.0,
     .most = 85.0,
     .usual = 0.0},
};
constexpr PathChoice kLinedUp[] = {
    {"left", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Left edges")},
    {"centre-x", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Centres, from left to right")},
    {"right", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Right edges")},
    {"bottom", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Lower edges")},
    {"centre-y", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Centres, from bottom to top")},
    {"top", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Upper edges")},
};
constexpr PathChoice kLineUpWith[] = {
    {"together", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "The box around all of them")},
    {"sheet", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "The sheet")},
};
constexpr PathField kAlign[] = {
    {.kind = Kind::Choice,
     .name = "edge",
     .argument = "edge",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Line up:"),
     .choices = kLinedUp},
    {.kind = Kind::Choice,
     .name = "to",
     .argument = "to",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "With:"),
     .choices = kLineUpWith},
};
constexpr PathChoice kAxes[] = {
    {"x", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "From left to right")},
    {"y", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "From bottom to top")},
};
constexpr PathChoice kEvenly[] = {
    {"centres", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Centres")},
    {"gaps", QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Gaps")},
};
constexpr PathField kDistribute[] = {
    {.kind = Kind::Choice,
     .name = "axis",
     .argument = "axis",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Direction:"),
     .choices = kAxes},
    {.kind = Kind::Choice,
     .name = "by",
     .argument = "by",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Space evenly:"),
     .choices = kEvenly},
};
constexpr PathTool kTransformTools[] = {
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Rotate..."),
     .command = "transform.rotate",
     .fields = kRotate,
     .measures = true,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was turned."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing changes at this angle.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Rotate a Quarter to the &Left"),
     .command = "transform.rotate",
     .fixed = "{\"angle\":90}",
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was turned."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing changes."),
     .keys = "Ctrl+L"},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Rotate a Quarter to the Ri&ght"),
     .command = "transform.rotate",
     .fixed = "{\"angle\":-90}",
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was turned."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing changes."),
     .keys = "Ctrl+R"},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Mirror Left and Rig&ht"),
     .command = "transform.mirror",
     .fixed = "{\"angle\":90}",
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was mirrored."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing changes.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Mirror &Top and Bottom"),
     .command = "transform.mirror",
     .fixed = "{\"angle\":0}",
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was mirrored."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing changes.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Scale..."),
     .command = "transform.scale",
     .fields = kScale,
     .measures = true,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was scaled."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing changes at this size.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Sla&nt..."),
     .command = "transform.skew",
     .fields = kSlant,
     .measures = true,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was slanted."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing changes at these angles.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Align..."),
     .command = "transform.align",
     .fields = kAlign,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was moved."),
     .nothing =
         QT_TRANSLATE_NOOP("hobel::shell::PathTool", "They are lined up like this already.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Centre on Sheet"),
     .command = "transform.align",
     .fixed = "{\"edge\":\"centre\",\"to\":\"sheet\",\"as\":\"group\"}",
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was moved."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "It is in the middle already."),
     .keys = "F9"},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Distribute..."),
     .command = "transform.distribute",
     .fields = kDistribute,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was moved."),
     .nothing =
         QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                           "Nothing has to move. The first and the last stay, so it takes three.")},
};

// ---- Arrange

constexpr PathField kGrid[] = {
    {.kind = Kind::Whole,
     .name = "columns",
     .argument = "columns",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Columns:"),
     .unit = Unit::None,
     .range = Range::Between,
     .least = 1.0,
     .most = 10001.0,
     .usual = 2.0},
    {.kind = Kind::Whole,
     .name = "rows",
     .argument = "rows",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Rows:"),
     .unit = Unit::None,
     .range = Range::Between,
     .least = 1.0,
     .most = 10001.0,
     .usual = 1.0},
    {.kind = Kind::Number,
     .name = "right",
     .argument = "spacing",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "One to the next, to the right:"),
     .range = Range::Any,
     .usual = 100.0,
     .part = PathField::Part::X},
    {.kind = Kind::Number,
     .name = "up",
     .argument = "spacing",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Upwards:"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                              "From one copy to the next. Below 0 is to the left or downwards."),
     .range = Range::Any,
     .usual = 100.0,
     .part = PathField::Part::Y},
};
constexpr PathField kCircle[] = {
    {.kind = Kind::Whole,
     .name = "count",
     .argument = "count",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "How many, with the first:"),
     .unit = Unit::None,
     .range = Range::Between,
     .least = 2.0,
     .most = 10001.0,
     .usual = 6.0},
    {.kind = Kind::Number,
     .name = "centreX",
     .argument = "centre",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Centre, from the left:"),
     .range = Range::Any,
     .usual = 0.0,
     .part = PathField::Part::X},
    {.kind = Kind::Number,
     .name = "centreY",
     .argument = "centre",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "From the bottom:"),
     .range = Range::Any,
     .usual = 0.0,
     .part = PathField::Part::Y},
    {.kind = Kind::Number,
     .name = "step",
     .argument = "step",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Angle between them:"),
     .tip =
         QT_TRANSLATE_NOOP("hobel::shell::PathTool", "They share a full turn if it is left out."),
     .unit = Unit::Degrees,
     .range = Range::Between,
     .least = -360.0,
     .most = 360.0,
     .isRemembered = false,
     .isOptional = true},
    {.kind = Kind::Flag,
     .name = "turn",
     .argument = "turn",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "T&urn them too"),
     .usual = 1.0},
};
constexpr PathTool kArrangeTools[] = {
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Duplicate"),
     .command = "arrange.copy",
     .fixed = "{\"by\":[10,10]}",
     .selects = Selects::OnlyWhatIsNew,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was copied."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing to copy."),
     .made = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "New objects: %1."),
     .keys = "Ctrl+D"},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Copies in a Gr&id..."),
     .command = "transform.array",
     .fixed = "{\"kind\":\"grid\"}",
     .fields = kGrid,
     .selects = Selects::PiecesToo,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was copied."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                                  "One column and one row are what is there already."),
     .made = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "New objects: %1.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Copies in a &Circle..."),
     .command = "transform.array",
     .fixed = "{\"kind\":\"circle\"}",
     .fields = kCircle,
     .selects = Selects::PiecesToo,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was copied."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing to copy."),
     .made = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "New objects: %1.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Group"),
     .command = "arrange.group",
     .selects = Selects::OnlyWhatIsNew,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was grouped."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing to group."),
     .made = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "They are one group now."),
     .keys = "Ctrl+G"},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Ungroup"),
     .command = "arrange.ungroup",
     .selects = Selects::OnlyWhatIsNew,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was ungrouped."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing in the group."),
     .made = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Objects from it: %1."),
     .keys = "Ctrl+Shift+G"},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Turn into &Paths"),
     .command = "arrange.convert-to-path",
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was changed."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "They are paths already.")},
};

// A preview of a tool that measures is a batch of the command and this.
constexpr const char* kMeasure = "query.bounds";

} // namespace

QString toolText(const char* source) {
    return QCoreApplication::translate("hobel::shell::PathTool", source);
}

bool fits(double value, const PathField& field) {
    if (field.kind == Kind::Whole && !geom::isExactly(value, std::floor(value)))
        return false;
    switch (field.range) {
    case Range::NotNegative:
        return value >= 0.0;
    case Range::Positive:
        return geom::isSomething(value);
    case Range::Between:
        return value >= field.least && value <= field.most;
    case Range::Any:
        break;
    }
    return true;
}

QString whatItNeeds(const PathField& field) {
    switch (field.range) {
    case Range::NotNegative:
        return Say::tr("This needs a number that is not below 0.");
    case Range::Positive:
        return Say::tr("This needs a number above 0.");
    case Range::Between:
        return (field.kind == Kind::Whole ? Say::tr("This needs a whole number from %1 to %2.")
                                          : Say::tr("This needs a number from %1 to %2."))
            .arg(numberText(field.least), numberText(field.most));
    case Range::Any:
        break;
    }
    return Say::tr("This needs a number.");
}

QString unitOf(const PathField& field) {
    if (field.kind != Kind::Number)
        return {};
    switch (field.unit) {
    case Unit::Millimetres:
        return Say::tr("mm");
    case Unit::Degrees:
        return Say::tr("\u00b0");
    case Unit::Percent:
        return Say::tr("%");
    case Unit::None:
        break;
    }
    return {};
}

std::span<const PathTool> pathTools() {
    return kPathTools;
}

std::span<const PathTool> shapeTools() {
    return kShapeTools;
}

std::span<const PathTool> transformTools() {
    return kTransformTools;
}

std::span<const PathTool> arrangeTools() {
    return kArrangeTools;
}

QJsonObject fixedArguments(const PathTool& tool) {
    return QJsonDocument::fromJson(QByteArray(tool.fixed)).object();
}

PathPreview pathPreview(const PathTool& tool, const QJsonObject& args) {
    if (!tool.measures)
        return {text(tool.command), args};
    const auto step = [](const char* name, const QJsonObject& given) {
        return QJsonObject{{text("name"), text(name)}, {text("args"), given}};
    };
    const QJsonObject all{{text("objects"), args.value(text("objects"))}};
    return {text("project.batch"),
            {{text("steps"), QJsonArray{step(tool.command, args), step(kMeasure, all)}}}};
}

QJsonObject previewed(const PathTool& tool, QJsonObject result) {
    if (!tool.measures)
        return result;
    const QJsonArray steps = result.value(text("value")).toObject()[text("results")].toArray();
    QJsonObject value = steps.at(0).toObject();
    value.insert(text("bounds"), steps.at(1));
    result.insert(text("value"), value);
    return result;
}

QString leftOutText(int count) {
    return count == 0
               ? QString()
               : QCoreApplication::translate("hobel::shell::PathTool",
                                             "Left out, as their layer is hidden or locked: %1.")
                     .arg(count);
}

std::optional<QJsonObject> pathArguments(QJsonObject chosen, const std::vector<doc::Id>& objects) {
    const auto list = [](auto from, auto to) { return QStringList(from, to).join(u' '); };
    const QString cutters = chosen.value(text("cutters")).toString();
    auto cut = objects.end();
    if (!cutters.isEmpty()) {
        if (objects.size() < 2)
            return std::nullopt;
        cut = cutters == QLatin1String(kTopmost) ? objects.end() - 1 : objects.begin() + 1;
        chosen.insert(text("cutters"), list(cut, objects.end()));
    }
    chosen.insert(text("objects"), list(objects.begin(), cut));
    return chosen;
}

std::optional<QJsonObject> toolArguments(const PathTool& tool, QJsonObject chosen,
                                         const std::vector<doc::Id>& about) {
    if (!tool.isAboutSheet)
        return pathArguments(std::move(chosen), about);
    if (about.size() != 1)
        return std::nullopt;
    chosen.insert(text("sheet"), about.front());
    return chosen;
}

namespace {

// Empty if a corner in the line would keep no more, or is allowed.
QString withCorner(const QJsonObject& value) {
    const QJsonArray sides = value.value(text("with_corner")).toArray();
    if (sides.size() != 2)
        return {};
    return Say::tr("An L-shaped line would keep %1 \u00d7 %2 mm.")
        .arg(lengthText(sides[0].toDouble()), lengthText(sides[1].toDouble()));
}

QString leftoverResult(const QJsonObject& value) {
    QStringList said;
    if (const QJsonArray kept = value.value(text("kept")).toArray(); kept.size() == 2)
        said << Say::tr("Leftover up to the line: %1 \u00d7 %2 mm.")
                    .arg(lengthText(kept[0].toDouble()), lengthText(kept[1].toDouble()));
    if (value.contains(text("chopped")))
        said << Say::tr("Lines of Chop Contour lead into it. Use Chop Contour again, and they end "
                        "at it.");
    const QString more = withCorner(value);
    if (value.contains(text("removed"))) {
        if (value.value(text("all_free")).toBool())
            said << Say::tr("Nothing has to be cut off any more, so the earlier line goes.");
        else if (more.isEmpty())
            said << Say::tr("No leftover is possible any more, so the earlier line goes.");
        else
            said << Say::tr("No straight line is possible any more, so the earlier line goes.");
    }
    if (!more.isEmpty())
        said << more;
    return said.join(u' ');
}

QString chopResult(const QJsonObject& value) {
    const auto number = [&](const char* name) { return value.value(text(name)).toInteger(); };
    if (number("lines") == 0)
        return number("removed") > 0 ? Say::tr("The earlier lines go.") : QString();
    if (value.value(text("ids")).toArray().isEmpty()) {
        const QString none = Say::tr("The parts leave no room for a line.");
        return number("removed") > 0 ? none + u' ' + Say::tr("The earlier lines go.") : none;
    }
    QStringList said{Say::tr("Lines: %1.").arg(number("lines"))};
    if (number("interrupted") > 0)
        said << Say::tr("Lines that stop at a part, where the waste may still hang together: %1.")
                    .arg(number("interrupted"));
    if (value.contains(text("leftover")))
        said << Say::tr("The rectangle of Cut Leftover stays whole.");
    return said.join(u' ');
}

// How many ids there are, also if the list came cut short.
qint64 listed(const QJsonObject& value, const char* name) {
    const QJsonValue total = value.value(text(name) + text("_total"));
    return total.isDouble() ? total.toInteger() : value.value(text(name)).toArray().size();
}

} // namespace

QString pathNothing(const PathTool& tool, const QJsonObject& value) {
    if (value.value(text("all_free")).toBool())
        return Say::tr("Nothing is drawn on this sheet, so there is nothing to cut off.");
    if (value.value(text("lines")).toInteger() > 0 && value.value(text("ids")).toArray().isEmpty())
        return chopResult(value);
    if (value.value(text("lines")).toInteger() > 0)
        return Say::tr("The lines are there already.") + u' ' + chopResult(value);
    if (value.contains(text("kept")))
        return Say::tr("The line is there already.") + u' ' + leftoverResult(value);
    if (const QString more = withCorner(value); !more.isEmpty())
        return Say::tr("No straight line keeps this distance and leaves a rectangle.") + u' ' +
               more;
    return Say::tr(tool.nothing);
}

// With the few differences below no two commands use one name for different things, so this need
// not know which it was.
QString pathResult(const PathTool& tool, const QJsonObject& result) {
    const QJsonObject value = result.value(text("value")).toObject();
    if (value.contains(text("bounds"))) {
        const QJsonValue bounds = value.value(text("bounds"));
        if (result.value(text("changed")).toArray().isEmpty())
            return {};
        const auto side = [&](int i) {
            return lengthText(bounds[text("max")][i].toDouble() -
                              bounds[text("min")][i].toDouble());
        };
        return Say::tr("Together they will measure %1 \u00d7 %2 mm.").arg(side(0), side(1));
    }
    const auto made = [&](qsizetype count) {
        const QString sentence = Say::tr(tool.made);
        return sentence.contains(text("%1")) ? sentence.arg(count) : sentence;
    };
    const auto number = [&](const char* name) { return value.value(text(name)).toInteger(); };
    if (value.contains(text("all_free")))
        return leftoverResult(value);
    if (value.contains(text("open_near")))
        return chopResult(value);
    if (value.contains(text("id")))
        return made(1);
    if (value.contains(text("converted")))
        return number("converted") > 0
                   ? Say::tr("Shapes and texts made into paths: %1.").arg(number("converted"))
                   : QString();
    if (value.contains(text("treated")))
        return number("treated") > 0 ? Say::tr("Corners changed: %1.").arg(number("treated"))
                                     : QString();
    if (value.contains(text("cut"))) {
        QStringList cut;
        if (number("cut") > 0)
            cut << Say::tr("Objects cut: %1.").arg(number("cut"));
        if (number("removed") > 0)
            cut << Say::tr("Objects of which nothing is left: %1.").arg(number("removed"));
        return cut.join(u' ');
    }
    if (value.value(text("ids")).toArray().isEmpty() &&
        value.value(text("gone")).toArray().isEmpty())
        return {};
    QStringList said;
    const auto count = [&](const char* name, const QString& sentence, bool evenNone = false) {
        const QJsonValue found = value.value(text(name));
        if (found.isDouble() && (evenNone || found.toInteger() > 0))
            said << sentence.arg(found.toInteger());
    };
    count("joined", Say::tr("Pairs of ends joined: %1."));
    count("closed", Say::tr("Outlines closed: %1."));
    count("open", Say::tr("Outlines that are open: %1."), true);
    count("removed", Say::tr("Outlines removed: %1."));
    count("shortened", Say::tr("Outlines shortened: %1."));
    count("opened", Say::tr("Of these, no longer closed: %1."));
    if (const QJsonValue length = value.value(text("length")); length.isDouble())
        said << Say::tr("Less to cut: %1 mm.").arg(lengthText(length.toDouble()));
    if (const QJsonValue before = value.value(text("before")); before.isDouble())
        said << Say::tr("Lines and curves: %1 before, %2 after.")
                    .arg(before.toInteger())
                    .arg(value.value(text("after")).toInteger());
    if (said.isEmpty() && tool.made)
        said << made(listed(value, "ids"));
    return said.join(u' ');
}

QString pathLeft(const QJsonObject& value) {
    struct Reason {
        const char* name;
        const char* sentence;
    };
    static constexpr Reason kReasons[] = {
        {"several_ends", QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                                           "Places left alone, as more than two ends meet: %1.")},
        {"equally_near",
         QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                           "Left apart, as an end has two others equally near: %1.")},
        {"doubled",
         QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                           "Places left alone, as a line seems to be drawn twice: %1. Remove what "
                           "is doubled first.")},
        {"straight", QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                                       "Left open, as they would enclose nothing: %1.")},
        {"too_far", QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                                      "Left open, as their ends are further apart: %1.")},
        {"no_curve",
         QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                           "Left as they are, as no smooth curve leads from one end to the "
                           "other: %1.")},
        {"edge_too_short", QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                                             "Corners left alone, as an edge is too short: %1.")},
        {"cuts_contour",
         QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                           "Corners left alone, as the cut would meet another part, or the outline "
                           "crosses itself there: %1.")},
        {"no_fit", QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                                     "Corners left alone, as no such arc fits: %1.")},
        {"not_right_angle",
         QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                           "Corners left alone, as they are not at a right angle: %1.")},
        {"unclear_side", QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                                           "Outlines left alone, as others cross them: %1.")},
    };
    const QJsonArray skipped = value.value(text("skipped")).toArray();
    qint64 counts[std::size(kReasons)] = {};
    qint64 rest = value.value(text("skipped_total")).toInteger();
    for (const QJsonValue& each : skipped)
        for (std::size_t i = 0; i < std::size(kReasons); ++i)
            if (each[text("reason")].toString() == QLatin1String(kReasons[i].name)) {
                ++counts[i];
                --rest;
            }
    QStringList said;
    for (std::size_t i = 0; i < std::size(kReasons); ++i)
        if (counts[i] > 0)
            said << Say::tr(kReasons[i].sentence).arg(counts[i]);
    // The host names only the first ones.
    if (rest > 0)
        said << Say::tr("Left as they were besides these: %1.").arg(rest);
    if (const qint64 hidden = value.value(text("hidden")).toInteger(); hidden > 0)
        said << Say::tr("Objects on hidden layers, which do not count: %1.").arg(hidden);
    if (const qint64 open = value.value(text("open_near")).toInteger(); open > 0)
        said << Say::tr("Open outlines that a line crosses or comes too near to, as only closed "
                        "ones are parts: %1.")
                    .arg(open);
    if (const qint64 unseen = value.value(text("unseen")).toInteger(); unseen > 0)
        said << Say::tr("Objects on the hidden layer of the line, which count: %1.").arg(unseen);
    if (const qint64 none = listed(value, "vanished"); none > 0)
        said << Say::tr("Too narrow for this distance: %1.").arg(none);
    return said.join(u' ');
}

std::vector<geom::Vec2> pathPlaces(const QJsonObject& value) {
    std::vector<geom::Vec2> places;
    for (const char* list : {"skipped", "cuts"})
        for (const QJsonValue& each : value.value(text(list)).toArray())
            if (const QJsonArray at = each[text("at")].toArray(); at.size() == 2)
                places.push_back({at[0].toDouble(), at[1].toDouble()});
    return places;
}

} // namespace hobel::shell
