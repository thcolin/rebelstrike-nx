// Red Three: native forms of Rebel Strike's hottest leaf routines, most of them hand-written paired-single assembly
// (0x80038C48-0x8004136C). The recompiled bodies test the address of every element and keep the two halves of a pair
// in two scalar registers; these find the host pointers once per call and work on the pair as one NEON register.
//
// Same results, bit for bit: the operations are the recompiled body's, in its order, with its fused multiply-adds, and
// every guest register the recompiled body stores at its return is stored here too, volatile ones included (its return
// line in gen/ is the list; docs/DEBUGGING.md, "ABI-only write-back"). What differs: the bytes left below the stack
// pointer, the volatile registers a body only spills on its way to an inner tail call, and the payload of a NaN, which
// the generated C++ does not fix either (the compiler may swap the operands of an fmadd).
// switch/tools/hot_test.cpp runs both on the same inputs and compares.
//
// An operand that is not one mapped host block (a VM page not in the TLB, a range crossing a page, IO) runs the
// recompiled body (<fn>_orig), which also takes the page fault the game's handler must see. hooks.txt marks these
// "abi" hooks: callers keep the summary of the recompiled body. R2_NATIVE_HOT=0 runs the recompiled bodies.
#include "funcs.h"
#include "hw/gx_fifo.h"

#if defined(R2_HOOK_8003FA74)  // a gen made with config/GLRE64/hooks.txt
#if defined(__SWITCH__) && !defined(RL_NX_WATCH)  // the desktop build and the store watch run the recompiled bodies
#define R2_HOT 1
#include <arm_neon.h>
#include <cstdlib>

#pragma clang fp contract(off)  // no fusing beyond the explicit vfma
#endif

