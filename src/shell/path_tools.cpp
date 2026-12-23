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

using Asks = PathTool::Asks;
constexpr PathTool kTools[] = {
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Join..."),
     .command = "path.join",
     .asks = Asks::Number,
     .number = "gap",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Ends up to this far apart:"),
     .usual = geom::tol::kJoinGap,
     .canBeZero = true,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was joined."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There are no ends to join.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Close..."),
     .command = "path.close",
     .asks = Asks::Number,
     .number = "gap",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool",
                                "Without a line between ends up to this far apart:"),
     .usual = geom::tol::kJoinGap,
     .canBeZero = true,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was closed."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing to close.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Break Apart into &Outlines"),
     .command = "path.break-apart",
     .into = "contours",
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was broken apart."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing to break apart.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Break Apart into Lines and Curves"),
     .command = "path.break-apart",
     .into = "segments",
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was broken apart."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing to break apart.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Remove Doubled..."),
     .command = "path.remove-doubled",
     .asks = Asks::WhatIsDoubled,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was removed."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing is drawn twice.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Simplify..."),
     .command = "path.simplify",
     .asks = Asks::Number,
     .number = "tolerance",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Stay within this of the old outline:"),
     .usual = geom::tol::kJoinGap,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Nothing was simplified."),
     .nothing = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is no point to leave out.")},
    {.title = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "&Fit Arcs..."),
     .command = "path.fit-arcs",
     .asks = Asks::Number,
     .number = "tolerance",
     .label = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "Stay within this of the old outline:"),
     .usual = geom::tol::kJoinGap,
     .failed = QT_TRANSLATE_NOOP("hobel::shell::PathTool", "No arcs were fitted."),
     .nothing =
         QT_TRANSLATE_NOOP("hobel::shell::PathTool", "There is nothing that arcs could replace.")},
};

} // namespace

std::span<const PathTool> pathTools() {
    return kTools;
}

// No two commands use one name for different things, so this need not know which it was.
QString pathResult(const QJsonObject& value) {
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
        said << Say::tr("Objects from it: %1.").arg(value.value(text("ids")).toArray().size());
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
