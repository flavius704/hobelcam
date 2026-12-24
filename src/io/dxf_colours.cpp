// SPDX-License-Identifier: EUPL-1.2
#include "io/dxf_colours.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace hobel::io {

doc::Colour dxfIndexedColour(int index) {
    const auto grey = [](int level) {
        const auto value = static_cast<std::uint8_t>(level);
        return doc::Colour{value, value, value};
    };
    switch (index) {
    case 1:
        return {255, 0, 0};
    case 2:
        return {255, 255, 0};
    case 3:
        return {0, 255, 0};
    case 4:
        return {0, 255, 255};
    case 5:
        return {0, 0, 255};
    case 6:
        return {255, 0, 255};
    case 7: // white on a dark screen and black on paper. Sheets are light
        return {0, 0, 0};
    case 8:
        return grey(128);
    case 9:
        return grey(192);
    default:
        break;
    }
    if (index >= 250) {
        constexpr std::array kGreys{51, 91, 132, 173, 214, 255};
        return grey(kGreys[static_cast<std::size_t>(std::min(index, 255) - 250)]);
    }
    constexpr std::array kLevels{255, 165, 127, 76, 38};
    const int level = kLevels[static_cast<std::size_t>(index % 10 / 2)];
    const double weakest = index % 2 == 0 ? 0.0 : 0.5;
    const double hue = (index / 10 - 1) / 4.0; // 0 to 6 around the circle
    const auto channel = [&](double centre) {
        const double away = std::abs(std::remainder(hue - centre, 6.0));
        const double strength = std::clamp(2.0 - away, 0.0, 1.0);
        return static_cast<std::uint8_t>(level * (weakest + (1.0 - weakest) * strength));
    };
    return {channel(0.0), channel(2.0), channel(4.0)};
}

int nearestDxfColour(doc::Colour colour) {
    const auto far = [&](int index) {
        const doc::Colour other = dxfIndexedColour(index);
        const int red = colour.red - other.red;
        const int green = colour.green - other.green;
        const int blue = colour.blue - other.blue;
        return red * red + green * green + blue * blue;
    };
    int nearest = 1;
    for (int index = 2; index <= kDxfColours; ++index)
        if (far(index) < far(nearest))
            nearest = index;
    return nearest;
}

} // namespace hobel::io
