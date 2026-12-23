// SPDX-License-Identifier: EUPL-1.2
#include "io/svg_values.h"

#include "geom/number.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <string>
#include <string_view>

namespace hobel::io {

using geom::Transform;

namespace {

bool isSpace(QChar c) {
    return c == u' ' || c == u'\t' || c == u'\n' || c == u'\r' || c == u'\f';
}
bool isDigit(QChar c) {
    return c >= u'0' && c <= u'9';
}
bool isLetter(QChar c) {
    return (c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z');
}

struct Name {
    std::string_view name;
    unsigned rgb;
};
// The names of CSS, in the order of the alphabet.
// clang-format off
constexpr std::array kNames{
    Name{"aliceblue", 0xf0f8ff}, Name{"antiquewhite", 0xfaebd7}, Name{"aqua", 0x00ffff},
    Name{"aquamarine", 0x7fffd4}, Name{"azure", 0xf0ffff}, Name{"beige", 0xf5f5dc},
    Name{"bisque", 0xffe4c4}, Name{"black", 0x000000}, Name{"blanchedalmond", 0xffebcd},
    Name{"blue", 0x0000ff}, Name{"blueviolet", 0x8a2be2}, Name{"brown", 0xa52a2a},
    Name{"burlywood", 0xdeb887}, Name{"cadetblue", 0x5f9ea0}, Name{"chartreuse", 0x7fff00},
    Name{"chocolate", 0xd2691e}, Name{"coral", 0xff7f50}, Name{"cornflowerblue", 0x6495ed},
    Name{"cornsilk", 0xfff8dc}, Name{"crimson", 0xdc143c}, Name{"cyan", 0x00ffff},
    Name{"darkblue", 0x00008b}, Name{"darkcyan", 0x008b8b}, Name{"darkgoldenrod", 0xb8860b},
    Name{"darkgray", 0xa9a9a9}, Name{"darkgreen", 0x006400}, Name{"darkgrey", 0xa9a9a9},
    Name{"darkkhaki", 0xbdb76b}, Name{"darkmagenta", 0x8b008b}, Name{"darkolivegreen", 0x556b2f},
    Name{"darkorange", 0xff8c00}, Name{"darkorchid", 0x9932cc}, Name{"darkred", 0x8b0000},
    Name{"darksalmon", 0xe9967a}, Name{"darkseagreen", 0x8fbc8f}, Name{"darkslateblue", 0x483d8b},
    Name{"darkslategray", 0x2f4f4f}, Name{"darkslategrey", 0x2f4f4f},
    Name{"darkturquoise", 0x00ced1}, Name{"darkviolet", 0x9400d3}, Name{"deeppink", 0xff1493},
    Name{"deepskyblue", 0x00bfff}, Name{"dimgray", 0x696969}, Name{"dimgrey", 0x696969},
    Name{"dodgerblue", 0x1e90ff}, Name{"firebrick", 0xb22222}, Name{"floralwhite", 0xfffaf0},
    Name{"forestgreen", 0x228b22}, Name{"fuchsia", 0xff00ff}, Name{"gainsboro", 0xdcdcdc},
    Name{"ghostwhite", 0xf8f8ff}, Name{"gold", 0xffd700}, Name{"goldenrod", 0xdaa520},
    Name{"gray", 0x808080}, Name{"green", 0x008000}, Name{"greenyellow", 0xadff2f},
    Name{"grey", 0x808080}, Name{"honeydew", 0xf0fff0}, Name{"hotpink", 0xff69b4},
    Name{"indianred", 0xcd5c5c}, Name{"indigo", 0x4b0082}, Name{"ivory", 0xfffff0},
    Name{"khaki", 0xf0e68c}, Name{"lavender", 0xe6e6fa}, Name{"lavenderblush", 0xfff0f5},
    Name{"lawngreen", 0x7cfc00}, Name{"lemonchiffon", 0xfffacd}, Name{"lightblue", 0xadd8e6},
    Name{"lightcoral", 0xf08080}, Name{"lightcyan", 0xe0ffff},
    Name{"lightgoldenrodyellow", 0xfafad2}, Name{"lightgray", 0xd3d3d3},
    Name{"lightgreen", 0x90ee90}, Name{"lightgrey", 0xd3d3d3}, Name{"lightpink", 0xffb6c1},
    Name{"lightsalmon", 0xffa07a}, Name{"lightseagreen", 0x20b2aa}, Name{"lightskyblue", 0x87cefa},
    Name{"lightslategray", 0x778899}, Name{"lightslategrey", 0x778899},
    Name{"lightsteelblue", 0xb0c4de}, Name{"lightyellow", 0xffffe0}, Name{"lime", 0x00ff00},
    Name{"limegreen", 0x32cd32}, Name{"linen", 0xfaf0e6}, Name{"magenta", 0xff00ff},
    Name{"maroon", 0x800000}, Name{"mediumaquamarine", 0x66cdaa}, Name{"mediumblue", 0x0000cd},
    Name{"mediumorchid", 0xba55d3}, Name{"mediumpurple", 0x9370db},
    Name{"mediumseagreen", 0x3cb371}, Name{"mediumslateblue", 0x7b68ee},
    Name{"mediumspringgreen", 0x00fa9a}, Name{"mediumturquoise", 0x48d1cc},
    Name{"mediumvioletred", 0xc71585}, Name{"midnightblue", 0x191970}, Name{"mintcream", 0xf5fffa},
    Name{"mistyrose", 0xffe4e1}, Name{"moccasin", 0xffe4b5}, Name{"navajowhite", 0xffdead},
    Name{"navy", 0x000080}, Name{"oldlace", 0xfdf5e6}, Name{"olive", 0x808000},
    Name{"olivedrab", 0x6b8e23}, Name{"orange", 0xffa500}, Name{"orangered", 0xff4500},
    Name{"orchid", 0xda70d6}, Name{"palegoldenrod", 0xeee8aa}, Name{"palegreen", 0x98fb98},
    Name{"paleturquoise", 0xafeeee}, Name{"palevioletred", 0xdb7093}, Name{"papayawhip", 0xffefd5},
    Name{"peachpuff", 0xffdab9}, Name{"peru", 0xcd853f}, Name{"pink", 0xffc0cb},
    Name{"plum", 0xdda0dd}, Name{"powderblue", 0xb0e0e6}, Name{"purple", 0x800080},
    Name{"rebeccapurple", 0x663399}, Name{"red", 0xff0000}, Name{"rosybrown", 0xbc8f8f},
    Name{"royalblue", 0x4169e1}, Name{"saddlebrown", 0x8b4513}, Name{"salmon", 0xfa8072},
    Name{"sandybrown", 0xf4a460}, Name{"seagreen", 0x2e8b57}, Name{"seashell", 0xfff5ee},
    Name{"sienna", 0xa0522d}, Name{"silver", 0xc0c0c0}, Name{"skyblue", 0x87ceeb},
    Name{"slateblue", 0x6a5acd}, Name{"slategray", 0x708090}, Name{"slategrey", 0x708090},
    Name{"snow", 0xfffafa}, Name{"springgreen", 0x00ff7f}, Name{"steelblue", 0x4682b4},
    Name{"tan", 0xd2b48c}, Name{"teal", 0x008080}, Name{"thistle", 0xd8bfd8},
    Name{"tomato", 0xff6347}, Name{"turquoise", 0x40e0d0}, Name{"violet", 0xee82ee},
    Name{"wheat", 0xf5deb3}, Name{"white", 0xffffff}, Name{"whitesmoke", 0xf5f5f5},
    Name{"yellow", 0xffff00}, Name{"yellowgreen", 0x9acd32},
};
// clang-format on

doc::Colour colourOf(unsigned rgb) {
    return {static_cast<std::uint8_t>(rgb >> 16U & 0xFFU),
            static_cast<std::uint8_t>(rgb >> 8U & 0xFFU), static_cast<std::uint8_t>(rgb & 0xFFU)};
}

std::optional<SvgPaint> hexadecimal(QStringView digits) {
    bool read = false;
    const unsigned value = digits.toUInt(&read, 16);
    if (!read || !std::all_of(digits.begin(), digits.end(),
                              [](QChar c) { return isDigit(c) || isLetter(c); }))
        return {};
    // The fourth part is how opaque it is.
    unsigned rgb = value;
    unsigned opaque = 1;
    switch (digits.size()) {
    case 4:
        opaque = value & 0xFU;
        rgb = value >> 4U;
        [[fallthrough]];
    case 3:
        rgb = (rgb >> 8U & 0xFU) * 0x110000U + (rgb >> 4U & 0xFU) * 0x1100U + (rgb & 0xFU) * 0x11U;
        break;
    case 8:
        opaque = value & 0xFFU;
        rgb = value >> 8U;
        break;
    case 6:
        break;
    default:
        return {};
    }
    if (opaque == 0)
        return SvgPaint{};
    return SvgPaint{SvgPaint::Kind::Colour, colourOf(rgb)};
}

// "rgb(255, 0, 0)", "rgb(100% 0% 0% / 0.5)" and the like, after the name.
std::optional<SvgPaint> rgbFunction(SvgScanner scanner) {
    std::array<std::uint8_t, 3> parts{};
    if (!scanner.take(u'('))
        return {};
    for (std::uint8_t& part : parts) {
        scanner.skipSpaceAndComma();
        std::optional<double> value = scanner.number();
        if (!value)
            return {};
        if (scanner.take(u'%'))
            value = *value * 255 / 100;
        part = static_cast<std::uint8_t>(std::lround(std::clamp(*value, 0.0, 255.0)));
    }
    scanner.skipSpaceAndComma();
    scanner.take(u'/');
    scanner.skipSpace();
    if (const std::optional<double> opaque = scanner.number(); opaque && *opaque <= 0)
        return SvgPaint{};
    return SvgPaint{SvgPaint::Kind::Colour, {parts[0], parts[1], parts[2]}};
}

} // namespace

void SvgScanner::skipSpace() {
    while (!atEnd() && isSpace(m_text[m_at]))
        ++m_at;
}

void SvgScanner::skipSpaceAndComma() {
    skipSpace();
    if (peek() == u',') {
        ++m_at;
        skipSpace();
    }
}

bool SvgScanner::take(QChar wanted) {
    skipSpace();
    if (atEnd() || m_text[m_at] != wanted)
        return false;
    ++m_at;
    return true;
}

std::optional<double> SvgScanner::number() {
    qsizetype at = m_at;
    std::string digits;
    const auto copy = [&] { digits.push_back(static_cast<char>(m_text[at++].unicode())); };
    const auto here = [&](qsizetype ahead = 0) {
        return at + ahead < m_text.size() ? m_text[at + ahead] : QChar();
    };
    if (here() == u'-')
        copy();
    else if (here() == u'+')
        ++at;
    const std::size_t sign = digits.size();
    while (isDigit(here()))
        copy();
    std::size_t count = digits.size() - sign;
    if (here() == u'.' && (count > 0 || isDigit(here(1)))) {
        copy();
        const std::size_t whole = digits.size();
        while (isDigit(here()))
            copy();
        count += digits.size() - whole;
    }
    if (count == 0)
        return {};
    // The e of a unit such as "em" is no exponent.
    if ((here() == u'e' || here() == u'E') &&
        (isDigit(here(1)) || ((here(1) == u'-' || here(1) == u'+') && isDigit(here(2))))) {
        copy();
        if (here() == u'+')
            ++at;
        else
            copy();
        while (isDigit(here()))
            copy();
    }
    const std::optional<double> value = geom::parseNumber(digits);
    if (value)
        m_at = at;
    return value;
}

std::optional<bool> SvgScanner::flag() {
    if (peek() != u'0' && peek() != u'1')
        return {};
    return m_text[m_at++] == u'1';
}

QStringView SvgScanner::letters() {
    const qsizetype from = m_at;
    while (!atEnd() && isLetter(m_text[m_at]))
        ++m_at;
    return m_text.sliced(from, m_at - from);
}

double SvgLength::of(double whole) const {
    switch (unit) {
    case Unit::Physical:
        return value / kSvgPixel;
    case Unit::Percent:
        return value / 100 * whole;
    case Unit::User:
        break;
    }
    return value;
}

std::optional<SvgLength> svgLength(QStringView text) {
    SvgScanner scanner(text);
    scanner.skipSpace();
    const std::optional<double> value = scanner.number();
    if (!value)
        return {};
    std::optional<SvgLength> length;
    if (scanner.peek() == u'%') {
        scanner.skip();
        length = {*value, SvgLength::Unit::Percent};
    } else {
        struct Unit {
            QStringView name;
            double millimetres;
        };
        constexpr std::array<Unit, 6> kUnits{{{u"mm", 1},
                                              {u"cm", 10},
                                              {u"in", 25.4},
                                              {u"pt", 25.4 / 72},
                                              {u"pc", 25.4 / 6},
                                              {u"q", 0.25}}};
        const QStringView name = scanner.letters();
        const auto unit = std::find_if(kUnits.begin(), kUnits.end(), [&](const Unit& u) {
            return name.compare(u.name, Qt::CaseInsensitive) == 0;
        });
        if (unit != kUnits.end())
            length = {*value * unit->millimetres, SvgLength::Unit::Physical};
        else if (name.isEmpty() || name.compare(u"px", Qt::CaseInsensitive) == 0)
            length = {*value, SvgLength::Unit::User};
    }
    scanner.skipSpace();
    return scanner.atEnd() ? length : std::nullopt;
}

std::optional<SvgBox> svgViewBox(QStringView text) {
    SvgScanner scanner(text);
    std::array<double, 4> parts{};
    for (double& part : parts) {
        scanner.skipSpaceAndComma();
        const std::optional<double> value = scanner.number();
        if (!value)
            return {};
        part = *value;
    }
    if (!(parts[2] > 0) || !(parts[3] > 0))
        return {};
    return SvgBox{parts[0], parts[1], parts[2], parts[3]};
}

Transform svgFit(const SvgBox& box, const SvgBox& view, QStringView preserveAspectRatio) {
    double sx = view.width / box.width;
    double sy = view.height / box.height;
    const QStringView how = preserveAspectRatio.trimmed();
    double right = 0.5;
    double down = 0.5;
    if (!how.startsWith(u"none")) {
        sx = sy = how.endsWith(u"slice") ? std::max(sx, sy) : std::min(sx, sy);
        if (how.startsWith(u"xMin"))
            right = 0;
        else if (how.startsWith(u"xMax"))
            right = 1;
        if (how.contains(u"YMin"))
            down = 0;
        else if (how.contains(u"YMax"))
            down = 1;
    }
    return {sx,
            0,
            0,
            sy,
            view.x - box.x * sx + (view.width - box.width * sx) * right,
            view.y - box.y * sy + (view.height - box.height * sy) * down};
}

std::optional<Transform> svgTransform(QStringView text) {
    text = text.trimmed();
    Transform all;
    if (text.isEmpty() || text == u"none")
        return all;
    SvgScanner scanner(text);
    while (true) {
        scanner.skipSpaceAndComma();
        if (scanner.atEnd())
            return all;
        const QStringView name = scanner.letters();
        if (!scanner.take(u'('))
            return {};
        std::array<double, 6> v{};
        std::size_t count = 0;
        while (!scanner.take(u')')) {
            if (count > 0)
                scanner.skipSpaceAndComma();
            const std::optional<double> value = scanner.number();
            if (!value || count == v.size())
                return {};
            // The attribute has no units, and the property has to have them.
            const QStringView unit = scanner.letters();
            double factor = 1;
            if (unit == u"rad")
                factor = 180 / std::numbers::pi;
            else if (unit == u"turn")
                factor = 360;
            else if (unit == u"grad")
                factor = 0.9;
            else if (!unit.isEmpty() && unit != u"px" && unit != u"deg")
                return {};
            v[count++] = *value * factor;
        }
        Transform next;
        const auto skew = [](double degrees) { return std::tan(degrees * std::numbers::pi / 180); };
        if (name == u"matrix" && count == 6)
            next = {v[0], v[1], v[2], v[3], v[4], v[5]};
        else if (name == u"translate" && (count == 1 || count == 2))
            next = Transform::translation({v[0], v[1]});
        else if (name == u"translateX" && count == 1)
            next = Transform::translation({v[0], 0});
        else if (name == u"translateY" && count == 1)
            next = Transform::translation({0, v[0]});
        else if (name == u"scale" && (count == 1 || count == 2))
            next = Transform::scaling(v[0], count == 1 ? v[0] : v[1]);
        else if (name == u"scaleX" && count == 1)
            next = Transform::scaling(v[0], 1);
        else if (name == u"scaleY" && count == 1)
            next = Transform::scaling(1, v[0]);
        else if (name == u"rotate" && (count == 1 || count == 3))
            next = Transform::rotationDegrees(v[0], {v[1], v[2]});
        else if (name == u"skewX" && count == 1)
            next = {1, 0, skew(v[0]), 1, 0, 0};
        else if (name == u"skewY" && count == 1)
            next = {1, skew(v[0]), 0, 1, 0, 0};
        else
            return {};
        all = geom::compose(all, next);
    }
}

std::optional<SvgPaint> svgPaint(QStringView text) {
    text = text.trimmed();
    if (text.startsWith(u'#')) {
        // "#CD853F icc-color(...)" gives the colour for screens first.
        qsizetype end = 1;
        while (end < text.size() && !isSpace(text[end]))
            ++end;
        return hexadecimal(text.first(end).sliced(1));
    }
    SvgScanner scanner(text);
    const QString word = scanner.letters().toString().toLower();
    if (scanner.peek() == u'(' || scanner.peek() == u'-') {
        if (word == u"rgb" || word == u"rgba")
            return rgbFunction(scanner);
        return SvgPaint{SvgPaint::Kind::Unknown, {}};
    }
    if (word == u"none" || word == u"transparent")
        return SvgPaint{};
    if (word == u"currentcolor")
        return SvgPaint{SvgPaint::Kind::Current, {}};
    const std::string wanted = word.toStdString();
    const auto name =
        std::lower_bound(kNames.begin(), kNames.end(), wanted,
                         [](const Name& n, const std::string& other) { return n.name < other; });
    if (name == kNames.end() || name->name != wanted)
        return {};
    return SvgPaint{SvgPaint::Kind::Colour, colourOf(name->rgb)};
}

} // namespace hobel::io
