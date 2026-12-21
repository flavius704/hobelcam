// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace hobel::geom {

// Numbers in files, the protocol, the CLI and MCP go through these two
// functions, because they ignore the system locale. They live here because
// geom is the one module that all others may use.

// Shortest text that reads back as the same double. Negative zero is written as "0".
// The value must be finite.
std::string formatNumber(double value);

// Reads a complete number with a decimal point. Returns nothing for empty text,
// surrounding spaces, trailing characters, a decimal comma, infinity, NaN and
// values that do not fit a double.
std::optional<double> parseNumber(std::string_view text);

} // namespace hobel::geom
