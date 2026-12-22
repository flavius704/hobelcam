// SPDX-License-Identifier: EUPL-1.2
#pragma once

// Shared by the files that declare commands. Not for use outside src/doc.

#include "doc/command.h"
#include "doc/commands.h"
#include "doc/document.h"
#include "doc/session.h"

#include <QJsonArray>
#include <QJsonObject>

#include <cstdint>
#include <memory>

namespace hobel::doc::detail {

// The largest coordinate, and the largest live shape dimension, the .hbl format
// allows, in mm.
inline constexpr double kLargestCoordinate = 1e9;

// Limits the .hbl format proposes (docs/hbl-format.md, not yet settled with the
// owner). A project past them could be saved but not opened again, so commands that
// add objects stay inside them. A group directly on a layer is at depth 1.
inline constexpr int kDeepestGroup = 32;
inline constexpr std::int64_t kMostObjects = 1000000;
inline constexpr std::int64_t kMostSegments = 4000000;

// The colour of new layers when none is given.
inline constexpr Colour kDefaultLayerColour{0, 0, 0};

Error refusal(const char* code, QString message, QString hint = {}, const char* argument = "");

Command declare(const char* name, const char* summary, Command::Effect effect,
                std::vector<Field> arguments, std::vector<Field> results, CommandHandler run);

// The sheet or layer an Id argument names. Refused with "not_found", which also
// covers an id of another kind.
Result<const Sheet*> sheetArgument(const Project& project, const Arguments& arguments,
                                   const char* name);
Result<LayerPlace> layerArgument(const Project& project, const Arguments& arguments,
                                 const char* name);

// A name for a sheet or a layer. The .hbl format allows any Unicode string without
// NUL; an empty name is refused too, since nobody can tell it from a missing one in
// a list. Refused with "invalid_format".
Result<QString> nameArgument(const Arguments& arguments, const char* name);

// A position among `count` places, 0 to count - 1. Refused with "out_of_range": the
// registry only knows that it is not negative.
Result<std::size_t> positionArgument(const Arguments& arguments, const char* name,
                                     std::size_t count);

// "Sheet 3": the stem and the smallest number from 1 up that no name in `taken` has.
QString freeName(const QString& stem, const QStringList& taken);

QString colourText(Colour colour); // "#RRGGBB", upper case as the .hbl format writes it
Colour colourFrom(const QString& text); // text that passed the registry's check
QJsonArray sizeJson(Size size);
Size sizeArgument(const Arguments& arguments, const char* name);
// The declaration of a sheet size argument with the .hbl limits.
Field sizeField(const char* name, const char* summary);

// A new layer with the given name and colour and nothing on it.
Result<LayerPtr> newLayer(CommandContext& context, QString name, Colour colour);

// The required selector argument "objects", and the top-level objects it names in
// document order. Refused as parseSelector() and resolve() refuse.
Field objectsField();
Result<std::vector<ObjectPlace>> chosenObjects(const CommandContext& context,
                                               const Arguments& arguments);

// chosenObjects(), refused with locked if one of them is on a locked layer.
Result<std::vector<ObjectPlace>> editableObjects(const CommandContext& context,
                                                 const Arguments& arguments);

// The object with every contour mapped by `transform`, a live shape or text with the
// transform in its matrix. Refused with degenerate if the transform has no inverse
// or a contour would shrink to a point, and with out_of_range if a coordinate would
// pass kLargestCoordinate. Errors name the argument "objects".
Result<ObjectPtr> transformedObject(const Object& object, const geom::Transform& transform);

// Puts copies[i] directly above places[i], in their order. The places are top-level
// objects in document order, as chosenObjects() gives them.
void insertAbove(Project& project, const std::vector<ObjectPlace>& places,
                 std::vector<std::vector<ObjectPtr>> copies);

// A changed copy of an item, ready for replaceSheet() or replaceLayer().
template <typename T, typename Edit> std::shared_ptr<const T> edited(const T& item, Edit edit) {
    auto copy = std::make_shared<T>(item);
    edit(*copy);
    return copy;
}

// What an object adds to a project, counting it and everything in it.
struct Totals {
    std::int64_t objects = 0;
    std::int64_t segments = 0;
};
Totals totals(const Object& object);

// Refused with out_of_range, naming `argument`, if `made` more would take the project
// past kMostObjects or kMostSegments.
Result<bool> roomFor(const Project& project, Totals made, const char* argument);

// 0 for a path, and for a group one more than its deepest child.
int groupDepth(const Object& object);

// The same object with new ids for it and everything in it, taken from the context.
Result<ObjectPtr> copyWithNewIds(CommandContext& context, const Object& object);

// ---- Lists that are returned page by page

// The protocol's page size for id lists, used for every page here.
inline constexpr qint64 kMostPerPage = 1024;

// Adds the arguments "offset" and "limit".
std::vector<Field> withPaging(std::vector<Field> arguments);
// "total", "offset" and the items.
std::vector<Field> pageResults(Field items);

struct Page {
    std::size_t begin = 0;
    std::size_t end = 0;
};
// The part of `total` items the paging arguments ask for. An offset equal to the
// total gives an empty last page, as in the protocol.
Result<Page> pageOf(const Arguments& arguments, std::size_t total);
QJsonObject pageJson(const Page& page, std::size_t total, const char* name, QJsonArray items);

// For the draw commands, which all take the target as "on" and return "id".
Command drawCommand(const char* name, const char* summary, std::vector<Field> arguments,
                    CommandHandler run, const char* details);
// The layer "on" names, or the active layer of the sheet it names. Refused if it is
// locked.
Result<const Layer*> targetLayer(const Project& project, const Arguments& arguments);
// Puts a new object with this path on top of that layer. Refused with out_of_range,
// naming shapeArgument, if it reaches beyond kLargestCoordinate.
Result<QJsonObject> putOnTop(CommandContext& context, const Arguments& arguments, Path path,
                             const char* shapeArgument);

std::vector<Command> projectCommands();
std::vector<Command> sheetCommands();
std::vector<Command> layerCommands();
std::vector<Command> drawCommands();
std::vector<Command> queryCommands();
std::vector<Command> selectionCommands();
std::vector<Command> transformCommands();
std::vector<Command> arrangeCommands();
std::vector<Command> textCommands(TextOutliner outliner);

} // namespace hobel::doc::detail
