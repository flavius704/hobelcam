// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"
#include "geom/vec2.h"
#include "io/zip.h"

#include <QString>
#include <QStringView>

#include <functional>
#include <optional>

// What the reader and the writer of .hbl files must agree on. docs/hbl-format.md defines
// all of it.
namespace hobel::io {

inline constexpr char kMimetype[] = "application/x-hobelcam";
inline constexpr int kMajorVersion = 1;

inline constexpr char kSvgNamespace[] = "http://www.w3.org/2000/svg";
inline constexpr char kHobelNamespace[] = "urn:hobelcam:1";
inline constexpr char kInkscapeNamespace[] = "http://www.inkscape.org/namespaces/inkscape";
// Pixels of SVG in a millimetre, 96 / 25.4. On the clipboard the drawing is scaled with this and
// has no viewBox: Inkscape does not look at the viewBox of what it pastes and would take the
// numbers for pixels. The coordinates stay millimetres.
inline constexpr char kClipScale[] = "3.7795275590551181";
inline constexpr char kXmlNamespace[] = "http://www.w3.org/XML/1998/namespace";

inline constexpr char kMimetypeEntry[] = "mimetype";
inline constexpr char kManifestEntry[] = "manifest.json";
inline constexpr char kProjectEntry[] = "project.json";
inline constexpr char kPreviewEntry[] = "preview.png";
QString sheetEntry(const doc::Id& sheet);   // "sheets/s1/sheet.json"
QString vectorsEntry(const doc::Id& sheet); // "sheets/s1/vectors.svg"

inline constexpr qint64 kMostSheets = 1024;
inline constexpr qint64 kMostAttributes = 128;                // of an element
inline constexpr qint64 kLargestAttribute = qint64(16) << 20; // in bytes, escaped
inline constexpr qint64 kLargestParameters = qint64(1) << 20; // h:params, the same
inline constexpr qint64 kLargestPreview = qint64(8) << 20;
// The limits of the container, with the smaller ones for the entries above.
ZipLimits hblLimits();

// Errors with the code invalid_project or limit.
FileError invalidProject(QString message, QString entry = {}, QString object = {});
FileError overLimit(const char* what, qint64 measured, qint64 allowed, QString entry = {},
                    QString object = {});

QString colourText(const doc::Colour& colour); // "#RRGGBB"

// How vectors.svg stores an arc: the length of its chord, its rise and its radius. Reader
// and writer must get the same radius to the last bit, or the reader would not trust the
// bulge.
struct StoredArc {
    double chord = 0.0;
    double rise = 0.0;
    double radius = 0.0; // not finite if the arc is too flat to have one
};
StoredArc storedArc(geom::Vec2 start, geom::Vec2 end, double bulge);

// The kinds of elements in vectors.svg. A group is one of the document, not a layer.
enum class SvgElement { Root, Wrapper, Layer, Group, Path };
// Whether this version gives the attribute a meaning on the element, or a fixed value.
bool isKnownAttribute(SvgElement element, QStringView namespaceUri, QStringView name);

// The attributes h:layer, h:group and h:check, which only SVG on the clipboard has, see clipSvg(),
// and those that name a layer for Inkscape.
bool isClipAttribute(SvgElement element, QStringView namespaceUri, QStringView name);
// Other programs hide things by it. A project keeps it and shows them all the same. SVG on the
// clipboard never has it, so there it is the work of another program, see clipSvg().
bool isLookAttribute(QStringView namespaceUri, QStringView name);
// The name of a layer as inkscape:label has it: with a space for each character that XML lacks.
QString layerLabel(const QString& name);
// h:check of a path: whether another program changed any of these. All unescaped, and the bulges
// empty if there are none.
QByteArray pathCheck(QByteArrayView d, QByteArrayView bulges, QByteArrayView kind,
                     QByteArrayView params);

// h:kind of a live shape or text. Empty for an ordinary path.
QString kindName(const doc::Live& live);
// As the format means it for the matrix of a live shape. Transform::inverse() also gives up
// on matrices that only squeeze strongly. Imported ones may do that, and the commands keep
// them.
bool isInvertible(const geom::Transform& matrix);
// What the format does not allow about the parameters, for a person to read. Nothing if
// they are valid.
std::optional<QString> parameterProblem(const doc::Path& path);

// Names without a colon, as "Namespaces in XML 1.0" defines them.
bool isXmlName(QStringView text);
// Tells the names in front of a colon, which may be namespace prefixes: p and q in
// "p:a 5-q:b". A long text can have millions, and the same one often.
void eachPossiblePrefix(QStringView text, const std::function<void(QStringView)>& tell);
// Whether XML 1.0 can hold the text, with escapes. It cannot hold most control characters,
// U+FFFE, U+FFFF and unpaired surrogates.
bool isXmlText(QStringView text);

} // namespace hobel::io
