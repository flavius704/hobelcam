// SPDX-License-Identifier: EUPL-1.2
#include "geom/number.h"

#include "geom/compare.h"

#include <array>
#include <cassert>
#include <charconv>
#include <cmath>
#ifdef __APPLE__
#include <cstdlib>
#include <xlocale.h>
#endif

namespace hobel::geom {
namespace {

#ifdef __APPLE__

std::size_t digitsFrom(std::string_view text, std::size_t start) {
    std::size_t end = start;
    while (end < text.size() && text[end] >= '0' && text[end] <= '9')
        ++end;
    return end - start;
}

// strtod_l also takes blanks, "inf", "nan" and "0x1p3", which from_chars refuses.
bool isPlainNumber(std::string_view text) {
    std::size_t at = text.starts_with('-') ? 1 : 0;
    const std::size_t whole = digitsFrom(text, at);
    at += whole;
    std::size_t behindPoint = 0;
    if (at < text.size() && text[at] == '.') {
        behindPoint = digitsFrom(text, at + 1);
        at += 1 + behindPoint;
    }
    if (whole + behindPoint == 0)
        return false;
    if (at < text.size() && (text[at] == 'e' || text[at] == 'E')) {
        ++at;
        if (at < text.size() && (text[at] == '+' || text[at] == '-'))
            ++at;
        const std::size_t power = digitsFrom(text, at);
        if (power == 0)
            return false;
        at += power;
    }
    return at == text.size();
}

// Apple's library has from_chars for double only since macOS 26, and strtod_l ever since. Without a
// locale it takes "C", whatever the program or the system is set to.
std::optional<double> readNumber(std::string_view text) {
    if (!isPlainNumber(text))
        return std::nullopt;
    const std::string ended(text);
    const double value = ::strtod_l(ended.c_str(), nullptr, nullptr);
    // from_chars refuses what is too small for a double, but not a zero that is written as one.
    const std::string_view digits = text.substr(0, text.find_first_of("eE"));
    if (isExactly(value, 0.0) && digits.find_first_of("123456789") != std::string_view::npos)
        return std::nullopt;
    return value;
}

#else

std::optional<double> readNumber(std::string_view text) {
    double value = 0.0;
    const char* end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end)
        return std::nullopt;
    return value;
}

#endif

} // namespace

std::string formatNumber(double value) {
    assert(std::isfinite(value));
    if (isExactly(value, 0.0))
        return "0";
    // The longest shortest form is "-2.2250738585072014e-308", 24 characters.
    std::array<char, 32> buffer{};
    const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
    assert(result.ec == std::errc{});
    return {buffer.data(), result.ptr};
}

std::optional<double> parseNumber(std::string_view text) {
    // readNumber refuses a leading plus sign, but "+5" is common in SVG and DXF.
    if (text.starts_with('+')) {
        text.remove_prefix(1);
        if (text.starts_with('-'))
            return std::nullopt;
    }
    const std::optional<double> value = readNumber(text);
    return value && std::isfinite(*value) ? value : std::nullopt;
}

} // namespace hobel::geom
