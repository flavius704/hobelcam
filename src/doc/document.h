// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/compare.h"
#include "geom/contour.h"
#include "geom/tolerance.h"
#include "geom/transform.h"

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

// The document: Project > Sheet > Layer > Object, with the fields
// of the .hbl format (docs/hbl-format.md).
//
// Sheets, layers and objects never change once made. A version of the project shares
// everything it did not change with the version before, so an undo step is just the
// earlier version, and a failed command leaves nothing behind. To change something,
// make a changed copy and put it in place with the functions below; they copy the
// containers on the way down and share the rest.
namespace hobel::doc {

// "s1", "l3", "v128": a letter for the kind and a number. Unique in a project and
// never used again, see NextIds.
using Id = QString;

enum class IdKind { Sheet, Layer, Object };

// The largest integer the .hbl format allows, and so the largest next counter. The
// last id number is one less, so that the counter after it can still be saved.
inline constexpr std::int64_t kLastIdNumber = 9007199254740991;

// The largest width or height of a sheet in mm, shared by the commands that set one.
inline constexpr double kLargestDimension = 1e6;

// The largest coordinate, and the largest live shape dimension, in mm.
inline constexpr double kLargestCoordinate = 1e9;

// Further limits of the .hbl format, for the whole project. A project past them could not
// be saved, so commands that add objects stay inside them. A group directly on a layer is
// at depth 1.
inline constexpr int kDeepestGroup = 32;
inline constexpr std::int64_t kMostObjects = 1000000;
inline constexpr std::int64_t kMostSegments = 4000000;
inline constexpr std::int64_t kMostLayers = 65536;

// The numbers the next new ids get. They only grow: deleting something, a refused
// command or undo never gives a number back, so an id names one thing for the life of
// the project, even in a recovery journal.
struct NextIds {
    std::int64_t sheet = 1;
    std::int64_t layer = 1;
    std::int64_t object = 1;
    friend bool operator==(const NextIds&, const NextIds&) = default;
};

enum class Units { Millimetres, Inches }; // for showing lengths. Stored lengths are mm

struct Size {
    double width = 0.0;
    double height = 0.0;
    friend bool operator==(const Size&, const Size&) = default;
};

struct Colour {
    std::uint8_t red = 0, green = 0, blue = 0;
    friend bool operator==(const Colour&, const Colour&) = default;
};

// An attribute this version does not know, kept so that saving does not lose what a
// newer version wrote. A namespace declaration is one too: its namespace is
// kXmlnsNamespace, its name the prefix and its value the URI. The default one,
// xmlns="...", is never kept: names without a prefix belong to SVG in every sheet.
inline constexpr char kXmlnsNamespace[] = "http://www.w3.org/2000/xmlns/";
struct Attribute {
    QString namespaceUri;
    QString name; // without the prefix
    QString value;
    QString prefix = {}; // empty for a declaration, and without a namespace
    friend bool operator==(const Attribute&, const Attribute&) = default;
};
// In any order, each name once in its namespace. A declaration that only an attribute's own
// prefix needs may be left out.
using Attributes = std::vector<Attribute>;

// The same for a JSON member. The value stays the text it was: a number read and printed
// again may be spelled in another way or lose digits.
struct Member {
    QString name;
    QByteArray json;
    friend bool operator==(const Member&, const Member&) = default;
};
// Each name once, in the order of their UTF-8 bytes unless noted.
using Members = std::vector<Member>;

// The parameters of live shapes and text, in the local coordinates of Path::matrix.
// Angles are degrees counter-clockwise from +x.
struct RectangleShape {
    double x = 0.0, y = 0.0; // lower left corner
    double width = 0.0, height = 0.0;
    double radius = 0.0; // of the corners
    friend bool operator==(const RectangleShape&, const RectangleShape&) = default;
};
struct EllipseShape {
    double cx = 0.0, cy = 0.0, rx = 0.0, ry = 0.0;
    friend bool operator==(const EllipseShape&, const EllipseShape&) = default;
    // Whether it is a circle. Radii that were worked out may differ in the last digit.
    bool isRound() const {
        return geom::isSame(rx, ry, geom::tol::kCircleDistortion * std::max(rx, ry));
    }
};
struct PolygonShape {
    double cx = 0.0, cy = 0.0, radius = 0.0;
    int vertices = 3;
    double angle = 0.0; // of the first vertex
    friend bool operator==(const PolygonShape&, const PolygonShape&) = default;
};
struct StarShape {
    double cx = 0.0, cy = 0.0, outer = 0.0, inner = 0.0;
    int tips = 3;
    double angle = 0.0; // of the first outer tip
    friend bool operator==(const StarShape&, const StarShape&) = default;
};
// Which point of a line lies on x: positions, also for scripts written from the right.
enum class TextAlign { Left, Center, Right };
struct TextShape {
    QString text; // lines separated by LF
    QString family;
    QString style;
    int weight = 400;
    bool italic = false;
    double em = 0.0; // size of the em square in mm
    TextAlign align = TextAlign::Left;
    double letterSpacing = 0.0; // added between two letters, as a multiple of em
    double lineSpacing = 1.2;   // from one baseline to the next, as a multiple of em
    double x = 0.0, y = 0.0;    // where align puts each line, and the first baseline
    friend bool operator==(const TextShape&, const TextShape&) = default;
};
// "left", "center" and "right", as the .hbl format and the commands spell them.
QString alignName(TextAlign align);
std::optional<TextAlign> alignNamed(QStringView name);
// Of a curve, seen along its direction.
enum class CurveSide { Left, Right };
QString sideName(CurveSide side); // "left" and "right"
std::optional<CurveSide> sideNamed(QStringView name);
// One line of text whose letters stand along a curve, turned but not bent.
struct CurveTextShape {
    geom::Contour curve; // a copy of its own, of some length
    QString text = {};   // without LF
    QString family = {};
    QString style = {};
    int weight = 400;
    bool italic = false;
    double em = 0.0;
    TextAlign align = TextAlign::Left; // from the start, the middle or the end of the curve
    double letterSpacing = 0.0;
    double offset = 0.0; // along the curve in mm, in the reading direction
    // On the right the text reads against the direction of the curve.
    CurveSide side = CurveSide::Left;
    double distance = 0.0;     // in mm, from the curve to the baseline, away on that side
    Members unknownCurve = {}; // of the member "curve" of the .hbl format
    friend bool operator==(const CurveTextShape&, const CurveTextShape&) = default;
};
// Outlining is slow enough for a long text to stall the host, and nobody engraves
// a book: a mistaken call should be refused rather than hang the project.
inline constexpr qsizetype kMostTextCharacters = 10000;
// Segments of the curve that a text goes along. So that the parameters surely stay below the 1 MiB
// that the .hbl format allows them: a segment takes at most 160 bytes there, and the longest text
// 120 kB.
inline constexpr std::size_t kMostCurveSegments = 5000;
// Unicode code points, so a letter outside the BMP counts once. For valid UTF-16.
qsizetype charactersIn(const QString& text);
// A kind of a newer version, or a known kind with a value of a newer version, such as
// another align. All that can be done with it is what works on its outline and matrix.
struct UnknownShape {
    QString kind;
    // As they came, matrix included, in that order. The matrix that counts is
    // Path::matrix, if there is one.
    Members params;
    bool hasMatrix = false; // a valid one. Without it the object cannot be transformed
    friend bool operator==(const UnknownShape&, const UnknownShape&) = default;
};
// monostate: an ordinary path.
using Live = std::variant<std::monostate, RectangleShape, EllipseShape, PolygonShape, StarShape,
                          TextShape, UnknownShape, CurveTextShape>;

struct Object;
using ObjectPtr = std::shared_ptr<const Object>;

// One or more contours. For a live shape or text they are its present geometry, in
// sheet coordinates: they stay as they are when the font is missing, until an edit
// makes them again from the parameters.
struct Path {
    std::vector<geom::Contour> contours;
    Live live;
    geom::Transform matrix;    // local to sheet coordinates, for live shapes and text
    Members unknownParams;     // of a known kind, those this version does not know
    // Whether something that this version does not know may shape it.
    bool isFromNewer() const;
    friend bool operator==(const Path&, const Path&) = default;
};

struct Group {
    std::vector<ObjectPtr> children; // back to front
};

struct Object {
    Id id;
    std::variant<Path, Group> content;
    Attributes unknown;
};

struct Layer {
    Id id;
    QString name;
    Colour colour;
    bool visible = true;
    bool locked = false;
    std::vector<ObjectPtr> objects; // back to front
    Members unknown;                // of its entry in sheet.json
    Attributes unknownAttributes;   // of its group in vectors.svg
};
using LayerPtr = std::shared_ptr<const Layer>;

struct Sheet {
    Id id;
    QString name;
    Size size;
    Id activeLayer;
    std::vector<LayerPtr> layers; // bottom to top, at least one
    Members unknown;              // of sheet.json
    Attributes rootAttributes;    // of the svg element of vectors.svg
    Attributes wrapperAttributes; // of the group around its layers
};
using SheetPtr = std::shared_ptr<const Sheet>;

struct Project {
    QString name;
    Units units = Units::Millimetres;
    Size defaultSize; // of new sheets
    std::vector<SheetPtr> sheets; // tab order, at least one
    NextIds next;
    // Of the format, from the file: a newer one stays, since what it added is kept too.
    std::int64_t minorVersion = 0;
    Members unknown;         // of project.json
    Members unknownNext;     // of the counters in it
    Members unknownManifest; // of manifest.json
    // Archive entries this version does not know, by name, kept as they are.
    std::map<QString, QByteArray> extensions;
};
using ProjectPtr = std::shared_ptr<const Project>;

// Own data only: for containers, the ids of what they contain and in which order, not
// the contents. Two versions of a group with the same children in the same order are
// equal even if a child changed; the child is compared on its own.
bool sameOwnData(const Object& a, const Object& b);
bool sameOwnData(const Layer& a, const Layer& b);
bool sameOwnData(const Sheet& a, const Sheet& b);
// Sheet order included, NextIds not: they are kept in Delta::next.
bool sameOwnData(const Project& a, const Project& b);

// Everything, contents included.
bool sameContent(const Project& a, const Project& b);

// What is wrong with a project, for example a repeated id, an id at or above its
// counter or an active layer that is not on its sheet. Empty when it is sound. For
// loading files and for tests.
QStringList problems(const Project& project);

// ---- Finding things

IdKind kindOf(const Id& id); // by its letter; the id must be well formed
bool isId(const QString& text); // "v12" yes; "v0", "v012", "x1", "v" no
std::optional<std::int64_t> idNumber(const QString& text); // 12 for "v12"; none if not an id
// Another number for each id, in their ASCII order, never 0. Faster than the text where
// there are many. The id must be well formed.
std::uint64_t idKey(const Id& id);

const Sheet* findSheet(const Project& project, const Id& id);
// With the sheet it is on.
struct LayerPlace {
    const Sheet* sheet = nullptr;
    const Layer* layer = nullptr;
};
std::optional<LayerPlace> findLayer(const Project& project, const Id& id);
// With the layer it is on and the group it is in, if any.
struct ObjectPlace {
    const Sheet* sheet = nullptr;
    const Layer* layer = nullptr;
    const Object* group = nullptr; // innermost
    ObjectPtr object;
    std::size_t position = 0; // among the objects of the layer or group
};
std::optional<ObjectPlace> findObject(const Project& project, const Id& id);

// ---- Changing things
//
// Each replaces, inserts or removes one item by id, copying only the containers above
// it. False if the id, or the container to insert into, is not there.

bool replaceSheet(Project& project, SheetPtr sheet);
bool replaceLayer(Project& project, LayerPtr layer);   // keeps its objects' place
bool replaceObject(Project& project, ObjectPtr object); // the same id, the same place

// What takes the place of each object: itself changed, itself and others, or nothing.
using Replacements = QHash<Id, std::vector<ObjectPtr>>;
// Many at once, at any depth, copying each container once. All of them, or none and false if
// one is not there. What is in a replaced object is not looked at.
bool replaceObjects(Project& project, const Replacements& by);

// `into` is a layer or a group id; position is clamped to the end.
bool insertObject(Project& project, const Id& into, std::size_t position, ObjectPtr object);
// Removes a sheet, layer or object with everything in it.
bool removeItem(Project& project, const Id& id);

// ---- What changed between two versions

// A change as a list of new records: enough to make `after` from `before`, and what
// the recovery journal stores. Lists are in ASCII id order.
struct Delta {
    // Set when the project's own data changed: name, units, default size, sheet
    // order, unknown members or extensions. Its sheets count only by id.
    ProjectPtr project;
    // Created or changed. Their layers count only by id.
    std::vector<SheetPtr> sheets;
    // Created or changed. Their objects count only by id.
    std::vector<LayerPtr> layers;
    // Created or changed, which includes moved to another layer or group. For a
    // group only the ids of the children count; a changed child has its own record.
    std::vector<ObjectPtr> objects;
    // Which of the records are new, so that apply() can tell a fitting delta from
    // one applied twice.
    std::vector<Id> created;
    std::vector<Id> deleted;
    NextIds next;

    bool empty() const; // nothing but possibly NextIds
};

Delta difference(const Project& before, const Project& after);
// Null if the delta does not fit `before`: a created id that is there already, a
// changed or deleted one that is not, a record nothing lists, or an item that would
// be lost without being deleted.
std::optional<Project> apply(const Project& before, const Delta& delta);

// The ids a command result reports, each in ASCII order and in one list only.
// Project data has no id: a change to it alone gives three empty lists.
struct ChangedIds {
    std::vector<Id> created, changed, deleted;
};
ChangedIds changedIds(const Delta& delta);

} // namespace hobel::doc
