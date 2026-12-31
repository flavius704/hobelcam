// SPDX-License-Identifier: EUPL-1.2
// Another mathematics library than the system's, for finding what only holds with that one.
//
// Loaded before a test, it changes the last digit of everything that is not exact: of sine, square
// of a distance and so on here, of every sum and product through the way the processor rounds. Each
// result is as right as before, and another system could give it. What a program finds may not
// change with it. HOBEL_LAST_DIGITS chooses how, by a number from 1.
#include <cfenv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <limits>
#include <numbers>

namespace {

constexpr double kNoLimit = std::numeric_limits<double>::infinity();

std::uint64_t variant() {
    static const std::uint64_t number = [] {
        const char* const text = std::getenv("HOBEL_LAST_DIGITS");
        return text ? std::strtoull(text, nullptr, 10) : 0;
    }();
    return number;
}

// Before the program starts, so that its other threads take it over. Not downwards: there a number
// less itself is -0, which no system gives.
[[gnu::constructor]] void chooseRounding() {
    if (variant() != 0)
        std::fesetround(variant() % 3 == 2   ? FE_UPWARD
                        : variant() % 3 == 0 ? FE_TOWARDZERO
                                             : FE_TONEAREST);
}

std::uint64_t bitsOf(double x) {
    std::uint64_t bits;
    x = std::fabs(x);
    std::memcpy(&bits, &x, sizeof bits);
    return bits;
}

// One digit less, the same or one more: by chance, but always the same for the same numbers, and
// for x and -x. Not beyond the largest result there can be.
double shaken(double result, double x, double y, std::uint64_t function,
              double largest = kNoLimit) {
    // A whole number is exact: the sine of a quarter turn, the logarithm of 1000.
    if (variant() == 0 || !std::isfinite(result) || result == std::rint(result))
        return result;
    std::uint64_t hash = bitsOf(x) * 0x9E3779B97F4A7C15u;
    hash ^= bitsOf(y) * 0xC2B2AE3D27D4EB4Fu + function;
    hash ^= variant() * 0xD6E8FEB86659FD93u;
    for (int i = 0; i < 3; ++i) {
        hash ^= hash >> 32;
        hash *= 0x94D049BB133111EBu;
    }
    hash ^= hash >> 32;
    if (hash % 3 == 0)
        return result;
    const double other = std::nextafter(result, hash % 3 == 1 ? 0.0 : 2.0 * result);
    return std::fabs(other) > largest ? result : other;
}

template <typename Function> Function* systems(const char* name) {
    return reinterpret_cast<Function*>(dlsym(RTLD_NEXT, name));
}

} // namespace

extern "C" {

#define HOBEL_SHAKEN(name, number, largest)                                                        \
    double name(double x) {                                                                        \
        static double (*const real)(double) = systems<double(double)>(#name);                      \
        return shaken(real(x), x, 0.0, number, largest);                                           \
    }

// Those with f(-x) = -f(x), which libraries keep to the last digit however they round.
#define HOBEL_SHAKEN_ODD(name, number, largest)                                                    \
    double name(double x) {                                                                        \
        static double (*const real)(double) = systems<double(double)>(#name);                      \
        return std::copysign(1.0, x) * shaken(real(std::fabs(x)), x, 0.0, number, largest);        \
    }

HOBEL_SHAKEN_ODD(sin, 1, 1.0)
HOBEL_SHAKEN(cos, 2, 1.0)
HOBEL_SHAKEN_ODD(tan, 3, kNoLimit)
HOBEL_SHAKEN_ODD(asin, 4, std::numbers::pi / 2.0)
HOBEL_SHAKEN(acos, 5, std::numbers::pi)
HOBEL_SHAKEN_ODD(atan, 6, std::numbers::pi / 2.0)
HOBEL_SHAKEN(exp, 7, kNoLimit)
HOBEL_SHAKEN(exp2, 8, kNoLimit)
HOBEL_SHAKEN(log, 9, kNoLimit)
HOBEL_SHAKEN(log2, 10, kNoLimit)
HOBEL_SHAKEN(log10, 11, kNoLimit)
HOBEL_SHAKEN_ODD(cbrt, 12, kNoLimit)

// The compiler asks for both at once where a program asks for one after the other.
void sincos(double x, double* sine, double* cosine) {
    *sine = sin(x);
    *cosine = cos(x);
}

double hypot(double x, double y) {
    static double (*const real)(double, double) = systems<double(double, double)>("hypot");
    const double result = real(std::fabs(x), std::fabs(y));
    return x == 0.0 || y == 0.0 ? result : shaken(result, x, y, 13);
}

double atan2(double y, double x) {
    static double (*const real)(double, double) = systems<double(double, double)>("atan2");
    if (x == 0.0 || y == 0.0)
        return real(y, x);
    // The numbers themselves are mixed without their signs, so those of x go in on their own.
    const std::uint64_t function = x < 0.0 ? 14 : 15;
    return std::copysign(shaken(real(std::fabs(y), x), y, x, function, std::numbers::pi), y);
}

double pow(double x, double y) {
    static double (*const real)(double, double) = systems<double(double, double)>("pow");
    const double result = real(x, y);
    return y == 0.0 || y == 1.0 || y == 2.0 ? result : shaken(result, x, y, 16);
}

} // extern "C"
