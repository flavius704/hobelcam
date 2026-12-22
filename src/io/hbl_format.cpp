// SPDX-License-Identifier: EUPL-1.2
#include "io/hbl_format.h"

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

std::optional<QString> problemOf(const doc::TextShape& shape) {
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
    if (!(shape.lineSpacing > 0.0) || !(shape.lineSpacing <= 10.0))
        return QStringLiteral("The line spacing is out of range.");
    if (!isCoordinate(shape.x) || !isCoordinate(shape.y))
        return QStringLiteral("The anchor of the text is out of range.");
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
            else
                return QString();
        },
        live);
}

std::optional<QString> parameterProblem(const doc::Path& path) {
    if (std::holds_alternative<std::monostate>(path.live))
        return std::nullopt;
    const geom::Transform& m = path.matrix;
    for (const double value : {m.a, m.b, m.c, m.d, m.e, m.f})
        if (!std::isfinite(value))
            return QStringLiteral("The matrix is not made of numbers.");
    // Not Transform::inverse(), which also gives up on matrices that only squeeze strongly.
    // Imported ones may do that, and the commands keep them.
    if (const double determinant = m.determinant();
        !std::isfinite(determinant) || determinant == 0.0)
        return QStringLiteral("The matrix has no inverse.");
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

bool isXmlText(QStringView text) {
    return text.isValidUtf16() && std::ranges::none_of(text, [](QChar unit) {
               const char16_t code = unit.unicode();
               return (code < 0x20 && code != u'\t' && code != u'\n' && code != u'\r') ||
                      code >= 0xFFFE;
           });
}

} // namespace hobel::io
