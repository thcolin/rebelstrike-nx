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

// Red Three: the same conversions with the type t (4-7) as a value, for the inline pair in ctx.h (psqLdQi, psqStQi):
// no switch, the size and the signedness come from t's bits (t & 1: 16-bit, t & 2: signed), as Dolphin's
// GenerateQuantizedLoads picks UXTL/SXTL then UCVTF/SCVTF per type (JitArm64/JitAsm.cpp) but without its routine table.
// The GQR values are runtime values in Rebel Strike's vertex routines (f_8003FC18 ...): their callers set GQR1-7 from
// the vertex format, so the type cannot be chosen at compile time.
inline uint32_t bytesT(uint32_t t) { return 1u + (t & 1); }
// reads 2 bytes even for an 8-bit type: the caller checks 4 bytes at the pair's address
inline float loadT(const uint8_t* p, uint32_t t, float scale) {
    const uint32_t raw = (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16);
    const uint32_t sh = (t & 1) ? 16 : 24;
    const float v = (t & 2) ? float(int32_t(raw) >> sh) : float(raw >> sh);
    return v * scale;
}
inline void storeT(uint8_t* p, uint32_t t, float v, float scale) {
    static constexpr float lo[4] = {0.0f, 0.0f, -128.0f, -32768.0f}, hi[4] = {255.0f, 65535.0f, 127.0f, 32767.0f};
    float f = v * scale;
    if (!(f >= lo[t & 3])) f = lo[t & 3];  // also NaN (quantize)
    if (f > hi[t & 3]) f = hi[t & 3];
    const int32_t i = int32_t(f);  // in range: the low 8 or 16 bits are T(f)
    if (t & 1) {
        p[0] = uint8_t(i >> 8);
        p[1] = uint8_t(i);
    } else
        p[0] = uint8_t(i);
}

}  // namespace psq
}  // namespace rt
