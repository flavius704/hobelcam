// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <cfenv>

namespace hobel::test {

// Whether the processor rounds to the nearest number, as it does on every system. Some runs with
// other last digits (last_digits.cpp) round up or towards zero, so that sums and products come
// out differently too. Then Qt reads 0.1 as its neighbour, and what is lost by rounding stays.
// Only a test that is about just that has to ask.
inline bool roundsToNearest() {
    return std::fegetround() == FE_TONEAREST;
}

// Rounds to the nearest number while it lives: for a test that works something out itself, to
// print or to compare, and does not mean its own last digits.
class RoundToNearest {
public:
    RoundToNearest() { std::fesetround(FE_TONEAREST); }
    ~RoundToNearest() { std::fesetround(m_before); }
    RoundToNearest(const RoundToNearest&) = delete;
    RoundToNearest& operator=(const RoundToNearest&) = delete;

private:
    int m_before = std::fegetround();
};

} // namespace hobel::test
