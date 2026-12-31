// SPDX-License-Identifier: EUPL-1.2
#include "io/pdf_colour.h"

#include "geom/compare.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <utility>

namespace hobel::io::pdf {
namespace {

constexpr int kDeepest = 8;           // spaces in spaces, functions in functions
constexpr std::size_t kMostInks = 32; // the specification's limit
constexpr std::size_t kMostPieces = 256;
constexpr qsizetype kLongestInk = 1024; // bytes. Layers are named by far less of it
constexpr qint64 kFunction = 64; // text that takes about as much memory as a function
constexpr qint64 kInk = 8;       // the same for an ink, without its name

std::uint8_t byteOf(double share) {
    // A NaN fails the comparison and is black.
    return share > 0.0 ? static_cast<std::uint8_t>(std::lround(std::min(share, 1.0) * 255.0)) : 0;
}

doc::Colour colourOf(double red, double green, double blue) {
    return {byteOf(red), byteOf(green), byteOf(blue)};
}

double valueAt(std::span<const double> values, std::size_t i) {
    return i < values.size() ? values[i] : 0.0;
}

// Of a list with more than any function needs, one more than that, so that it can be told.
std::vector<double> numbers(File& file, const Value& value) {
    std::vector<double> result;
    const Value all = file.resolved(value);
    if (const Array* const array = all.array())
        for (const Value& each : *array) {
            if (result.size() > 2 * kMostPieces || !file.charge(1))
                break;
            result.push_back(file.resolved(each).number().value_or(0.0));
        }
    return result;
}

double between(double x, double fromLow, double fromHigh, double low, double high) {
    return geom::isExactly(fromHigh, fromLow)
               ? low
               : low + (x - fromLow) * (high - low) / (fromHigh - fromLow);
}

// The white of the space becomes that of the screen.
doc::Colour fromLab(double l, double a, double b) {
    const auto part = [](double t) {
        constexpr double kKnee = 6.0 / 29.0;
        return t >= kKnee ? t * t * t : 108.0 / 841.0 * (t - 4.0 / 29.0);
    };
    const double middle = (l + 16.0) / 116.0;
    const double x = 0.9505 * part(middle + a / 500.0);
    const double y = part(middle);
    const double z = 1.089 * part(middle - b / 200.0);
    const auto screen = [](double linear) {
        return linear <= 0.0031308 ? 12.92 * linear : 1.055 * std::pow(linear, 1.0 / 2.4) - 0.055;
    };
    return colourOf(screen(3.2406 * x - 1.5372 * y - 0.4986 * z),
                    screen(-0.9689 * x + 1.8758 * y + 0.0415 * z),
                    screen(0.0557 * x - 0.2040 * y + 1.0570 * z));
}

bool isUsualInk(const QByteArray& name) {
    return name == "Cyan" || name == "Magenta" || name == "Yellow" || name == "Black" ||
           name == "None" || name == "All";
}

} // namespace

// ---- Functions (7.10). Those written as PostScript programs are not read.

struct ColourSpace::Function {
    enum class Kind { Samples, Power, Pieces };
    Kind kind = Kind::Power;
    std::vector<double> domain, range;
    // Samples
    std::vector<qint64> sizes;
    qint64 bits = 8;
    std::vector<double> encode, decode;
    QByteArray samples;
    // Power
    std::vector<double> atZero{0.0}, atOne{1.0};
    double exponent = 1.0;
    // Pieces, which use `encode` as well
    std::vector<std::shared_ptr<const Function>> pieces;
    std::vector<double> limits;

