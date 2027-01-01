// SPDX-License-Identifier: EUPL-1.2
#pragma once

// Shared by the files that declare commands. Not for use outside src/doc.

#include "doc/command.h"
#include "doc/commands.h"
#include "doc/document.h"
#include "doc/session.h"
#include "geom/goes_on.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

namespace hobel::doc::detail {

// The colour of new layers when none is given.
inline constexpr Colour kDefaultLayerColour{0, 0, 0};

Error refusal(const char* code, QString message, QString hint = {}, const char* argument = "");

// A part of the work of a command, which is 0 at its start and 1 at its end.
struct Stretch {
    double from = 0.0;
    double to = 1.0;

    double at(double part) const { return geom::detail::partOfAll(from, to, part); }
    Stretch part(double begin, double end) const { return {at(begin), at(end)}; }
    // One of `count` equal parts.
    Stretch step(std::size_t index, std::size_t count) const {
        return part(double(index) / double(count), double(index + 1) / double(count));
    }
};

// Long work of one command, as parts from 0 to 1 of all of it. Once the command is cancelled,
// nothing goes on any more.
class Work {
public:
    Work(const CommandContext& context, QString message)
        : m_context(context), m_message(std::move(message)) {}
    Work(const Work&) = delete;
    Work& operator=(const Work&) = delete;

    bool goesOn(double part) {
        m_isCancelled = m_isCancelled || !m_context.goesOn(part, m_message);
        return !m_isCancelled;
    }
    // For a calculation that is one stretch of the work. Not to be kept longer than this.
    geom::GoesOn during(Stretch stretch) {
        return [this, stretch](double part) { return goesOn(stretch.at(part)); };
    }
    // Why a calculation has no result, if it is not `otherwise` that it was cancelled.
    Error failed(Error otherwise) const {
        return m_isCancelled ? CommandContext::cancelled() : std::move(otherwise);
    }
    bool isCancelled() const { return m_isCancelled; }

private:
    const CommandContext& m_context;
    QString m_message;
    bool m_isCancelled = false;
};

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

// The required selector argument "objects", and the top-level objects a selector argument
// names in document order. Refused as parseSelector() and resolve() refuse.
Field objectsField();
Result<std::vector<ObjectPlace>> chosenObjects(const CommandContext& context,
                                               const Arguments& arguments,
                                               const char* name = "objects");

// chosenObjects(), refused with locked if one of them is on a locked layer.
Result<std::vector<ObjectPlace>> editableObjects(const CommandContext& context,
                                                 const Arguments& arguments,
                                                 const char* name = "objects");

// The sheet with only the objects that the argument "objects" names, and only the layers that
// have any of them. Refused with not_found if it names none, and with wrong_sheet if one is on
// another sheet.
Result<Sheet> chosenPart(const CommandContext& context, const Arguments& arguments,
                         const Sheet& whole);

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
    // Undo keeps it, and with it any room to spare.
    if constexpr (std::is_same_v<T, Layer>)
        copy->objects.shrink_to_fit();
    return copy;
}

// The path the argument "object" names, on a layer or in a group. Refused with not_found, and
// with not_a_path for a group.
Result<ObjectPlace> namedPath(const Project& project, const Arguments& arguments);
// namedPath(), refused with locked if it is on a locked layer.
Result<ObjectPlace> editablePath(const Project& project, const Arguments& arguments);
// Of an object that is a path.
const std::vector<geom::Contour>& contoursOf(const Object& path);
// [x, y]
QJsonArray json(geom::Vec2 p);

// Every path in an object, its children's included, in drawing order.
void eachPath(const Object& object, const std::function<void(const Object&, const Path&)>& visit);

// What path.cut-leftover and path.chop-contour draw is known by the name of its layer and by its
// shape, so that a later call finds it and neither takes it for a part. Anything else that somebody
// put on such a layer is theirs.
inline constexpr QLatin1StringView kLeftoverLayer("Cut Leftover");
inline constexpr QLatin1StringView kChopLayer("Chop Contour");
// The first layer of a sheet with that name, or none.
const Layer* ownLayer(const Sheet& sheet, QLatin1StringView name);
bool isLeftoverLine(const Object& object); // one line, or two at a right angle
bool isChopLine(const Object& object);     // open, and made of lines only

// What an object adds to a project, counting it and everything in it.
struct Totals {
    std::int64_t objects = 0;
    std::int64_t segments = 0;

    bool operator==(const Totals&) const = default;
};
Totals totals(const Object& object);
Totals totals(const Project& project); // looks at every object
bool isPast(ProjectLimit limit, Totals were, Totals all);
Error pastLimit(ProjectLimit limit, Totals all, const char* argument = "");

// Refused with out_of_range, naming `argument`, if `made` more would take the project
// past kMostObjects or kMostSegments. The session checks what a command leaves behind as well.
// This is for commands that can make very much, before they do. There can be more than that
// already if somebody else wrote the project: then it can get less, and more of the other.
Result<bool> withinLimits(Totals were, Totals all, const char* argument = "");
Result<bool> roomFor(const Project& project, Totals made, const char* argument);
// The same if `added` more layers would take it past kMostLayers. Then it could not be saved.
Result<bool> roomForLayers(const Project& project, std::int64_t added, const char* argument);
// A name from a file, without what a name may not have (nameArgument()).
QString storableName(const QString& name);
// Where the layers of a sheet are by their names, the upper one of several with the same.
QHash<QString, std::size_t> layersByName(const Sheet& sheet);

