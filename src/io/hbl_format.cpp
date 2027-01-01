// SPDX-License-Identifier: EUPL-1.2
#include "io/hbl_format.h"

#include "geom/compare.h"

#include <QCryptographicHash>

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <type_traits>
#include <utility>

namespace hobel::io {

namespace {

constexpr qint64 kLargestManifest = qint64(64) << 10;
constexpr qint64 kLargestJsonEntry = qint64(8) << 20;

constexpr int kFewestCorners = 3;
constexpr int kMostCorners = 10000;

bool isLength(double value) {
    return value > 0.0 && value <= doc::kLargestCoordinate;
}
bool isCoordinate(double value) {
    return std::abs(value) <= doc::kLargestCoordinate;
}

std::optional<QString> problemOf(const doc::RectangleShape& shape) {
    if (!isCoordinate(shape.x) || !isCoordinate(shape.y))
        return QStringLiteral("The corner of the rectangle is out of range.");
    if (!isLength(shape.width) || !isLength(shape.height))
        return QStringLiteral("The size of the rectangle is out of range.");
    if (!(shape.radius >= 0.0) || !(shape.radius <= 0.5 * std::min(shape.width, shape.height)))
        return QStringLiteral("The corner radius of the rectangle is out of range.");
    return std::nullopt;
}

std::optional<QString> problemOf(const doc::EllipseShape& shape) {
    if (!isCoordinate(shape.cx) || !isCoordinate(shape.cy))
        return QStringLiteral("The centre of the ellipse is out of range.");
    if (!isLength(shape.rx) || !isLength(shape.ry))
        return QStringLiteral("A radius of the ellipse is out of range.");
    return std::nullopt;
}

std::optional<QString> problemOf(const doc::PolygonShape& shape) {
    if (!isCoordinate(shape.cx) || !isCoordinate(shape.cy))
        return QStringLiteral("The centre of the polygon is out of range.");
    if (!isLength(shape.radius))
        return QStringLiteral("The radius of the polygon is out of range.");
    if (shape.vertices < kFewestCorners || shape.vertices > kMostCorners)
        return QStringLiteral("The number of vertices is out of range.");
    if (!std::isfinite(shape.angle))
        return QStringLiteral("The angle of the polygon is not a number.");
    return std::nullopt;
}

std::optional<QString> problemOf(const doc::StarShape& shape) {
    if (!isCoordinate(shape.cx) || !isCoordinate(shape.cy))
        return QStringLiteral("The centre of the star is out of range.");
    if (!isLength(shape.outer) || !isLength(shape.inner) || !(shape.outer > shape.inner))
        return QStringLiteral("The radii of the star are out of range.");
    if (shape.tips < kFewestCorners || shape.tips > kMostCorners)
        return QStringLiteral("The number of tips is out of range.");
    if (!std::isfinite(shape.angle))
        return QStringLiteral("The angle of the star is not a number.");
    return std::nullopt;
}

std::optional<QString> problemOf(const doc::UnknownShape& shape) {
    if (shape.kind.isEmpty() || !isXmlText(shape.kind))
        return QStringLiteral("XML cannot hold the kind of the object.");
    const bool matrix = std::ranges::any_of(
        shape.params, [](const doc::Member& member) { return member.name == u"matrix"; });
    if (shape.hasMatrix && !matrix)
        return QStringLiteral("The parameters have no place for the matrix.");
    return std::nullopt;
}

// Of what both kinds of text have.
template <typename Shape> std::optional<QString> letteringProblem(const Shape& shape) {
    if (!shape.text.isValidUtf16() || !shape.family.isValidUtf16() || !shape.style.isValidUtf16())
        return QStringLiteral("The text, family or style is not valid Unicode.");
    if (shape.text.contains(u'\r'))
        return QStringLiteral("The text has a carriage return.");
    if (shape.family.isEmpty())
        return QStringLiteral("The text has no font family.");
    if (shape.weight < 1 || shape.weight > 1000)
        return QStringLiteral("The weight of the text is out of range.");
    if (!isLength(shape.em))
        return QStringLiteral("The size of the text is out of range.");
    if (!(shape.letterSpacing >= -1.0) || !(shape.letterSpacing <= 10.0))
        return QStringLiteral("The letter spacing is out of range.");
    return std::nullopt;
}

std::optional<QString> problemOf(const doc::TextShape& shape) {
    if (auto problem = letteringProblem(shape))
        return problem;
    if (!(shape.lineSpacing > 0.0) || !(shape.lineSpacing <= 10.0))
        return QStringLiteral("The line spacing is out of range.");
    if (!isCoordinate(shape.x) || !isCoordinate(shape.y))
        return QStringLiteral("The anchor of the text is out of range.");
    return std::nullopt;
}

// Without whether it fits on the curve, which only counts when someone edits it.
std::optional<QString> problemOf(const doc::CurveTextShape& shape) {
    if (auto problem = letteringProblem(shape))
        return problem;
    if (shape.text.contains(u'\n'))
        return QStringLiteral("The text along a curve has more than one line.");
    if (!isCoordinate(shape.offset) || !isCoordinate(shape.distance))
        return QStringLiteral("The place of the text on its curve is out of range.");
    if (std::ranges::none_of(shape.curve.segments(),
                             [](const geom::Segment& s) { return s.length() > 0.0; }))
        return QStringLiteral("The curve of the text has no length.");
    return std::nullopt;
}

struct Range {
    char32_t first, last;
};

// NameStartChar of XML 1.0, fifth edition, without the colon.
constexpr std::array kNameStart = {
    Range{U'A', U'Z'},     Range{U'_', U'_'},     Range{U'a', U'z'},       Range{0xC0, 0xD6},
    Range{0xD8, 0xF6},     Range{0xF8, 0x2FF},    Range{0x370, 0x37D},     Range{0x37F, 0x1FFF},
    Range{0x200C, 0x200D}, Range{0x2070, 0x218F}, Range{0x2C00, 0x2FEF},   Range{0x3001, 0xD7FF},
    Range{0xF900, 0xFDCF}, Range{0xFDF0, 0xFFFD}, Range{0x10000, 0xEFFFF},
};
// What NameChar adds.
constexpr std::array kNameRest = {
    Range{U'-', U'.'},     Range{U'0', U'9'},     Range{0xB7, 0xB7},
    Range{0x0300, 0x036F}, Range{0x203F, 0x2040},
};

template <std::size_t N> bool isIn(const std::array<Range, N>& ranges, char32_t character) {
    return std::ranges::any_of(ranges, [character](Range range) {
        return character >= range.first && character <= range.last;
    });
}

} // namespace

FileError invalidProject(QString message, QString entry, QString object) {
    FileError error{QStringLiteral("invalid_project"), std::move(message), std::move(entry)};
    error.object = std::move(object);
    return error;
}

FileError overLimit(const char* what, qint64 measured, qint64 allowed, QString entry,
                    QString object) {
    FileError error{
        QStringLiteral("limit"),
        QStringLiteral("%1: %2, and at most %3 is allowed.")
            .arg(QLatin1String(what), QString::number(measured), QString::number(allowed)),
        std::move(entry), measured, allowed};
    error.object = std::move(object);
    return error;
}

QString colourText(const doc::Colour& colour) {
    const uint rgb = uint(colour.red) << 16 | uint(colour.green) << 8 | uint(colour.blue);
    return u'#' + QString::number(rgb, 16).rightJustified(6, u'0').toUpper();
}

StoredArc storedArc(geom::Vec2 start, geom::Vec2 end, double bulge) {
    // In the order the format gives.
    const double dx = end.x - start.x;
    const double dy = end.y - start.y;
    const double c = std::sqrt(dx * dx + dy * dy);
    const double r = (c * (1.0 + bulge * bulge)) / (4.0 * std::abs(bulge));
    return {c, 0.5 * c * std::abs(bulge), r};
}

QString sheetEntry(const doc::Id& sheet) {
    return QStringLiteral("sheets/%1/sheet.json").arg(sheet);
}

QString vectorsEntry(const doc::Id& sheet) {
    return QStringLiteral("sheets/%1/vectors.svg").arg(sheet);
}

ZipLimits hblLimits() {
    ZipLimits limits;
    limits.forEntry = [](const QString& name) -> std::optional<qint64> {
        if (name == QLatin1String(kManifestEntry))
            return kLargestManifest;
        if (name == QLatin1String(kPreviewEntry))
            return kLargestPreview;
        const bool sheet = name.startsWith(QLatin1String("sheets/")) &&
                           name.endsWith(QLatin1String("/sheet.json"));
        if (sheet || name == QLatin1String(kProjectEntry))
            return kLargestJsonEntry;
        return std::nullopt;
    };
    return limits;
}

bool isKnownAttribute(SvgElement element, QStringView namespaceUri, QStringView name) {
    const auto in = [name](std::initializer_list<const char*> names) {
        return std::ranges::any_of(
            names, [name](const char* known) { return name == QLatin1String(known); });
    };
    if (namespaceUri == QLatin1String(kHobelNamespace))
        return element == SvgElement::Path && in({"bulges", "kind", "params"});
    if (!namespaceUri.isEmpty())
        return false;
    switch (element) {
    case SvgElement::Root:
        return in({"width", "height", "viewBox"});
    case SvgElement::Wrapper:
        return in({"transform", "fill", "stroke-width"});
    case SvgElement::Layer:
        return in({"id", "stroke", "display"});
    case SvgElement::Group:
        return in({"id"});
    case SvgElement::Path:
        break;
    }
    return in({"id", "d"});
}

bool isClipAttribute(SvgElement element, QStringView namespaceUri, QStringView name) {
    switch (element) {
    case SvgElement::Layer:
        return (namespaceUri == QLatin1String(kHobelNamespace) && name == u"layer") ||
               (namespaceUri == QLatin1String(kInkscapeNamespace) &&
                (name == u"groupmode" || name == u"label"));
    case SvgElement::Group:
        return namespaceUri == QLatin1String(kHobelNamespace) && name == u"group";
    case SvgElement::Path:
        return namespaceUri == QLatin1String(kHobelNamespace) && name == u"check";
    case SvgElement::Root:
    case SvgElement::Wrapper:
        break;
    }
    return false;
}

bool isLookAttribute(QStringView namespaceUri, QStringView name) {
    return namespaceUri.isEmpty() &&
           (name == u"style" || name == u"display" || name == u"visibility");
}

QString layerLabel(const QString& name) {
    QString label;
    for (const char32_t c : name.toUcs4()) {
        const QString one = QString::fromUcs4(&c, 1);
        label += isXmlText(one) ? one : QStringLiteral(" ");
    }
    return label;
}

QByteArray pathCheck(QByteArrayView d, QByteArrayView bulges, QByteArrayView kind,
                     QByteArrayView params) {
    QCryptographicHash hash(QCryptographicHash::Sha1);
    for (const QByteArrayView part : {d, bulges, kind, params}) {
        hash.addData(part);
        hash.addData(QByteArrayView("\n")); // which none of them has
    }
    return hash.result().toHex();
}

QString kindName(const doc::Live& live) {
    return std::visit(
        [](const auto& shape) {
            using Shape = std::decay_t<decltype(shape)>;
            if constexpr (std::is_same_v<Shape, doc::RectangleShape>)
                return QStringLiteral("rectangle");
            else if constexpr (std::is_same_v<Shape, doc::EllipseShape>)
                return QStringLiteral("ellipse");
            else if constexpr (std::is_same_v<Shape, doc::PolygonShape>)
                return QStringLiteral("polygon");
            else if constexpr (std::is_same_v<Shape, doc::StarShape>)
                return QStringLiteral("star");
            else if constexpr (std::is_same_v<Shape, doc::TextShape>)
                return QStringLiteral("text");
            else if constexpr (std::is_same_v<Shape, doc::CurveTextShape>)
                return QStringLiteral("curvetext");
            else if constexpr (std::is_same_v<Shape, doc::UnknownShape>)
                return shape.kind;
            else
                return QString();
        },
        live);
}

bool isInvertible(const geom::Transform& matrix) {
    const double determinant = matrix.determinant();
    return std::isfinite(determinant) && !geom::isExactly(determinant, 0.0);
}

std::optional<QString> parameterProblem(const doc::Path& path) {
    if (std::holds_alternative<std::monostate>(path.live))
        return std::nullopt;
    const auto* unknown = std::get_if<doc::UnknownShape>(&path.live);
    if (!unknown || unknown->hasMatrix) {
        const geom::Transform& m = path.matrix;
        for (const double value : {m.a, m.b, m.c, m.d, m.e, m.f})
            if (!std::isfinite(value))
                return QStringLiteral("The matrix is not made of numbers.");
        if (!isInvertible(m))
            return QStringLiteral("The matrix has no inverse.");
    }
    return std::visit(
        [](const auto& shape) -> std::optional<QString> {
            if constexpr (std::is_same_v<std::decay_t<decltype(shape)>, std::monostate>)
                return std::nullopt;
            else
                return problemOf(shape);
        },
        path.live);
}

bool isXmlName(QStringView text) {
    bool first = true;
    for (qsizetype i = 0; i < text.size(); ++i) {
        char32_t character = text[i].unicode();
        if (text[i].isHighSurrogate() && i + 1 < text.size() && text[i + 1].isLowSurrogate()) {
            character = QChar::surrogateToUcs4(text[i], text[i + 1]);
            ++i;
        }
        if (!isIn(kNameStart, character) && (first || !isIn(kNameRest, character)))
            return false;
        first = false;
    }
    return !first;
}

void eachPossiblePrefix(QStringView text, const std::function<void(QStringView)>& tell) {
    qsizetype begin = -1; // of the name we are in
    for (qsizetype i = 0; i < text.size(); ++i) {
        const qsizetype at = i;
        char32_t character = text[i].unicode();
        if (text[i].isHighSurrogate() && i + 1 < text.size() && text[i + 1].isLowSurrogate()) {
            character = QChar::surrogateToUcs4(text[i], text[i + 1]);
            ++i;
        }
        if (isIn(kNameStart, character)) {
            if (begin < 0)
                begin = at;
        } else if (begin >= 0 && !isIn(kNameRest, character)) {
            if (character == U':')
                tell(text.sliced(begin, at - begin));
            begin = -1;
        }
    }
}

bool isXmlText(QStringView text) {
    return text.isValidUtf16() && std::ranges::none_of(text, [](QChar unit) {
               const char16_t code = unit.unicode();
               return (code < 0x20 && code != u'\t' && code != u'\n' && code != u'\r') ||
                      code >= 0xFFFE;
           });
}

} // namespace hobel::io