    std::vector<double> operator()(std::span<const double> values) const;
    qint64 work() const;

private:
    std::vector<double> sampled(const std::vector<double>& in) const;
    double sample(qint64 index) const; // from 0 to 1
};

double ColourSpace::Function::sample(qint64 index) const {
    quint64 value = 0;
    for (qint64 bit = index * bits; bit < (index + 1) * bits; ++bit) {
        const qint64 byte = bit / 8;
        const int at = byte < samples.size() ? static_cast<unsigned char>(samples[byte]) : 0;
        value = value * 2 + ((at >> (7 - bit % 8)) & 1);
    }
    return static_cast<double>(value) / static_cast<double>((quint64(1) << bits) - 1);
}

std::vector<double> ColourSpace::Function::sampled(const std::vector<double>& in) const {
    const std::size_t outputs = range.size() / 2;
    qint64 index = 0;
    qint64 step = 1;
    double rest = 0.0;
    for (std::size_t i = 0; i < sizes.size(); ++i) {
        const double last = static_cast<double>(sizes[i] - 1);
        const bool isEncoded = encode.size() >= 2 * i + 2;
        double at = between(in[i], domain[2 * i], domain[2 * i + 1],
                            isEncoded ? encode[2 * i] : 0.0, isEncoded ? encode[2 * i + 1] : last);
        at = at > 0.0 ? std::min(at, last) : 0.0;
        // Between two samples only with one ink. With several, the nearest is near enough for
        // telling colours apart.
        const double low = sizes.size() == 1 ? std::floor(at) : std::round(at);
        rest = sizes.size() == 1 ? at - low : 0.0;
        index += static_cast<qint64>(low) * step;
        step *= sizes[i];
    }
    std::vector<double> result;
    for (std::size_t j = 0; j < outputs; ++j) {
        const auto out = [&](qint64 which) {
            const double share = sample(which * qint64(outputs) + qint64(j));
            const std::vector<double>& to = decode.size() == range.size() ? decode : range;
            return to[2 * j] + share * (to[2 * j + 1] - to[2 * j]);
        };
        const double low = out(index);
        result.push_back(rest > 0.0 ? low + rest * (out(index + 1) - low) : low);
    }
    return result;
}

std::vector<double> ColourSpace::Function::operator()(std::span<const double> values) const {
    std::vector<double> in;
    for (std::size_t i = 0; 2 * i + 1 < domain.size(); ++i)
        in.push_back(std::max(domain[2 * i], std::min(valueAt(values, i), domain[2 * i + 1])));
    std::vector<double> result;
    switch (kind) {
    case Kind::Samples:
        result = sampled(in);
        break;
    case Kind::Power: {
        const double share = std::pow(in[0], exponent);
        for (std::size_t j = 0; j < atZero.size(); ++j)
            result.push_back(atZero[j] + share * (valueAt(atOne, j) - atZero[j]));
        break;
    }
    case Kind::Pieces: {
        std::size_t which = 0;
        while (which < limits.size() && in[0] >= limits[which])
            ++which;
        const double low = which == 0 ? domain[0] : limits[which - 1];
        const double high = which == limits.size() ? domain[1] : limits[which];
        const std::array at{between(in[0], low, high, encode[2 * which], encode[2 * which + 1])};
        result = (*pieces[which])(at);
        break;
    }
    }
    for (std::size_t j = 0; j < result.size() && 2 * j + 1 < range.size(); ++j)
        result[j] = std::max(range[2 * j], std::min(result[j], range[2 * j + 1]));
    return result;
}

qint64 ColourSpace::Function::work() const {
    const auto count = [](const auto& list) { return static_cast<qint64>(list.size()); };
    switch (kind) {
    case Kind::Samples:
        // Bit by bit, and with one ink between two samples.
        return 4 * count(sizes) + count(range) / 2 * (4 + bits / (sizes.size() == 1 ? 2 : 4));
    case Kind::Power:
        return 4 + count(atZero);
    case Kind::Pieces:
        break;
    }
    qint64 dearest = 0;
    for (const auto& piece : pieces)
        dearest = std::max(dearest, piece->work());
    return 4 + count(limits) / 8 + dearest;
}

std::shared_ptr<const ColourSpace::Function>
ColourSpace::functionFrom(File& file, const Value& value, int depth) {
    const auto stream = file.stream(value);
    const Value plain = stream ? Value{stream->dictionary} : file.resolved(value);
    const Dictionary* const all = plain.dictionary();
    if (!all || depth > kDeepest || !file.charge(kFunction))
        return nullptr;
    auto result = std::make_shared<Function>();
    result->domain = numbers(file, entry(*all, "Domain"));
    result->range = numbers(file, entry(*all, "Range"));
    result->encode = numbers(file, entry(*all, "Encode"));
    if (result->domain.size() < 2 || result->domain.size() > 2 * kMostInks)
        return nullptr;
    switch (file.resolved(*all, "FunctionType").integer().value_or(-1)) {
    case 0: {
        const std::size_t inputs = result->domain.size() / 2;
        result->kind = Function::Kind::Samples;
        result->decode = numbers(file, entry(*all, "Decode"));
        result->bits = file.resolved(*all, "BitsPerSample").integer().value_or(0);
        qint64 count = 1;
        for (const double size : numbers(file, entry(*all, "Size"))) {
            if (!(size >= 1.0 && size <= 65536.0) || count > (qint64(1) << 30))
                return nullptr;
            result->sizes.push_back(static_cast<qint64>(size));
            count *= result->sizes.back();
        }
        const auto unpacked = stream ? file.unpacked(*stream) : std::nullopt;
        if (!unpacked || result->range.size() < 2 || result->range.size() > 2 * kMostInks ||
            result->sizes.size() != inputs || result->bits < 1 || result->bits > 32)
            return nullptr;
        result->samples = unpacked->bytes;
        return result;
    }
    case 2:
        if (const auto zero = numbers(file, entry(*all, "C0")); !zero.empty())
            result->atZero = zero;
        if (const auto one = numbers(file, entry(*all, "C1")); !one.empty())
            result->atOne = one;
        if (result->atZero.size() > kMostInks)
            return nullptr;
        result->exponent = file.resolved(*all, "N").number().value_or(1.0);
        return result;
    case 3: {
        result->kind = Function::Kind::Pieces;
        result->limits = numbers(file, entry(*all, "Bounds"));
        const Value pieces = file.resolved(*all, "Functions");
        const Array* const each = pieces.array();
        if (!each || each->empty() || each->size() > kMostPieces ||
            result->limits.size() + 1 != each->size() || result->encode.size() < 2 * each->size())
            return nullptr;
        for (const Value& piece : *each) {
            // One that contains itself would otherwise be read a number of times that grows
            // without end.
            result->pieces.push_back(functionFrom(file, piece, depth + kDeepest / 2));
            if (!result->pieces.back())
                return nullptr;
        }
        return result;
    }
    default:
        return nullptr;
    }
}

// ---- Spaces

ColourSpacePointer ColourSpace::simple(Kind kind) {
    auto result = std::make_shared<ColourSpace>();
    result->m_kind = kind;
    return result;
}

ColourSpacePointer ColourSpace::grey() {
    static const ColourSpacePointer one = simple(Kind::Grey);
    return one;
}

ColourSpacePointer ColourSpace::rgb() {
    static const ColourSpacePointer one = simple(Kind::Rgb);
    return one;
}

ColourSpacePointer ColourSpace::cmyk() {
    static const ColourSpacePointer one = simple(Kind::Cmyk);
    return one;
}

ColourSpacePointer ColourSpace::from(File& file, const Value& value, const Dictionary* named) {
    return read(file, value, named, 0);
}

ColourSpacePointer ColourSpace::read(File& file, const Value& value, const Dictionary* named,
                                     int depth) {
    if (depth > kDeepest)
        return nullptr;
    const Value given = file.resolved(value);
    const Array* const parts = given.array();
    if (parts && parts->empty())
        return nullptr;
    const QByteArray name = parts ? file.resolved(parts->front()).name() : given.name();
    const auto part = [&](std::size_t i) {
        return parts && i < parts->size() ? (*parts)[i] : Value{};
    };
    if (name == "DeviceGray" || name == "G" || name == "CalGray")
        return grey();
    if (name == "DeviceRGB" || name == "RGB" || name == "CalRGB")
        return rgb();
    if (name == "DeviceCMYK" || name == "CMYK" || name == "CalCMYK")
        return cmyk();
    if (name == "Lab")
        return simple(Kind::Lab);
    if (name == "ICCBased") {
        const auto profile = file.stream(part(1));
        switch (profile ? file.resolved(*profile->dictionary, "N").integer().value_or(0) : 0) {
        case 1:
            return grey();
        case 3:
            return rgb();
        case 4:
            return cmyk();
        default:
            return nullptr;
        }
    }
    auto result = std::make_shared<ColourSpace>();
    if (name == "Pattern") {
        result->m_kind = Kind::Pattern;
        if (!part(1).isNull())
            result->m_base = read(file, part(1), named, depth + 1);
        result->m_work = result->m_base ? result->m_base->m_work : 0;
        return result;
    }
    if (name == "Indexed" || name == "I") {
        result->m_kind = Kind::Indexed;
        result->m_base = read(file, part(1), named, depth + 1);
        if (!result->m_base)
            return nullptr;
        switch (result->m_base->m_kind) {
        case Kind::Grey:
            result->m_baseSize = 1;
            break;
        case Kind::Rgb:
        case Kind::Lab:
            result->m_baseSize = 3;
            break;
        case Kind::Cmyk:
            result->m_baseSize = 4;
            break;
        case Kind::Inks:
            result->m_baseSize = result->m_base->m_inks.size();
            break;
        case Kind::Indexed:
        case Kind::Pattern:
            return nullptr;
        }
        result->m_work = static_cast<qint64>(result->m_baseSize) + result->m_base->m_work;
        const Value table = file.resolved(part(3));
        if (const QByteArray* const text = table.string())
            result->m_table = *text;
        else if (const auto stream = file.stream(part(3)))
            if (const auto unpacked = file.unpacked(*stream))
                result->m_table = unpacked->bytes;
        return result;
    }
    if (name == "Separation" || name == "DeviceN") {
        result->m_kind = Kind::Inks;
        // Every space keeps its own copy of the names, also of one that many spaces share.
        const auto add = [&](const QByteArray& ink) {
            const QByteArray kept = ink.left(kLongestInk);
            if (!file.charge(kInk + kept.size()))
                return false;
            result->m_inks.push_back({QString::fromUtf8(kept), isUsualInk(ink), ink == "None"});
            return true;
        };
        const Value inks = file.resolved(part(1));
        if (const Array* const all = inks.array()) {
            for (const Value& ink : *all) {
                if (result->m_inks.size() == kMostInks || !add(file.resolved(ink).name()))
                    break;
            }
        } else {
            add(inks.name());
        }
        result->m_base = read(file, part(2), named, depth + 1);
        result->m_function = functionFrom(file, part(3), 0);
        result->m_work = 2 * static_cast<qint64>(result->m_inks.size()) +
                         (result->m_base ? result->m_base->m_work : 0) +
                         (result->m_function ? result->m_function->work() : 0);
        return result;
    }
    // A name that the page has given. Not in an array, and it cannot mean itself.
    if (parts || name.isEmpty() || !named)
        return nullptr;
    const Value& other = entry(*named, name.constData());
    return other.isNull() ? nullptr : read(file, other, nullptr, depth + 1);
}

Paint ColourSpace::first() const {
    switch (m_kind) {
    case Kind::Cmyk:
        return paint(std::array{0.0, 0.0, 0.0, 1.0});
    case Kind::Inks:
        return paint(std::vector<double>(m_inks.size(), 1.0));
    default:
        return paint({});
    }
}

Paint ColourSpace::paint(std::span<const double> values) const {
    const auto at = [&](std::size_t i) { return valueAt(values, i); };
    switch (m_kind) {
    case Kind::Grey:
        return {colourOf(at(0), at(0), at(0)), {}};
    case Kind::Rgb:
        return {colourOf(at(0), at(1), at(2)), {}};
    case Kind::Cmyk: {
        const auto light = [&](std::size_t i) {
            return (1.0 - std::clamp(at(i), 0.0, 1.0)) * (1.0 - std::clamp(at(3), 0.0, 1.0));
        };
        return {colourOf(light(0), light(1), light(2)), {}};
    }
    case Kind::Lab:
        return {fromLab(at(0), at(1), at(2)), {}};
    case Kind::Pattern: {
        Paint result = m_base ? m_base->paint(values) : Paint{};
        result.isPattern = true;
        return result;
    }
    case Kind::Indexed: {
        std::vector<double> base;
        const double index = at(0) > 0.0 ? std::min(std::floor(at(0)), 255.0) : 0.0;
        for (std::size_t i = 0; i < m_baseSize; ++i) {
            const qsizetype byte = qsizetype(index) * qsizetype(m_baseSize) + qsizetype(i);
            const double share =
                byte < m_table.size() ? static_cast<unsigned char>(m_table[byte]) / 255.0 : 0.0;
            // Bytes stand for the whole range of a value, which for Lab is not 0 to 1.
            if (m_base->m_kind == Kind::Lab)
                base.push_back(i == 0 ? share * 100.0 : share * 200.0 - 100.0);
            else
                base.push_back(share);
        }
        return m_base->paint(base);
    }
    case Kind::Inks:
        break;
    }

    Paint result;
    const std::vector<double> mixed =
        m_function ? m_function->operator()(values) : std::vector<double>{};
    if (m_base && !mixed.empty()) {
        result.colour = m_base->paint(mixed).colour;
    } else { // the more ink, the darker
        double most = 0.0;
        for (std::size_t i = 0; i < m_inks.size(); ++i)
            most = std::max(most, at(i));
        result.colour = colourOf(1.0 - most, 1.0 - most, 1.0 - most);
    }
    result.isNothing = std::ranges::all_of(m_inks, &Ink::isNothing);
    // With one ink its name counts even where there is little of it.
    int used = 0;
    for (std::size_t i = 0; i < m_inks.size(); ++i)
        if (!m_inks[i].isUsual && (m_inks.size() == 1 || at(i) > 0.0)) {
            ++used;
            result.spot = m_inks[i].name;
        }
    if (used != 1)
        result.spot.clear();
    return result;
}

} // namespace hobel::io::pdf