// For commands that make new contours from paths, whatever they were before.

// Every path in the object, groups opened, back to front.
void collectPaths(const ObjectPtr& object, std::vector<ObjectPtr>& paths);
// Not beyond kLargestCoordinate, and numbers at all.
bool storable(geom::Vec2 p);
// Its ends and control points. A curve can still bulge out further.
bool storable(const geom::Segment& segment);
// Refused with out_of_range, naming "objects", if a contour of the new geometry of object
// `id`, or a control point of it, is beyond kLargestCoordinate.
Result<bool> storableContours(const std::vector<geom::Contour>& contours, const Id& id);
// The object with each path in it, itself included, given the contours `make` returns, as an
// ordinary path. nullopt leaves a path as it is. No contours remove it, and with it every
// group that is then empty, so the result can be null.
using PathEdit = std::function<Result<std::optional<std::vector<geom::Contour>>>(const Object&)>;
Result<ObjectPtr> withPaths(const ObjectPtr& object, const PathEdit& make);

// How many objects are handled between two questions whether a command goes on, where that takes
// about a microsecond each.
inline constexpr std::size_t kObjectsAtOnce = 20'000;

// What takes the place of each chosen object, lowest first. Itself if it did not change.
using Results = std::vector<std::vector<ObjectPtr>>;
// Puts them in, layer by layer, so that this takes no longer for many objects than for one.
// Returns the ids of what is new or changed, in document order. Asks whether the command goes on.
Result<QJsonArray> putBack(CommandContext& context, const std::vector<ObjectPlace>& places,
                           Results results);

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

// ---- Live shapes, for the commands that draw one and those that change its numbers

// The .hbl limit on polygon vertices and star tips.
inline constexpr int kMostCorners = 10000;

// The outline of a shape under its matrix, or nothing if these values do not make one. Not for a
// text, which needs fonts, nor for what has no numbers.
std::optional<geom::Contour> outlineOf(const Live& live, const geom::Transform& matrix);
// The same for a text, in commands_text.cpp. Refused as the outliners refuse, with not_a_text if it
// is none, and when the command is cancelled.
Result<std::vector<geom::Contour>> textOutline(const CommandContext& context, const Path& path,
                                               const TextOutliner& outliner,
                                               const CurveTextOutliner& curveOutliner);
// What one argument cannot say: the radius of round corners and the inner one of a star depend on
// another number. Refused with out_of_range. A radius that is the largest one but for its last
// digits becomes that, for every reader of the file.
Result<bool> fitting(RectangleShape& rectangle, const geom::Transform& matrix);
Result<bool> fitting(const StarShape& star, const geom::Transform& matrix);
// Refused naming shapeArgument: with out_of_range if the new outline of an object reaches beyond
// kLargestCoordinate, and with degenerate if rounding makes a piece of it end where it starts.
Result<bool> storableOutline(const std::vector<geom::Contour>& contours, const char* shapeArgument);

// The path "object" names, if its shape is a T: refused like editablePath(), with other_shape for
// another one, and with unknown_kind if a newer version gave it something this one does not know.
template <typename T> Result<ObjectPlace> editableShape(const Project&, const Arguments&);
// Gives it other numbers and the outline they make, which stays where it is in the drawing order.
// The matrix stays. Refused as storableOutline() refuses.
Result<QJsonObject> changeShape(CommandContext& context, const ObjectPlace& place, Live live,
                                std::vector<geom::Contour> contours, const char* shapeArgument);
// Refused with missing_argument if there is nothing but "object".
Result<bool> anyGiven(const Arguments& arguments, std::initializer_list<const char*> names);
Command shapeCommand(const char* name, const char* summary, std::vector<Field> arguments,
                     CommandHandler run, const char* details);

std::vector<Command> projectCommands();
std::vector<Command> fileCommands();
std::vector<Command> sheetCommands();
std::vector<Command> layerCommands();
std::vector<Command> drawCommands();
std::vector<Command> queryCommands();
std::vector<Command> selectionCommands();
std::vector<Command> transformCommands();
std::vector<Command> arrangeCommands();
std::vector<Command> booleanCommands();
std::vector<Command> cornerCommands();
std::vector<Command> pathCommands();
std::vector<Command> nodeCommands();
std::vector<Command> shapeNumberCommands();
Command removeDoubledCommand();
Command cutLeftoverCommand();
Command chopContourCommand();
std::vector<Command> textCommands(TextOutliner outliner);
std::vector<Command> curveTextCommands(CurveTextOutliner outliner);
Command importCommand(DrawingReader reader);
Command exportCommand(DrawingWriter writer);
std::vector<Command> clipboardCommands(const ClipParts& parts);
Command renderCommand(SheetPainter painter, FileWriter files);
Command checkCommand();
// The first kMostPerPage of them as results.
QJsonArray noteList(const std::vector<ImportNote>& notes);

} // namespace hobel::doc::detail
