// SPDX-License-Identifier: EUPL-1.2
#include "geom/number.h"

#include <array>
#include <cassert>
#include <charconv>
#include <cmath>

namespace hobel::geom {

std::string formatNumber(double value) {
    assert(std::isfinite(value));
    if (value == 0.0)
        return "0";
    // The longest shortest form is "-2.2250738585072014e-308", 24 characters.
    std::array<char, 32> buffer{};
    const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
    assert(result.ec == std::errc{});
    return {buffer.data(), result.ptr};
}

std::optional<double> parseNumber(std::string_view text) {
    // from_chars refuses a leading plus sign, but "+5" is common in SVG and DXF.
    if (text.starts_with('+')) {
        text.remove_prefix(1);
        if (text.starts_with('-'))
            return std::nullopt;
    }
    double value = 0.0;
    const char* end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(value))
        return std::nullopt;
    return value;
}

} // namespace hobel::geom
