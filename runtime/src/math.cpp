// Divider (DIVCNT, DIV_NUMER/DENOM, DIV_RESULT, DIVREM_RESULT) and square root unit (SQRTCNT, SQRT_PARAM,
// SQRT_RESULT), including the hardware's results for division by zero and overflow.

#include <limits>

#include "hw.hpp"

namespace ds {

MathUnit math;

void math_reset() { math = {}; }

void math_divide() {
    MathUnit& m = math;
    switch (m.divcnt & 3) {
        case 0: {  // 32 / 32
            const int32_t num = static_cast<int32_t>(m.numer), den = static_cast<int32_t>(m.denom);
            if (den == 0) {
                // +-1, and the upper word "inverted": 0x00000000_FFFFFFFF for -1, 0xFFFFFFFF_00000001 for +1
                m.quot = num < 0 ? static_cast<int64_t>(0xFFFFFFFF00000001ull) : 0x00000000FFFFFFFFll;
                m.rem = num;
            } else if (num == std::numeric_limits<int32_t>::min() && den == -1) {
                m.quot = 0x80000000ll;
                m.rem = 0;
            } else {
                m.quot = num / den;
                m.rem = num % den;
            }
            break;
        }
        case 1:
        case 3: {  // 64 / 32
            const int64_t num = m.numer;
            const int32_t den = static_cast<int32_t>(m.denom);
            if (den == 0) {
                m.quot = num < 0 ? 1 : -1;
                m.rem = num;
            } else if (num == std::numeric_limits<int64_t>::min() && den == -1) {
                m.quot = num;
                m.rem = 0;
            } else {
                m.quot = num / den;
                m.rem = num % den;
            }
            break;
        }
        default: {  // 64 / 64
            const int64_t num = m.numer, den = m.denom;
            if (den == 0) {
                m.quot = num < 0 ? 1 : -1;
                m.rem = num;
            } else if (num == std::numeric_limits<int64_t>::min() && den == -1) {
                m.quot = num;
                m.rem = 0;
            } else {
                m.quot = num / den;
                m.rem = num % den;
            }
            break;
        }
    }
    if (m.denom == 0) m.divcnt |= 0x4000;  // division by zero: the whole 64-bit denominator is 0
    else m.divcnt &= ~0x4000;
}

uint32_t isqrt64(uint64_t v) {
    uint64_t result = 0, bit = uint64_t{1} << 62;
    while (bit > v) bit >>= 2;
    while (bit) {
        if (v >= result + bit) {
            v -= result + bit;
            result = (result >> 1) + bit;
        } else {
            result >>= 1;
        }
        bit >>= 2;
    }
    return static_cast<uint32_t>(result);
}

void math_sqrt() {
    const uint64_t param = (math.sqrtcnt & 1) ? math.sqrt_param : static_cast<uint32_t>(math.sqrt_param);
    math.sqrt_result = isqrt64(param);
}

}  // namespace ds