namespace rt {
#if defined(R2_HOT)
namespace {

int s_native = -1;  // R2_NATIVE_HOT, read at the first call (settings.cfg is loaded by then)
[[gnu::noinline]] bool nativeInit() {
    const char* e = getenv("R2_NATIVE_HOT");
    s_native = !(e && *e == '0');
    return s_native;
}
inline bool native() { return s_native > 0 || (s_native < 0 && nativeInit()); }

// Host pointer for n bytes at guest address a, or null when they are not one mapped host block (hle_mtx.cpp rangePtr)
inline const u8* rdPtr(u32 a, u32 n) {
    if (inArena(a)) [[likely]] return arenaPtr(a);
    if (const u8* p = vmHitR(a, n)) return p;
    return lcHitR(a, n);
}
inline u8* wrPtr(u32 a, u32 n) {
    if (inArena(a)) [[likely]] return arenaPtr(a);
    if (u8* p = vmHitW(a, n)) return p;
    return lcHitW(a, n);
}

// A paired single: lane 0 is ps0 (c.f), lane 1 is ps1 (c.ps1). The names and the operand order (a, c, b) are the
// instructions'.
using Ps = float32x2_t;
inline Ps ps(float a, float b) { return Ps{a, b}; }
inline Ps fromCtx(const Ctx& c, u32 n) { return ps(bflt(d2s(c.f[n])), bflt(d2s(c.ps1[n]))); }
inline void toCtx(Ctx& c, u32 n, Ps v) {
    const float64x2_t d = vcvt_f64_f32(v);
    vst1q_lane_f64(&c.f[n], d, 0);
    vst1q_lane_f64(&c.ps1[n], d, 1);
}

// --- terrain strips ----------------------------------------------------------------------------------------------
// 0x7F356B40 draws the landscape as triangle strips and calls one of three routines per strip through a pointer. Each
// writes 11-byte vertices to the gather pipe: x, height, z (s16), light and blend (u8), normal (3 s8). A grid point is
// 6 bytes: height (s16), normal x (s16, only its high byte matters but for the rounding), y, z (s8), light (u8). Near a
// change of level of detail the point is blended with the coarser level by r8 >> 11 (16-bit fraction). The formats are
// GQR1-7, set once by 0x7F3579E0 to the values below; any other value runs the recompiled body.
bool stripFormats(const Ctx& c) {
    return c.gqr[1] == 0x08070804u && c.gqr[2] == 0x07070807u && c.gqr[3] == 0x01040104u && c.gqr[4] == 0x01060106u &&
           c.gqr[5] == 0x00040004u && c.gqr[6] == 0x10050707u && c.gqr[7] == 0x00060006u;
}

constexpr u32 kBlendEnd = 0x08000000u;  // r8 from here on: the coarser level alone

// Bytes for the gather pipe, kept here and handed over in one go. sync() before anything that can run guest code.
struct Pipe {
    static constexpr u32 kKeep = 512;
    u8 buf[kKeep + 32];
    u8* d = buf;
    static bool ok() { return g_gpLimitP; }  // null: FAST PIPE off, R2_DRAW_CALLER, the oracle test
    void sync() {
        gxGatherBulk(buf, u32(d - buf));
        d = buf;
    }
    void advance(u32 n) {  // n <= 32
        d += n;
        if (d >= buf + kKeep) [[unlikely]] sync();
    }
};

struct GridPoint {
    int32x4_t n;  // height << 16, normal x << 16, normal y << 24, normal z << 24: all four over 2^24 once converted
    u32 light;
};
[[gnu::noinline]] void gridPointSlow(u32 a, u8 out[8]) {  // a page edge, a page to fault in, the locked cache
    for (u32 i = 0; i < 6; i++) out[i] = u8(rd8(a + i));
}
inline GridPoint gridPoint(Pipe& pipe, u32 a) {
    u8 tmp[8];
    const u8* q = inArena(a) ? arenaPtr(a) : vmHitR(a, 8);  // 8 bytes read, 6 used
    if (!q) [[unlikely]] {
        pipe.sync();
        gridPointSlow(a, tmp);
        q = tmp;
    }
    static const uint8x16_t kLanes = {255, 255, 1, 0, 255, 255, 3, 2, 255, 255, 255, 3, 255, 255, 255, 4};
    const uint8x8_t b = vld1_u8(q);
    return {vreinterpretq_s32_u8(vqtbl1q_u8(vcombine_u8(b, b), kLanes)), q[5]};
}
inline float32x4_t pointF(int32x4_t n) { return vcvtq_n_f32_s32(n, 24); }
inline float blendOf(u32 t) { return vcvts_n_f32_u32((t >> 11) & 0xFFFF, 16); }

// One vertex; v = height / 256, normal x, y, z
inline void stripVertex(Pipe& pipe, u32 x, u32 z, float32x4_t v, u32 light, u32 blend) {
    static const float32x4_t kScale = {128.0f, 1.0f, 1.0f, 1.0f};
    const u64 w = vget_lane_u64(vreinterpret_u64_s16(vqmovn_s32(vcvtq_s32_f32(vmulq_f32(v, kScale)))), 0);
    const u64 head = __builtin_bswap64((u64(u16(x)) << 48) | ((w & 0xFFFF) << 32) | (u64(u16(z)) << 16) | (light << 8) | blend);
    const u32 tail = u32((w >> 16) & 0xFF) | (u32(w >> 24) & 0xFF00) | (u32(w >> 48) << 16);
    memcpy(pipe.d, &head, 8);
    memcpy(pipe.d + 8, &tail, 4);  // the 4th byte is past the vertex
    pipe.advance(11);
}

// 0x8003FA74: the finest level, whose far edge sinks to height -256 (the constant at 0x8005F670) with the blend squared
bool stripEdge(Ctx& c) {
    const u32 count = c.r[5], sp = c.r[1];
    if (!count || !Pipe::ok() || !stripFormats(c)) return false;
    const u32 ptrs = rd32(sp + 8), widths = rd32(sp + 12), lefts = rd32(sp + 16);
    u32 a = rd32(ptrs + 12), left = rd32(lefts + 12);
    const u32 back = rd32(widths + 12) * 6;
    const float low = bflt(rd32(0x8005F670u));
    u32 x = c.r[3], t = c.r[8], dt = c.r[9];
    const u32 z = c.r[4], dx = c.r[6], ddt = c.r[10];
    Pipe pipe;
    float32x4_t v;
    bool sink;
    for (u32 i = count; i; i--) {
        const GridPoint p = gridPoint(pipe, a);
        v = pointF(p.n);
        sink = s32(t) > 0;
        if (sink) {
            const float s = blendOf(t), h = vgetq_lane_f32(v, 0);
            v = vsetq_lane_f32(__builtin_fmaf(low - h, s * s, h), v, 0);
        }
        stripVertex(pipe, x, z, v, p.light, 255);
        x += dx;
        t += dt;
        dt += ddt;
        a += 6;
        if (--left == 0) a -= back;
    }
    pipe.sync();
    wr32(ptrs + 12, a);
    wr32(lefts + 12, left);
    const float n = vgetq_lane_f32(v, 1);
    toCtx(c, 2, ps(vgetq_lane_f32(v, 0), sink ? __builtin_fmaf(1.0f - n, 1.0f, n) : n));
    c.r[3] = x;
    c.ca = left != 0xFFFFFFFFu;
    return true;
}

// What the two blended strips share: the vertex of the level itself, alone or on its way to the coarser one, and the
// values the recompiled bodies leave in f1, f2 and the upper halves of f28-f31 (not saved by the original)
struct Strip {
    Pipe pipe;
    float32x4_t fine, last;
    float lastScale = 1.0f, ps30;
    explicit Strip(const Ctx& c)
        : fine(vcombine_f32(fromCtx(c, 1), fromCtx(c, 2))), last(fine), ps30(bflt(d2s(c.ps1[30]))) {}
    void emit(u32 x, u32 z, float32x4_t v, u32 light, u32 blend, float scale = 1.0f) {
        last = v;
        lastScale = scale;
        stripVertex(pipe, x, z, v, light, blend);
    }
    void point(u32 x, u32 z, const GridPoint& p) {  // t <= 0
        fine = pointF(p.n);
        emit(x, z, fine, p.light, 255);
    }
    void blended(u32 x, u32 z, const GridPoint& p, float32x4_t to, float toLight, u32 t) {  // 0 < t < kBlendEnd
        const float s = blendOf(t), light = float(p.light);
        const float32x4_t v = pointF(p.n);
        fine = vfmaq_n_f32(v, vsubq_f32(to, v), s);
        ps30 = 0.5f - s;
        const u32 blend = (0x10000u - (t >> 11)) >> 8;  // (1 - s) * 256
        emit(x, z, fine, u32(__builtin_fmaf(toLight - light, s, light)), blend > 255 ? 255 : blend);
    }
    void finish(Ctx& c, u32 x, u32 left) {
        toCtx(c, 1, vget_low_f32(fine));
        toCtx(c, 2, vget_high_f32(fine));
        c.ps1[28] = 0.0;
        c.ps1[29] = 0.5;
        c.ps1[30] = double(ps30);
        c.ps1[31] = double(vgetq_lane_f32(last, 1) * lastScale);
        c.r[3] = x;
        c.ca = left != 0xFFFFFFFFu;
    }
};
// halfway between two points of the coarser level (the halving average is exact: the low bits are zero)
inline float32x4_t midF(const GridPoint& p, const GridPoint& q) { return pointF(vhaddq_s32(p.n, q.n)); }

bool stripReady(const Ctx& c) {  // 0x8005F674: 1.0, 0.5
    return c.r[5] && Pipe::ok() && stripFormats(c) && rd32(0x8005F674u) == 0x3F800000u && rd32(0x8005F678u) == 0x3F000000u;
}

// 0x8003FB34: every other vertex lies on a point of the coarser level, the ones between on the middle of two. r7 != 0
// on the outermost lines: past the blend, the middle vertex moves onto its left (r7 < 0) or right neighbour.
bool stripAlong(Ctx& c) {
    if (!stripReady(c)) return false;
    const u32 sp = c.r[1];
    const u32 ptrs = rd32(sp + 8), widths = rd32(sp + 12), lefts = rd32(sp + 16), start = rd32(sp + 20);
    u32 from = rd32(ptrs), to = rd32(ptrs + 4), a = rd32(ptrs + 12), leftTo = rd32(lefts + 4), left = rd32(lefts + 12);
    const u32 backTo = rd32(widths + 4) * 6, back = rd32(widths + 12) * 6;
    u32 x = c.r[3], t = c.r[8], dt = c.r[9], i = c.r[5];
    const u32 z = c.r[4], dx = c.r[6], ddt = c.r[10];
    const s32 side = s32(c.r[7]);
    Strip s(c);
    bool middle = start == 1;
    for (;; middle = !middle) {
        if (!middle) {
            if (s32(t) >= s32(kBlendEnd)) {
                const GridPoint p = gridPoint(s.pipe, from);
                s.fine = pointF(p.n);
                s.emit(x, z, s.fine, p.light, 0);
            } else {
                const GridPoint p = gridPoint(s.pipe, a);
                if (s32(t) <= 0) s.point(x, z, p);
                else {
                    const GridPoint q = gridPoint(s.pipe, from);
                    s.blended(x, z, p, pointF(q.n), float(q.light), t);
                }
            }
        } else if (s32(t) <= 0) {
            s.point(x, z, gridPoint(s.pipe, a));
        } else {
            GridPoint p;
            if (s32(t) < s32(kBlendEnd)) p = gridPoint(s.pipe, a);
            const GridPoint q0 = gridPoint(s.pipe, from), q1 = gridPoint(s.pipe, to);
            if (s32(t) < s32(kBlendEnd)) s.blended(x, z, p, midF(q0, q1), float(q0.light + q1.light) * 0.5f, t);
            else if (side == 0) s.emit(x, z, midF(q0, q1), (q0.light + q1.light) >> 1, 0);
            else {
                const GridPoint& q = side < 0 ? q0 : q1;
                s.emit(x + u32(side), z, pointF(q.n), q.light, 0, 0.5f);
            }
        }
        x += dx;
        t += dt;
        dt += ddt;
        a += 6;
        left--;
        if (middle) {
            from = to;
            to += 6;
            if (--leftTo == 0) to -= backTo;
            if (left == 0) a -= back;
        }
        if (--i == 0) break;
    }
    s.pipe.sync();
    wr32(ptrs, from);
    wr32(ptrs + 4, to);
    wr32(ptrs + 12, a);
    wr32(lefts + 4, leftTo);
    wr32(lefts + 12, left);
    s.finish(c, x, left);
    return true;
}

// 0x8003FDD0: the lines between two lines of the coarser level: every vertex blends to the middle of one point of the
// line above and one of the line below. r7 != 0 on the outermost lines: past the blend, the two ends move by r7.
bool stripBetween(Ctx& c) {
    if (!stripReady(c)) return false;
    const u32 sp = c.r[1];
    const u32 ptrs = rd32(sp + 8), widths = rd32(sp + 12), lefts = rd32(sp + 16), start = rd32(sp + 20);
    u32 up = rd32(ptrs), down = rd32(ptrs + 8), a = rd32(ptrs + 12);
    u32 leftUp = rd32(lefts), leftDown = rd32(lefts + 8), left = rd32(lefts + 12);
    const u32 backTo = rd32(widths) * 6, back = rd32(widths + 12) * 6;
    u32 x = c.r[3], t = c.r[8], dt = c.r[9], i = c.r[5];
    const u32 z = c.r[4], dx = c.r[6], side = c.r[7], ddt = c.r[10];
    const u32 first = x, end = x + (i - 1) * dx;
    Strip s(c);
    for (bool odd = start == 1;; odd = !odd) {
        if (odd) {
            up += 6;
            if (--leftUp == 0) up -= backTo;
        }
        if (s32(t) <= 0) {
            s.point(x, z, gridPoint(s.pipe, a));
        } else {
            GridPoint p;
            if (s32(t) < s32(kBlendEnd)) p = gridPoint(s.pipe, a);
            const GridPoint q0 = gridPoint(s.pipe, up), q1 = gridPoint(s.pipe, down);
            if (s32(t) < s32(kBlendEnd)) s.blended(x, z, p, midF(q0, q1), float(q0.light + q1.light) * 0.5f, t);
            else if (side && !odd && x == first) s.emit(x, z - side, pointF(q0.n), q0.light, 0, 0.5f);
            else if (side && !odd && x == end) s.emit(x, z + side, pointF(q1.n), q1.light, 0, 0.5f);
            else s.emit(x, z, midF(q0, q1), (q0.light + q1.light) >> 1, 0);
        }
        x += dx;
        t += dt;
        dt += ddt;
        a += 6;
        left--;
        if (odd) {
            down += 6;
            if (--leftDown == 0) down -= backTo;
            if (left == 0) a -= back;
        }
        if (--i == 0) break;
    }
    s.pipe.sync();
    wr32(ptrs, up);
    wr32(ptrs + 8, down);
    wr32(ptrs + 12, a);
    wr32(lefts, leftUp);
    wr32(lefts + 8, leftDown);
    wr32(lefts + 12, left);
    s.finish(c, x, left);
    return true;
}

// --- grid quads ----------------------------------------------------------------------------------------------------
// 0x8003F6F4 (16x16 points), 0x8003F804 (8x8), 0x8003F8B4 (4x4), 0x8003F934 (one 2-wide strip): triangle strips whose
// vertices are only indices, four times the same u16; r3 the first index, r4 the points per row
template <u32 Rows, u32 Points>
bool gridStrips(Ctx& c) {
    if (!Pipe::ok()) return false;
    Pipe pipe;
    auto twice = [](u32 v) { return (v << 16) | (v & 0xFFFF); };
    const u32 next = twice(c.r[4]);
    u32 row = twice(c.r[3]);
    for (u32 r = 0; r < Rows; r++, row += next) {
        *pipe.d = 0x98;  // GX_DRAW_TRIANGLE_STRIP, vertex format 0
        pipe.d[1] = 0, pipe.d[2] = u8(Points);
        pipe.advance(3);
        uint32x4_t v = {row, row, row + next, row + next};
        for (u32 i = 0; i < Points; i += 2) {
            vst1q_u8(pipe.d, vrev32q_u8(vreinterpretq_u8_u32(v)));
            pipe.advance(16);
            v = vaddq_u32(v, vdupq_n_u32(0x00010001u));
        }
    }
    pipe.sync();
    c.r[3] = Rows > 1 ? row : twice(c.r[3]);
    c.r[4] = next;
    return true;
}

}  // namespace
#endif  // R2_HOT

// address, native (hooks.txt lists the same addresses)
#define R2_NATIVES(X) \
    X(8003FA74, stripEdge) \
    X(8003FB34, stripAlong) \
    X(8003FDD0, stripBetween) \
    X(8003F6F4, (gridStrips<8, 18>)) \
    X(8003F804, (gridStrips<4, 10>)) \
    X(8003F8B4, (gridStrips<2, 6>)) \
    X(8003F934, (gridStrips<1, 4>))

#if defined(R2_HOT)
#define R2_NATIVE(addr, fn)                       \
    void hle_##addr(Ctx& c) {                     \
        if (native() && fn(c)) [[likely]] return; \
        f_##addr##_orig(c);                       \
    }
#else
#define R2_NATIVE(addr, fn) \
    void hle_##addr(Ctx& c) { f_##addr##_orig(c); }
#endif
R2_NATIVES(R2_NATIVE)

}  // namespace rt
#endif
