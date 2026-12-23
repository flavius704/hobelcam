// SPDX-License-Identifier: EUPL-1.2
#include "shell/path_tools.h"

#include "geom/tolerance.h"
#include "shell/number_text.h"

#include <QCoreApplication>
#include <QJsonArray>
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
using Selects = PathTool::Selects;

constexpr PathField kJoinGap[] = {
    {.kind = Kind::Number,
     .name = "number",
     .argument = "gap",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Ends up to this far apart:"),
     .range = Range::NotNegative,
     .usual = geom::tol::kJoinGap}};
constexpr PathField kCloseGap[] = {
    {.kind = Kind::Number,
     .name = "number",
     .argument = "gap",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                                "Without a line between ends up to this far apart:"),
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
constexpr PathField kTolerance[] = {
    {.kind = Kind::Number,
     .name = "number",
     .argument = "tolerance",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Stay within this of the old outline:"),
     .range = Range::Positive,
     .usual = geom::tol::kJoinGap}};
constexpr PathTool kPathTools[] = {
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Join..."),
     .command = "path.join",
     .fields = kJoinGap,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was joined."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There are no ends to join.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Close..."),
     .command = "path.close",
     .fields = kCloseGap,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was closed."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing to close.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Break Apart into &Outlines"),
     .command = "path.break-apart",
     .into = "contours",
     .selects = Selects::PiecesToo,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was broken apart."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing to break apart.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Break Apart into Lines and Curves"),
     .command = "path.break-apart",
     .into = "segments",
     .selects = Selects::PiecesToo,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was broken apart."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing to break apart.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Remove Doubled..."),
     .command = "path.remove-doubled",
     .fields = kDoubled,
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
constexpr PathField kOffset[] = {
    {.kind = Kind::Number,
     .name = "number",
     .argument = "distance",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Distance:"),
     .tip = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "A distance below 0 is inwards."),
     .range = Range::Any,
     .usual = 5.0}};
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
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was united."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing to unite.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Subtract..."),
     .command = "boolean.subtract",
     .fields = kSubtract,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was cut."),
     .nothing =
         QT_TRANSLATE_NOOP("hobel::shell::PathTool", "What cuts does not reach the others.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Intersect"),
     .command = "boolean.intersect",
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was changed."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing in common.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Offset..."),
     .command = "path.offset",
     .fields = kOffset,
     .selects = Selects::OnlyWhatIsNew,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "No outline was drawn."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing is left at this distance.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Round Corners..."),
     .command = "corner.fillet",
     .fields = kRadius,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "No corner was rounded."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is no corner to round.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Bevel Corners..."),
     .command = "corner.chamfer",
     .fields = kBevel,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "No corner was bevelled."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is no corner to bevel.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Dogbones..."),
     .command = "corner.dogbone",
     .fields = kDogbone,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "No corner was cut out."),
     .nothing =
         QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is no corner that the cutter leaves.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&T-Bones..."),
     .command = "corner.t-bone",
     .fields = kTBone,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "No corner was cut out."),
     .nothing =
         QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is no corner that the cutter leaves.")},
};

} // namespace

std::span<const PathTool> pathTools() {
    return kPathTools;
}

std::span<const PathTool> shapeTools() {
    return kShapeTools;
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

// With the few differences below no two commands use one name for different things, so this need
// not know which it was.
QString pathResult(const QJsonObject& value) {
    const auto number = [&](const char* name) { return value.value(text(name)).toInteger(); };
    if (value.contains(text("id")))
        return Say::tr("They are one path now.");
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
    if (said.isEmpty())
        said << (value.contains(text("vanished")) ? Say::tr("New outlines: %1.")
                                                  : Say::tr("Objects from it: %1."))
                    .arg(value.value(text("ids")).toArray().size());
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
        {"doubled",
         QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                           "Places left alone, as a line seems to be drawn twice: %1. Remove what "
                           "is doubled first.")},
        {"straight", QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                                       "Left open, as they would enclose nothing: %1.")},
        {"edge_too_short", QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                                             "Corners left alone, as an edge is too short: %1.")},
        {"cuts_contour",
         QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                           "Corners left alone, as the cut would meet another part: %1.")},
        {"no_fit", QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                                     "Corners left alone, as no such arc fits: %1.")},
        {"cubic_edge", QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                                         "Corners left alone, as a free curve ends there: %1.")},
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
    if (const auto none = value.value(text("vanished")).toArray().size(); none > 0)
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
