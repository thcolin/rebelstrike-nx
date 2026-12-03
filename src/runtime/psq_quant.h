// RL-NX (Stage 12): the paired-single quantization (GQR types 4-7), out of cpu.cpp so that
// switch/tools/psq_quant_test.cpp checks the very code the runtime runs. Types: 4 u8, 5 u16, 6 s8, 7 s16;
// the scale field is a 6-bit signed exponent, 2^-e on loads and 2^e on stores. The float types (0-3) stay in cpu.cpp.
#pragma once
#include <cmath>
#include <cstdint>
#include <limits>

namespace rt {
namespace psq {

inline int32_t sext6(uint32_t v) { return (v & 0x20) ? int32_t(v | ~0x3Fu) : int32_t(v); }

// GQR scale fields (6-bit signed exponents) -> 2^-e for loads, 2^e for stores. A table: ldexp
// was a hot spot (psq_l runs for most float loads in the game's vector code).
struct QuantScales {
    float load[64], store[64];
    QuantScales() {
        for (uint32_t i = 0; i < 64; i++) {
            load[i] = std::ldexp(1.0f, -sext6(i));
            store[i] = std::ldexp(1.0f, sext6(i));
        }
    }
};

// scaled in float, saturated to T (NaN gives T's minimum), truncated toward zero
template <typename T>
inline T quantize(double v, float scale) {
    float f = float(v) * scale;
    const float lo = float(std::numeric_limits<T>::min()), hi = float(std::numeric_limits<T>::max());
    if (!(f >= lo)) f = lo;  // also NaN
    if (f > hi) f = hi;
    return T(f);
}

inline uint16_t ldBe16(const uint8_t* p) { return uint16_t((uint16_t(p[0]) << 8) | p[1]); }
inline void stBe16(uint8_t* p, uint16_t v) {
    p[0] = uint8_t(v >> 8);
    p[1] = uint8_t(v);
}

// bytes of one element of quantized type T
template <uint32_t T>
constexpr uint32_t size() {
    static_assert(T >= 4 && T <= 7, "quantized types only");
    return T == 4 || T == 6 ? 1 : 2;
}
// one element at p (big-endian guest bytes), dequantized: an integer times a power of two, computed in float
template <uint32_t T>
inline float load(const uint8_t* p, float scale) {
    if constexpr (T == 4) return float(p[0]) * scale;
    else if constexpr (T == 5) return float(ldBe16(p)) * scale;
    else if constexpr (T == 6) return float(int8_t(p[0])) * scale;
    else return float(int16_t(ldBe16(p))) * scale;
}
template <uint32_t T>
inline void store(uint8_t* p, double v, float scale) {
    if constexpr (T == 4) p[0] = quantize<uint8_t>(v, scale);
    else if constexpr (T == 5) stBe16(p, quantize<uint16_t>(v, scale));
    else if constexpr (T == 6) p[0] = uint8_t(quantize<int8_t>(v, scale));
    else stBe16(p, uint16_t(quantize<int16_t>(v, scale)));
}

}  // namespace psq
}  // namespace rt
