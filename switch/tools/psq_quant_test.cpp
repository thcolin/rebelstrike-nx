// RL-NX (Stage 12): checks psq_quant.h, the quantization psqLoadQv/psqStoreQv (cpu.cpp) run, against the
// definition written out independently: every quantized type, every scale field, chosen values (exact, fractions,
// halves, saturation at both ends, infinities, NaN, negative zero), and the big-endian layout of each element.
// Red Three: and the type-as-value forms loadT/storeT of the inline pair (ctx.h psqLdQi/psqStQi) against load<T>/store<T>.
//   c++ -std=c++20 -O2 -Isrc/runtime switch/tools/psq_quant_test.cpp -o /tmp/psq_quant_test && /tmp/psq_quant_test
#include "psq_quant.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

using namespace rt;

static int s_fail = 0;
#define CHECK(cond, ...)                         \
    do {                                         \
        if (!(cond)) {                           \
            if (s_fail++ < 20) {                 \
                std::printf("FAIL %d: ", __LINE__); \
                std::printf(__VA_ARGS__);        \
                std::printf("\n");               \
            }                                    \
        }                                        \
    } while (0)

static int exponent(uint32_t field) { return (field & 0x20) ? int(field) - 64 : int(field); }  // 6-bit signed

// store: the single-precision value times 2^e, saturated (NaN gives the minimum), truncated toward zero
template <typename T>
static T refQuantize(double v, uint32_t field) {
    const double lo = double(std::numeric_limits<T>::min()), hi = double(std::numeric_limits<T>::max());
    double d = double(float(v)) * std::ldexp(1.0, exponent(field));
    if (!(d >= lo)) d = lo;
    if (d > hi) d = hi;
    return T(std::trunc(d));
}

template <uint32_t Ty, typename T>
static void checkType(const char* name) {
    const psq::QuantScales q;
    const double vals[] = {0.0, -0.0, 1.0, -1.0, 0.25, 0.5, 0.75, 1.5, -1.5, 2.999, -2.999, 100.4, 127.0, 127.5,
                           128.0, -128.0, -128.5, -129.0, 255.0, 255.9, 256.0, 1000.0, 32767.0, 32767.9, 32768.0,
                           -32768.0, -32768.9, 65535.0, 65535.9, 65536.0, 1e10, -1e10, 1e-30, -1e-30, 3.0e38,
                           std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(),
                           std::numeric_limits<double>::quiet_NaN()};
    constexpr uint32_t n = psq::size<Ty>();
    static_assert(n == sizeof(T), "element size");
    for (uint32_t field = 0; field < 64; field++) {
        // load: every integer of the type, as big-endian bytes
        const int64_t lo = std::numeric_limits<T>::min(), hi = std::numeric_limits<T>::max();
        for (int64_t i = lo; i <= hi; i++) {
            uint8_t b[2];
            if (n == 1) b[0] = uint8_t(i);
            else b[0] = uint8_t(uint16_t(i) >> 8), b[1] = uint8_t(i);
            const float got = psq::load<Ty>(b, q.load[field]);
            const double want = std::ldexp(double(i), -exponent(field));  // exact in a float for these ranges
            CHECK(double(got) == want, "%s load field %u int %lld: %.9g, want %.9g", name, field, (long long)i, got, want);
        }
        // store: chosen values, both bytes
        for (const double v : vals) {
            uint8_t b[2] = {0xAA, 0xAA};
            psq::store<Ty>(b, v, q.store[field]);
            const T want = refQuantize<T>(v, field);
            const T got = n == 1 ? T(b[0]) : T(uint16_t((uint16_t(b[0]) << 8) | b[1]));
            CHECK(got == want, "%s store field %u value %.9g: %lld, want %lld", name, field, v, (long long)got, (long long)want);
            if (n == 1) CHECK(b[1] == 0xAA, "%s store wrote past one byte", name);
        }
        // a load then a store at the inverse scale gives the integer back (the vertex routines' round trip)
        for (int64_t i = lo; i <= hi; i += (hi - lo) / 97 + 1) {
            uint8_t b[2], c[2] = {0, 0};
            if (n == 1) b[0] = uint8_t(i);
            else b[0] = uint8_t(uint16_t(i) >> 8), b[1] = uint8_t(i);
            psq::store<Ty>(c, double(psq::load<Ty>(b, q.load[field])), q.store[field]);
            CHECK(std::memcmp(b, c, n) == 0, "%s round trip field %u int %lld", name, field, (long long)i);
        }
        // Red Three: loadT/storeT (the inline pair of ctx.h) give the bytes and values of load<T>/store<T>
        CHECK(psq::bytesT(Ty) == n, "%s bytesT", name);
        for (int64_t i = lo; i <= hi; i++) {
            uint8_t b[3] = {0, 0, 0x5A};  // a 1-byte type reads the next byte too: it must not change the value
            if (n == 1) b[0] = uint8_t(i);
            else b[0] = uint8_t(uint16_t(i) >> 8), b[1] = uint8_t(i);
            const float want = psq::load<Ty>(b, q.load[field]), got = psq::loadT(b, Ty, q.load[field]);
            CHECK(std::memcmp(&want, &got, 4) == 0, "%s loadT field %u int %lld: %.9g, want %.9g", name, field, (long long)i, got, want);
        }
        for (const double v : vals) {
            uint8_t want[3] = {0xAA, 0xAA, 0xAA}, got[3] = {0xAA, 0xAA, 0xAA};
            psq::store<Ty>(want, v, q.store[field]);
            psq::storeT(got, Ty, float(v), q.store[field]);
            CHECK(std::memcmp(want, got, 3) == 0, "%s storeT field %u value %.9g", name, field, v);
        }
    }
}

int main() {
    checkType<4, uint8_t>("u8");
    checkType<5, uint16_t>("u16");
    checkType<6, int8_t>("s8");
    checkType<7, int16_t>("s16");
    if (s_fail) {
        std::printf("psq_quant_test: %d failures\n", s_fail);
        return 1;
    }
    std::printf("psq_quant_test: ok (u8 u16 s8 s16, 64 scales each, loadT/storeT)\n");
    return 0;
}
