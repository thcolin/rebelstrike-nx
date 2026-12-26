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
// "abi" hooks: callers keep the summary of the recompiled body.
// R2_NATIVE_HOT=0 runs the recompiled bodies, R2_NATIVE_HOT=-8003EBA8,-8003FA74 those of the addresses listed.
#include "funcs.h"
#include "hw/gx_fifo.h"

#if defined(R2_HOOK_8003FA74)  // a gen made with config/GLRE64/hooks.txt
#if defined(__SWITCH__) && !defined(RL_NX_WATCH)  // the desktop build and the store watch run the recompiled bodies
#define R2_HOT 1
#include <arm_neon.h>
#include <cstdlib>
#include <cstring>
#include <utility>

#pragma clang fp contract(off)  // no fusing beyond the explicit vfma
#endif

namespace rt {
#if defined(R2_HOT)
namespace {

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

struct Send {  // at most 32 bytes, straight into the gather buffer (64 bytes, less than 32 of them waiting)
    u8* d = g_gpCur;
    Send& b(u32 v) { return *d++ = u8(v), *this; }
    Send& word(const u8* p) { return memcpy(d, p, 4), d += 4, *this; }
    Send& w(u32 v) { return st32be(d, v), d += 4, *this; }
    ~Send() {
        g_gpCur = d;
        if (d >= g_gpLimitP) gxGatherBurst();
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

// --- matrices, vectors, quaternions ------------------------------------------------------------------------------
// GQR0 is plain floats (ctx.h gqr0Check). A matrix is 3 rows of 4; m[i] below is row i.
using Quad = float32x4_t;  // two pairs, or a matrix row
inline Ps ld(const u8* p) { return vreinterpret_f32_u8(vrev32_u8(vld1_u8(p))); }
inline Quad ldq(const u8* p) { return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(p))); }
inline float lds(const u8* p) { return bflt(ld32be(p)); }
inline Ps ldv2(const u8* p) { return ps(lds(p + 8), 1.0f); }  // the third element of a vector at p: psq_l 8(p), w = 1
inline void st(u8* p, Ps v) { vst1_u8(p, vrev32_u8(vreinterpret_u8_f32(v))); }
inline void stq(u8* p, Quad v) { vst1q_u8(p, vrev32q_u8(vreinterpretq_u8_f32(v))); }
inline void sts(u8* p, float v) { st32be(p, fbits(v)); }
inline Quad pair(Ps a, Ps b) { return vcombine_f32(a, b); }
inline Ps lo(Quad v) { return vget_low_f32(v); }
inline Ps hi(Quad v) { return vget_high_f32(v); }
inline float ps0(Ps v) { return vget_lane_f32(v, 0); }
inline float ps1(Ps v) { return vget_lane_f32(v, 1); }

// registers n to n + 3, both halves
inline void toCtx4(Ctx& c, u32 n, Quad a, Quad b) {
    const Quad f = vuzp1q_f32(a, b), p = vuzp2q_f32(a, b);
    vst1q_f64(&c.f[n], vcvt_f64_f32(lo(f)));
    vst1q_f64(&c.f[n + 2], vcvt_high_f64_f32(f));
    vst1q_f64(&c.ps1[n], vcvt_f64_f32(lo(p)));
    vst1q_f64(&c.ps1[n + 2], vcvt_high_f64_f32(p));
}
inline void toCtx2(Ctx& c, u32 n, Quad a) {
    vst1q_f64(&c.f[n], vcvt_f64_f32(vuzp1_f32(lo(a), hi(a))));
    vst1q_f64(&c.ps1[n], vcvt_f64_f32(vuzp2_f32(lo(a), hi(a))));
}

inline Ps mul(Ps a, Ps c) { return vmul_f32(a, c); }
inline Ps madd(Ps a, Ps c, Ps b) { return vfma_f32(b, a, c); }
inline Ps msub(Ps a, Ps c, Ps b) { return vfma_f32(vneg_f32(b), a, c); }
inline Ps muls0(Ps a, Ps c) { return vmul_lane_f32(a, c, 0); }
inline Ps muls1(Ps a, Ps c) { return vmul_lane_f32(a, c, 1); }
inline Ps madds0(Ps a, Ps c, Ps b) { return vfma_lane_f32(b, a, c, 0); }
inline Ps madds1(Ps a, Ps c, Ps b) { return vfma_lane_f32(b, a, c, 1); }
inline Ps merge00(Ps a, Ps b) { return vzip1_f32(a, b); }
inline Ps merge01(Ps a, Ps b) { return vcopy_lane_f32(a, 1, b, 1); }
inline Ps merge10(Ps a, Ps b) { return vext_f32(a, b, 1); }
inline Ps merge11(Ps a, Ps b) { return vzip2_f32(a, b); }
inline Ps sum0(Ps a, Ps c, Ps b) { return vcopy_lane_f32(vadd_f32(a, vrev64_f32(b)), 1, c, 1); }
inline Ps sum1(Ps a, Ps c, Ps b) { return vcopy_lane_f32(vadd_f32(vrev64_f32(a), b), 0, c, 0); }

inline u8 order(double a, double b) { return (a != a || b != b) ? 1 : a < b ? 8 : a > b ? 4 : 2; }
inline void compared(Ctx& c, u8 last) { c.fpscr = (c.fpscr & ~0xF000u) | (u32(last) << 12); }

// 0x8003EBA8: r3 = r4 * r5 for 3x4 matrices
bool mtxConcat(Ctx& c) {
    const u8 *pa = rdPtr(c.r[4], 48), *pb = rdPtr(c.r[5], 48);
    u8* pd = wrPtr(c.r[3], 48);
    if (!pa || !pb || !pd) return false;
    const Quad a0 = ldq(pa), a1 = ldq(pa + 16), a2 = ldq(pa + 32);
    const Quad b0 = ldq(pb), b1 = ldq(pb + 16), b2 = ldq(pb + 32);
    const Ps unit = ld(arenaPtr(0x8005F604u));  // 0, 1
    auto row = [&](Quad a) {
        const Quad x = vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(b0, a, 0), b1, a, 1), b2, a, 2);
        return pair(lo(x), vfma_laneq_f32(hi(x), unit, a, 3));
    };
    const Quad r0 = row(a0), r1 = row(a1), r2 = row(a2);
    stq(pd, r0), stq(pd + 16, r1), stq(pd + 32, r2);
    c.r[6] = 0x8005F604u;
    toCtx4(c, 0, pair(hi(r2), hi(a0)), pair(lo(r2), hi(a1)));
    toCtx4(c, 4, a2, b0);
    toCtx4(c, 8, b1, b2);
    toCtx2(c, 12, r0);
    vst1q_f64(&c.ps1[14], vcvt_f64_f32(vuzp2_f32(lo(r1), hi(r1))));  // f14, f15 and f31 are saved, not their ps1
    c.ps1[31] = double(ps1(unit));
    return true;
}

// 0x8003E7A0: r3 = r4 * (r5, 1)
bool mtxVec(Ctx& c) {
    const u8 *pm = rdPtr(c.r[4], 48), *pv = rdPtr(c.r[5], 12);
    u8* pd = wrPtr(c.r[3], 12);
    if (!pm || !pv || !pd) return false;
    const Quad m0 = ldq(pm), m1 = ldq(pm + 16), m2 = ldq(pm + 32);
    const Ps v = ld(pv), w = ldv2(pv);
    const Ps x = madd(w, hi(m0), mul(v, lo(m0))), y = madd(w, hi(m1), mul(v, lo(m1))), z = madd(w, hi(m2), mul(v, lo(m2)));
    const Ps x1 = sum0(x, x, x), y1 = sum0(y, y, y), z1 = sum0(z, z, z);
    st(pd, merge00(x1, y1)), sts(pd + 8, ps0(z1));
    toCtx4(c, 0, m0, m1);
    toCtx4(c, 4, m2, pair(v, w));
    toCtx2(c, 8, pair(x1, y1));
    toCtx(c, 10, z1);
    return true;
}

// 0x8003E710: r3 = r4 * (r5 * (r6, 1), 1)
bool mtxVec2(Ctx& c) {
    const u8 *pa = rdPtr(c.r[5], 48), *pv = rdPtr(c.r[6], 12), *pb = rdPtr(c.r[4], 48);
    u8* pd = wrPtr(c.r[3], 12);
    if (!pa || !pv || !pb || !pd) return false;
    const Ps v = ld(pv), w = ldv2(pv);
    const Ps x = madd(w, ld(pa + 8), mul(v, ld(pa))), y = madd(w, ld(pa + 24), mul(v, ld(pa + 16)));
    const Ps z = madd(w, ld(pa + 40), mul(v, ld(pa + 32)));
    const Ps xy = sum0(x, sum1(y, y, y), x), zw = sum0(z, w, z);
    const Quad m0 = ldq(pb), m1 = ldq(pb + 16), m2 = ldq(pb + 32);
    const Ps p = madd(zw, hi(m0), mul(xy, lo(m0))), q = madd(zw, hi(m1), mul(xy, lo(m1)));
    const Ps r = madd(zw, hi(m2), mul(xy, lo(m2)));
    const Ps p1 = sum0(p, p, p), q1 = sum0(q, q, q), r1 = sum0(r, r, r);
    st(pd, merge00(p1, q1)), sts(pd + 8, ps0(r1));
    toCtx4(c, 0, m0, m1);
    toCtx4(c, 4, m2, pair(p1, r1));
    toCtx2(c, 8, pair(xy, q1));
    toCtx(c, 10, zw);
    return true;
}

// 0x8003F0E4: r3 = is the sphere (center r3, f1 = minus its radius) inside the volume r4 (two groups of planes)
bool sphereInside(Ctx& c) {
    const u8 *pv = rdPtr(c.r[3], 12), *pm = rdPtr(c.r[4], 80);
    if (!pv || !pm) return false;
    const Ps f1 = vdup_n_f32(bflt(d2s(c.f[1])));
    const Ps xy = ld(pv), z = ldv2(pv);
    const Quad p0 = ldq(pm), p1 = ldq(pm + 16), p2 = ldq(pm + 32), p3 = ldq(pm + 48);
    auto planes = [&](Quad a, Quad b) { return madds0(hi(b), xy, madds1(lo(b), xy, madds0(hi(a), z, lo(a)))); };
    Ps d = planes(p0, p1);
    c.cr[0] = order(ps0(d), ps0(f1));
    c.cr[1] = order(ps1(d), ps0(f1));
    u8 last = c.cr[1];
    c.r[3] = 0;
    if ((c.cr[0] & c.cr[1]) == 8) {
        d = planes(p2, p3);
        const Ps s = mul(ld(pm + 64), xy), t = mul(ld(pm + 72), z);
        const Ps s1 = sum0(s, s, s), t1 = sum0(t, t, t);
        c.cr[0] = order(ps0(d), ps0(f1));
        c.cr[1] = last = order(ps1(d), ps0(f1));
        const double f9 = double(ps0(s1)) + double(ps0(t1));
        if ((c.cr[0] & c.cr[1]) == 8) {
            c.cr[0] = last = order(f9, ps0(f1));
            c.r[3] = c.cr[0] == 8;
        }
        toCtx2(c, 9, pair(s1, t1));
        c.f[9] = f9;
    }
    compared(c, last);
    toCtx4(c, 1, pair(f1, xy), pair(z, d));
    toCtx4(c, 5, pair(hi(p3), lo(p3)), pair(hi(p2), lo(p2)));
    return true;
}

// 0x8003F08C: r3 = is the point r3 at least f1 inside the frustum r4 (depth +80, then the slopes of its sides)
bool pointInside(Ctx& c) {
    const u8 *pv = rdPtr(c.r[3], 12), *pm = rdPtr(c.r[4], 100);
    if (!pv || !pm) return false;
    const double f1 = c.f[1];
    const Ps xy = ld(pv), z = ldv2(pv);
    const double far = double(lds(pm + 80)), f4 = far - f1;
    toCtx2(c, 2, pair(xy, z));
    c.f[4] = f4;
    c.ps1[4] = far;
    c.r[3] = 0;
    u8 last = c.cr[0] = order(ps0(z), f1);
    if (last == 8) {
        const Ps f5 = ld(pm + 84), f7 = ld(pm + 92);
        last = c.cr[0] = order(ps0(z), f4);
        if (last != 4) {
            toCtx(c, 5, f5);
            toCtx(c, 7, f7);
        } else {
            const Ps f6 = vneg_f32(f5), f9 = vcvt_f32_f64(vmulq_n_f64(vcvt_f64_f32(z), f1));
            const Ps side = vbsl_f32(vcgez_f32(xy), f5, f6);
            const Ps f8 = madds0(f7, z, mul(side, xy));
            c.cr[0] = order(ps0(f8), f1);
            c.cr[1] = last = order(ps1(f8), ps1(f9));
            c.r[3] = (c.cr[0] & c.cr[1]) == 8;
            toCtx4(c, 5, pair(side, f6), pair(f7, f8));
            toCtx(c, 9, f9);
        }
    }
    compared(c, last);
    return true;
}

// 0x8004136C: r4 = the 4x3 matrix r3 transposed, its first three rows scaled by r3[16] unless that is 1; returns r4
bool mtxFromObject(Ctx& c) {
    const u8* pm = rdPtr(c.r[3], 68);
    u8* pd = wrPtr(c.r[4], 48);
    if (!pm || !pd) return false;
    const Ps scale = ps(lds(pm + 64), 1.0f);
    Quad m0 = ldq(pm), m1 = ldq(pm + 16);
    Ps f4 = ld(pm + 32);
    const Ps f5 = ld(pm + 40);
    const u8 cr = c.cr[0] = order(ps0(scale), 1.0);
    compared(c, cr);
    if (!(cr & 2)) {
        m0 = vmulq_lane_f32(m0, scale, 0);
        m1 = vmulq_lane_f32(m1, scale, 0);
        f4 = mul(f4, scale);
    }
    const Ps f0 = lo(m0), f1 = hi(m0), f2 = lo(m1), f3 = hi(m1);
    const Quad r0 = pair(merge01(f0, f1), merge01(f3, f4)), r1 = pair(merge10(f0, f2), merge10(f3, f5));
    const Quad r2 = pair(merge01(f1, f2), merge01(f4, f5));
    stq(pd, r0), stq(pd + 16, r1), stq(pd + 32, r2);
    c.r[3] = c.r[4];
    toCtx4(c, 0, m0, m1);
    toCtx2(c, 4, pair(f4, f5));
    toCtx(c, 6, scale);
    toCtx4(c, 7, r0, r1);
    toCtx2(c, 11, r2);
    return true;
}

// 0x8003EB74: r3 = r4 x r5
bool vecCross(Ctx& c) {
    const u8 *pa = rdPtr(c.r[4], 12), *pb = rdPtr(c.r[5], 12);
    u8* pd = wrPtr(c.r[3], 12);
    if (!pa || !pb || !pd) return false;
    const Ps f1 = ld(pa), f2 = ld(pa + 4), f3 = ld(pb), f4 = ld(pb + 4);
    const Ps f6 = muls0(f2, f3), f7 = muls0(f4, f1);
    const Ps f5 = msub(f1, f4, mul(f2, f3)), f8 = vsub_f32(f6, f7);
    const Ps f9 = merge11(f5, f8);
    st(pd, f9), sts(pd + 8, ps0(f5));
    toCtx4(c, 1, pair(f1, f2), pair(f3, f4));
    toCtx4(c, 5, pair(f5, f6), pair(f7, f8));
    toCtx(c, 9, f9);
    return true;
}

// 0x8003E978: r3, r4 = the 3x3 part of the matrix r5 times the vectors r6, r7, plus its last column for r6 only
bool mtxVecPair(Ctx& c) {
    const u8 *pm = rdPtr(c.r[5], 48), *pu = rdPtr(c.r[6], 12), *pv = rdPtr(c.r[7], 12);
    u8 *pd = wrPtr(c.r[3], 12), *pe = wrPtr(c.r[4], 12);
    if (!pm || !pu || !pv || !pd || !pe) return false;
    const Quad m0 = ldq(pm), m1 = ldq(pm + 16);
    const Ps m2 = ld(pm + 32), f5 = ld(pm + 40);
    const Ps f0 = merge00(lo(m0), lo(m1)), f1 = merge11(lo(m0), lo(m1));
    const Ps f2 = merge00(hi(m0), hi(m1)), f3 = merge11(hi(m0), hi(m1)), f4 = merge10(m2, m2);
    const Ps f7 = ld(pu + 4), f6 = ld(pu), f11 = ld(pv + 4), f10 = ld(pv);
    const Ps f9 = madds0(f4, f6, madds0(f6, f4, madds0(f7, f5, f5)));
    const Ps f8 = madds0(f0, f6, madds0(f1, f7, madds1(f2, f7, f3)));
    const Ps f13 = madds0(f4, f10, madds0(f10, f4, muls0(f11, f5)));
    const Ps f12 = madds0(f0, f10, madds0(f1, f11, muls1(f2, f11)));
    st(pd + 4, f9), st(pd, f8);
    st(pe + 4, f13), st(pe, f12);
    toCtx4(c, 0, pair(f0, f1), pair(f2, f3));
    toCtx4(c, 4, pair(f4, f5), pair(f6, f7));
    toCtx4(c, 8, pair(f8, f9), pair(f10, f11));
    toCtx2(c, 12, pair(f12, f13));
    return true;
}

// 0x8003E244: r3 = r4 * r5 for quaternions (x, y, z, w)
bool quatMul(Ctx& c) {
    const u8 *pa = rdPtr(c.r[4], 16), *pb = rdPtr(c.r[5], 16);
    u8* pd = wrPtr(c.r[3], 16);
    if (!pa || !pb || !pd) return false;
    const Ps f1 = ld(pa), f3 = ld(pb), f2 = ld(pa + 8), f4 = ld(pb + 8);
    const Ps dotXy = mul(f1, f3), dotZw = mul(f2, f4);
    const Ps f6 = sum0(dotZw, dotZw, sum1(dotXy, dotXy, dotXy));
    const Ps f13 = merge00(f4, f3), f8 = merge10(f3, f4);
    const Ps f7 = mul(merge00(f2, f1), f8), f5 = muls1(f3, f1);
    const Ps f9 = vsub_f32(mul(merge10(f1, f2), f13), f7);
    const Ps f10 = vsub_f32(muls1(f1, f3), f5);
    const Ps f0 = vsub_f32(merge10(f6, f6), f6);
    const Ps f11 = vadd_f32(madds1(f1, f4, muls1(f3, f2)), f9);
    const Ps f12 = vadd_f32(madds1(f2, f4, muls1(f4, f2)), f10);
    st(pd, f11), st(pd + 8, merge00(f12, f0));
    toCtx4(c, 0, pair(f0, f1), pair(f2, f3));
    toCtx4(c, 4, pair(f4, f5), pair(f6, f7));
    toCtx4(c, 8, pair(f8, f9), pair(f10, f11));
    toCtx2(c, 12, pair(f12, f13));
    return true;
}

// 0x80038C48: a quaternion (r3) from the sines (r4) and cosines (r5) of three half angles
bool quatFromAngles(Ctx& c) {
    const u8 *ps_ = rdPtr(c.r[4], 12), *pc = rdPtr(c.r[5], 12);
    u8* pd = wrPtr(c.r[3], 16);
    if (!ps_ || !pc || !pd) return false;
    const Ps f0 = ld(ps_), f2 = ld(pc), f3 = vdup_n_f32(lds(pc + 8));
    const float s2 = lds(ps_ + 8);
    const Ps f1 = ps(-s2, s2), f7 = ps(s2, -s2);
    const Ps f6 = merge00(vneg_f32(f0), f2);
    const Ps f4 = mul(merge10(f2, f2), f0), f5 = mul(merge11(f0, f2), f6);
    const Ps f41 = vrev64_f32(f4), f51 = vrev64_f32(f5);
    const Ps f8 = madd(f41, f1, muls0(f4, f3)), f9 = madd(f51, f7, muls0(f5, f3));
    stq(pd, pair(f8, f9));
    toCtx4(c, 0, pair(f0, f1), pair(f2, f3));
    toCtx4(c, 4, pair(f41, f51), pair(f6, f7));
    toCtx2(c, 8, pair(f8, f9));
    return true;
}

// 0x80039038: the matrix r3 of a part of a model: scale r5, rotation r7 (quaternion), position r8, about the pivot r4
// with the offset r6
bool mtxFromParts(Ctx& c) {
    const u8 *pPivot = rdPtr(c.r[4], 12), *pScale = rdPtr(c.r[5], 12), *pOffset = rdPtr(c.r[6], 12);
    const u8 *pQuat = rdPtr(c.r[7], 16), *pPos = rdPtr(c.r[8], 12);
    u8* pd = wrPtr(c.r[3], 48);
    if (!pPivot || !pScale || !pOffset || !pQuat || !pPos || !pd) return false;
    const u8* k = arenaPtr(0x80038C28u);
    const Ps f22 = ld(k), f23 = ld(k + 8), f24 = ld(k + 16), f25 = ld(k + 24);
    const Ps q0 = ld(pQuat), q1 = ld(pQuat + 8), f26 = ld(pScale), f27 = ldv2(pScale);
    const Ps n0 = mul(q0, q0), n1 = mul(q1, q1);
    float s = 1.0f / ((ps0(n0) + ps1(n0)) + (ps0(n1) + ps1(n1)));
    s = s + s;
    const Ps a = vmul_n_f32(q0, s), b = vmul_n_f32(q1, s);
    const Ps f10a = muls1(a, q1), f11a = muls1(b, q1), f12a = muls0(a, q0), f13a = muls0(b, q0);
    const Ps f15a = mul(q1, b), f14a = mul(merge11(q0, q0), merge10(a, b));
    const Ps f16 = vsub_f32(f24, vadd_f32(merge00(f14a, f11a), mul(merge01(f15a, f12a), f23)));
    const Ps f18 = vsub_f32(f25, mul(vadd_f32(merge10(f12a, f12a), merge00(f11a, f15a)), f22));
    const Ps f20 = vadd_f32(merge01(f13a, f14a), mul(merge10(f10a, f10a), f22));
    const Ps f21 = vdup_n_f32(ps0(f24) - (ps0(f12a) + ps0(f14a)));
    const Ps f17 = ps(ps0(f13a) + ps1(f10a), ps1(f24));
    const Ps f19 = vrev64_f32(madds0(f23, f10a, f14a));
    const Ps f0 = madd(ld(pPivot), f26, ld(pOffset)), f1 = madd(ldv2(pPivot), f27, ldv2(pOffset));
    const Ps pos = ld(pPos);
    const float pos2 = lds(pPos + 8);
    auto dot = [&](Ps m, Ps n, float t) {  // the translation of a row: m . f0 + (n * f1 + t)
        const Ps u = mul(m, f0);
        return (ps0(u) + ps1(u)) + (ps0(n) * ps0(f1) + t);
    };
    const float t0 = dot(f16, f17, ps0(pos)), t1 = dot(f18, f19, ps1(pos)), t2 = dot(f20, f21, pos2);
    const Ps f8 = mul(f16, f26), f10 = mul(f18, f26), f12 = mul(f20, f26);
    const Ps f9 = vset_lane_f32(t0, mul(f17, f27), 1), f11 = vset_lane_f32(t1, mul(f19, f27), 1);
    const Ps f13 = vset_lane_f32(t2, mul(f21, f27), 1);
    stq(pd, pair(f8, f9)), stq(pd + 16, pair(f10, f11)), stq(pd + 32, pair(f12, f13));
    c.r[9] = 0x80038C28u;
    const float n17 = ps0(f17) * ps0(f1), n19 = ps0(f19) * ps0(f1), n21 = ps0(f21) * ps0(f1);
    toCtx4(c, 0, pair(f0, f1), pair(vdup_n_f32(t0), ps(n17 + ps0(pos), ps0(pos))));
    toCtx4(c, 4, pair(vdup_n_f32(t1), ps(n19 + ps1(pos), ps1(pos))), pair(vdup_n_f32(t2), ps(n21 + pos2, pos2)));
    toCtx4(c, 8, pair(f8, f9), pair(f10, f11));
    toCtx2(c, 12, pair(f12, f13));
    return true;
}

// Vector lengths, in double as the original's fmadd: frsqrte (exact here, ctx.h) and one Newton step with 3 and 0.5
struct Length {
    double x, y, z, sq, f7, f8, f9;
    double three, half;
    u8 cr;
    explicit Length(const u8* p) : x(lds(p)), y(lds(p + 4)), z(lds(p + 8)) {
        three = lds(arenaPtr(0x8005F5C8u));
        half = lds(arenaPtr(0x8005F5CCu));
        sq = __builtin_fma(z, z, __builtin_fma(y, y, x * x));
        f7 = 1.0 / __builtin_sqrt(sq);
        f8 = f7 * half;
        f9 = f7 * f7;
        cr = order(f8, f7);  // equal: 0 or infinite length
    }
    void toCtx(Ctx& c) const {
        c.cr[0] = cr;
        compared(c, cr);
        c.f[2] = c.ps1[2] = x, c.f[3] = c.ps1[3] = y, c.f[4] = c.ps1[4] = z;
        c.f[5] = c.ps1[5] = three, c.f[6] = c.ps1[6] = half;
        c.f[7] = f7, c.f[8] = f8, c.f[9] = f9;
    }
    void refine() {
        f9 = -__builtin_fma(sq, f9, -three);
        f7 = f8 * f9;
    }
};
inline void single(Ctx& c, u32 n, double v) { c.f[n] = c.ps1[n] = double(float(v)); }
inline void singles(Ctx& c, u32 n, Quad v) {  // registers n to n + 3, one value in both halves of each
    const float64x2_t a = vcvt_f64_f32(lo(v)), b = vcvt_high_f64_f32(v);
    vst1q_f64(&c.f[n], a), vst1q_f64(&c.f[n + 2], b);
    vst1q_f64(&c.ps1[n], a), vst1q_f64(&c.ps1[n + 2], b);
}

// 0x8003EDB8: f1 = |r3|
bool vecLength(Ctx& c) {
    const u8* p = rdPtr(c.r[3], 12);
    if (!p) return false;
    Length v(p);
    c.r[4] = 0x80060000u;
    c.f[1] = v.sq;
    if (!(v.cr & 2)) {
        v.refine();
        single(c, 1, v.sq * v.f7);
    }
    v.toCtx(c);
    return true;
}
// r3 = r4 / |r4|, f1 = |r4|
inline void normalize(Ctx& c, u8* pd, Length& v) {
    v.refine();
    const float x = float(v.x * v.f7), y = float(v.y * v.f7), z = float(v.z * v.f7);
    sts(pd, x), sts(pd + 4, y), sts(pd + 8, z);
    v.x = x, v.y = y, v.z = z;
    single(c, 1, v.sq * v.f7);
    v.toCtx(c);
}
// 0x8003EE04: in place, a zero vector stays
bool vecNormalize(Ctx& c) {
    u8* p = wrPtr(c.r[3], 12);
    if (!p) return false;
    Length v(p);
    c.r[4] = 0x80060000u;
    if (!(v.cr & 2)) {
        normalize(c, p, v);
    } else {
        c.f[1] = v.sq;
        v.toCtx(c);
    }
    return true;
}
// 0x8003EE74: from r4 to r3, a zero vector gives the constant at 0x8005F5D0 (0)
bool vecNormalizeTo(Ctx& c) {
    const u8* p = rdPtr(c.r[4], 12);
    u8* pd = wrPtr(c.r[3], 12);
    if (!p || !pd) return false;
    Length v(p);
    c.r[5] = 0x80060000u;
    if (!(v.cr & 2)) {
        normalize(c, pd, v);
    } else {
        c.f[1] = v.sq;
        v.toCtx(c);
        const float zero = lds(arenaPtr(0x8005F5D0u));
        for (u32 i = 0; i < 3; i++) sts(pd + 4 * i, zero);
        single(c, 2, zero);
    }
    return true;
}
// 0x8003EEF8: in place, frsqrte alone
bool vecNormalizeFast(Ctx& c) {
    u8* p = wrPtr(c.r[3], 12);
    if (!p) return false;
    const Ps v = ld(p), sq = mul(v, v);
    const double z = lds(p + 8);
    const float f3 = float(__builtin_fma(z, z, double(ps0(sq))));
    const double f2 = 1.0 / __builtin_sqrt(double(f3 + ps1(sq)));
    const Ps f0 = vcvt_f32_f64(vmulq_n_f64(vcvt_f64_f32(v), f2));
    const float f1 = float(z * f2);
    st(p, f0), sts(p + 8, f1);
    toCtx(c, 0, f0);
    single(c, 1, f1);
    c.f[2] = f2, c.ps1[2] = f3;
    single(c, 3, f3);
    return true;
}

// --- grid quads ----------------------------------------------------------------------------------------------------
// 0x8003F6F4 (16x16 points), 0x8003F804 (8x8), 0x8003F8B4 (4x4), 0x8003F934 (one 2-wide strip): triangle strips whose
// vertices are only indices, four times the same u16; r3 the first index, r4 the points per row
template <u32 Rows, u32 Points>
bool gridStrips(Ctx& c) {
    if (!Pipe::ok()) return false;
    auto twice = [](u32 v) { return (v << 16) | (v & 0xFFFF); };
    const u32 next = twice(c.r[4]);
    u32 row = twice(c.r[3]);
    if constexpr (Rows == 1) {
        Send().b(0x98).b(0).b(Points);
        Send().w(row).w(row).w(row + next).w(row + next).w(row + 0x10001).w(row + 0x10001).w(row + next + 0x10001).w(row + next + 0x10001);
        c.r[3] = row;
        c.r[4] = next;
        return true;
    }
    Pipe pipe;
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
    c.r[3] = row;
    c.r[4] = next;
    return true;
}

// --- grass tiles ---------------------------------------------------------------------------------------------------
// 0x7F36B53C: the index of tile (r4, r5) in the hash table r3 (+16 buckets, +20 their number, +24 nodes of 16 bytes: x,
// z, next, previous, index), or 0xFFFF. Every probe that fails is followed by the next one: h, h, h + 1, h, h + 4, h,
// h + 9 ... for as many probes as there are buckets, and an empty bucket does not end the search. Here the bucket h is
// read once, and where a tile was found is remembered: the chain of that bucket is read first, from the game's memory,
// so a tile that moved or left is searched again. A tile is in the table once (0x7F36B880 inserts it after a search
// that failed), so the first match is the match. r6 is the number of the probe that found it.
struct TileMemo {
    u32 table, x, z;
    u16 count, home, bucket, probe;
};
TileMemo s_tiles[1024];

constexpr u32 kNone = 0xFFFF;
struct TileTable {
    u8* const M = memBase();
    const u32 buckets, nodes;
    const u64 key;
    u32 last = kNone;  // the last node read
    // the node of the tile in a bucket's chain
    bool inBucket(u32 bucket) {
        u32 n = rd16V(M, buckets + 2 * bucket);
        while (n != kNone) {
            last = n;
            if (rd64V(M, nodes + 16 * n) == key) return true;
            n = rd16V(M, nodes + 16 * n + 8);
        }
        return false;
    }
};
bool tileFind(Ctx& c) {
    u8* const M = memBase();
    const u32 table = c.r[3], x = c.r[4], z = c.r[5];
    const u32 count = rd16V(M, table + 20);
    if (count < 3) return false;
    TileTable t{.buckets = rd32V(M, table + 16), .nodes = rd32V(M, table + 24), .key = (u64(x) << 32) | z};
    TileMemo& m = s_tiles[(x + 32 * z) % 1024];
    u32 home, probe;
    bool found = m.table == table && m.x == x && m.z == z && m.count == count && t.inBucket(m.bucket);
    if (found) {
        home = m.home, probe = m.probe;
    } else {
        home = u32(((u64(x | u32(s32(z) >> 31)) << 32) | z) % count);
        t.last = kNone;
        found = t.inBucket(home);
        const u32 homeLast = t.last;
        probe = 1;
        u32 bucket = home, lastProbe = 0;
        if (!found) {
            t.last = kNone;
            for (u32 step = 1, p = 4; p < count; step += 2, p += 2) {  // home + 1, + 4, + 9 ...
                bucket += step;
                if (bucket >= count) bucket -= count;
                const u32 before = t.last;
                t.last = kNone;
                found = t.inBucket(bucket);
                if (t.last == kNone) t.last = before;
                else lastProbe = p;
                if (found) {
                    probe = p;
                    break;
                }
            }
        }
        if (found) {
            m = {table, x, z, u16(count), u16(home), u16(bucket), u16(probe)};
        } else {
            const u32 lastHome = (count - 1) - (count % 2);  // the last odd probe reads the home bucket again
            if (homeLast != kNone && lastHome > lastProbe) t.last = homeLast;
            if (t.last == kNone) return false;  // nothing read: registers of the 64-bit division would remain
            probe = count;
        }
    }
    const u32 node = t.nodes + 16 * t.last;
    const u32 end = count - 1, offset = (end & 1) * (end >> 1) * (end >> 1) + home;  // of the probe after the last
    c.r[0] = c.lr;
    c.r[3] = found ? rd16V(M, node + 12) : kNone;
    c.r[4] = found ? t.last : offset % count;
    c.r[5] = kNone;
    c.r[6] = probe;
    c.r[7] = 16 * t.last;
    c.r[8] = kNone;
    c.r[9] = found ? 16 * t.last : offset;
    c.r[10] = t.nodes;
    c.r[11] = found ? node : count;
    c.r[12] = home;
    c.cr[0] = 2;
    c.cr[1] &= 0xFD;
    return true;
}

// --- GX register writes --------------------------------------------------------------------------------------------
// SDK functions that keep a copy of a register, change some bits and send it down the pipe. G is the SDK's state
// structure (its address is at r13 - 0x4C68); +2 is its "a draw may need a flush" flag, +0x5AC its dirty bits. A word
// that is only copied stays in guest byte order.
inline u8* gxState(const Ctx& c, u32& addr) {
    addr = rd32S(memBase(), c.r[13] - 0x4C68u);
    return g_gpLimitP && inArena(addr) ? arenaPtr(addr) : nullptr;
}
constexpr u32 kPipeBase = 0xCC010000u;

// 0x7F63A094, GXLoadTexObjPreLoaded: texture r3 with the cache regions r4 on map r5. The registers' numbers depend on
// the map: six tables of 8 bytes from r13 - 0x73B8. A palette (flag 2 clear) needs the game's callback: recompiled body.
bool gxLoadTexObj(Ctx& c) {
    u32 g;
    u8* const G = gxState(c, g);
    const u32 map = c.r[5], tables = c.r[13] - 0x73B8u + map;
    u8 *obj = wrPtr(c.r[3], 32), *region = wrPtr(c.r[4], 8);
    if (!G || !obj || !region || map > 7 || !inArena(tables) || !(obj[31] & 2)) return false;
    const u8* t = arenaPtr(tables);
    obj[0] = t[0], obj[4] = t[8], obj[8] = t[16];
    region[0] = t[24], region[4] = t[32];
    obj[12] = t[40];
    Send().b(0x61).word(obj).b(0x61).word(obj + 4).b(0x61).word(obj + 8).b(0x61).word(region).b(0x61).word(region + 4)
        .b(0x61).word(obj + 12);
    c.r[6] = ld32be(region);
    c.r[7] = ld32be(obj + 8);
    c.r[8] = ld32be(obj + 4);
    memcpy(G + 0x514 + 4 * map, obj + 8, 4);
    memcpy(G + 0x534 + 4 * map, obj, 4);
    G[0x5AF] |= 1;
    G[2] = G[3] = 0;
    c.r[0] = c.lr;
    c.r[3] = ld32be(G + 0x5AC);
    c.r[4] = g + 4 * map;
    c.r[5] = g;
    c.cr[0] = 4;
    return true;
}

// 0x7F63B978, GXSetTevOrder: stage r3, texture coordinate r4, map r5 (0x100: disabled), color r6
bool gxSetTevOrder(Ctx& c) {
    u32 g;
    u8* const G = gxState(c, g);
    const u32 stage = c.r[3], map = c.r[5], color = c.r[6];
    if (!G || stage > 15 || (color != 0xFF && color > 15)) return false;
    const u32 half = srawi(c, stage, 1);
    const u32 at = 4 * addeCarry(c, half, 0) + 0x100;  // two stages a register
    u8* const reg = G + at;
    st32be(G + 0x554 + 4 * stage, map);
    const u32 mapNo = (map & ~0x100u) < 8 ? map & ~0x100u : 0, coordOn = s32(c.r[4]) < 8, coord = coordOn ? c.r[4] : 0;
    const u32 used = ld32be(G + 0x598), bit = 1u << stage;
    st32be(G + 0x598, coordOn ? used | bit : used & ~bit);
    const u32 colorNo = color == 0xFF ? 7 : ld32be(arenaPtr(0x8004B398u + 4 * color));
    const u32 on = map != 0xFF && !(map & 0x100);
    const u32 field = (mapNo & 7) | (coord & 7) << 3 | on << 6 | (colorNo & 7) << 7;
    const u32 shift = stage & 1 ? 12 : 0;
    const u32 v = (ld32be(reg) & ~(0x3FFu << shift)) | field << shift;
    st32be(reg, v);
    Send().b(0x61).w(v);
    G[2] = G[3] = 0;
    G[0x5AF] |= 1;
    c.r[0] = ld32be(G + 0x5AC);
    c.r[3] = g;
    c.r[4] = v;
    c.r[5] = kPipeBase;
    c.r[7] = g + at;
    c.r[8] = used;
    c.r[9] = mapNo;
    c.r[10] = g + 0x598;
    c.cr[0] = map != 0xFF && (map & 0x100) ? 4 : 2;
    return true;
}

// 0x7F6370F4: the three VAT registers of each vertex format whose bit is set in +0x5AB
bool gxFlushVat(Ctx& c) {
    u32 g;
    u8* const G = gxState(c, g);
    if (!G) return false;
    u32 dirty = G[0x5AB];
    if (dirty) {
        const u32 last = 31 - u32(__builtin_clz(dirty));
        for (; dirty; dirty &= dirty - 1) {
            const u32 f = u32(__builtin_ctz(dirty));
            const u8* v = G + 4 * f;
            Send().b(0x08).b(0x70 | f).word(v + 0x1C).b(0x08).b(0x80 | f).word(v + 0x3C).b(0x08).b(0x90 | f).word(v + 0x5C);
        }
        c.r[4] = ld32be(G + 0x3C + 4 * last);
        c.r[5] = last | 0x80;
        c.r[6] = ld32be(G + 0x1C + 4 * last);
        c.r[8] = 8;
    }
    G[0x5AB] = 0;
    c.r[0] = 0;
    c.r[3] = c.r[10] = g;
    c.r[7] = kPipeBase;
    c.r[9] = 7, c.r[11] = 32, c.r[12] = 8;
    c.cr[0] = 2;
    return true;
}

// 0x7F63A8E4: the size of the texture on map r3 as the scale of texture coordinate r4 (SU_SSIZE, SU_TSIZE)
bool gxTexCoordSize(Ctx& c) {
    u32 g;
    u8* const G = gxState(c, g);
    const u32 map = c.r[3], coord = c.r[4];
    if (!G || map > 7 || coord > 7) return false;
    const u32 size = ld32be(G + 0x514 + 4 * map), mode = ld32be(G + 0x534 + 4 * map);
    u8 *const s = G + 0xB8 + 4 * coord, *const t = G + 0xD8 + 4 * coord;
    const u32 repeatS = (mode & 3) == 1, repeatT = ((mode >> 2) & 3) == 1;
    st32be(s, (ld32be(s) & 0xFFFE0000u) | repeatS << 16 | (size & 0x3FF));
    st32be(t, (ld32be(t) & 0xFFFE0000u) | repeatT << 16 | ((size >> 10) & 0x3FF));
    Send().b(0x61).word(s).b(0x61).word(t);
    G[2] = G[3] = 0;
    c.r[0] = 0;
    c.r[3] = ld32be(t);
    c.r[4] = kPipeBase;
    c.r[5] = 0x61;
    c.r[6] = repeatT;
    c.r[7] = g + 4 * coord;
    c.r[8] = g;
    c.r[9] = mode;
    c.r[10] = repeatS;
    c.ca = ((mode >> 2) & 3) <= 1;
    return true;
}

// 0x7F63C928: the matrix index registers of the positions and texture coordinates 0-3 (r3 < 5) or 4-7, to the CP and XF
bool gxMtxIndex(Ctx& c) {
    u32 g;
    u8* const G = gxState(c, g);
    if (!G) return false;
    const u32 second = s32(c.r[3]) >= 5;
    const u8* v = G + 0x80 + 4 * second;
    Send().b(0x08).b(0x30 + 0x10 * second).word(v).b(0x10).w(0x1018 + second).word(v);
    G[2] = 0, G[3] = 1;
    c.cr[0] = crS(s32(c.r[3]), 5, 0);
    c.r[0] = 1;
    c.r[3] = g;
    c.r[4] = ld32be(v);
    c.r[5] = kPipeBase;
    return true;
}

// 0x7F637410, GXSetArray: attribute r3, address r4, stride r5; the four indexed XF arrays are kept in G
bool gxSetArray(Ctx& c) {
    u32 g;
    u8* const G = gxState(c, g);
    if (!G) return false;
    const u32 array = (c.r[3] == 25 ? 10 : c.r[3]) - 9, base = c.r[4] & 0x3FFFFFFF, stride = c.r[5] & 0xFF;
    const s32 xf = s32(addCarry(c, array, 0xFFFFFFF4u));
    Send().b(0x08).b(array | 0xA0).w(base).b(0x08).b(array | 0xB0).w(stride);
    const bool kept = xf >= 0 && xf < 4;
    if (kept) st32be(G + 0x88 + 4 * xf, base), st32be(G + 0x98 + 4 * xf, stride);
    c.r[0] = kept ? 4 * u32(xf) : u32(xf);
    c.r[3] = kept ? g + 4 * u32(xf) : kPipeBase;
    c.r[4] = stride;
    c.r[6] = array;
    c.cr[0] = xf < 0 ? 8 : crS(xf, 4, 0);
    return true;
}

// --- angles, a quaternion on a vector, a sort -----------------------------------------------------------------------
// 0x8003D8A8: r3 = the sines of the angles f1, f2, f3, r4 = their cosines (the sines of the angle + pi/2). Quarter
// turns, then x + k0 x^3 + k1 x^5 on the rest.
bool sinCos3(Ctx& c) {
    u8 *ps_ = wrPtr(c.r[3], 12), *pc = wrPtr(c.r[4], 12);
    if (!ps_ || !pc) return false;
    const u8* k = arenaPtr(0x8005F594u);
    const Ps f0 = ld(k), f6 = ld(k + 8);  // k0, k1; 2 / pi, pi / 2
    const float zero = lds(k + 16);
    const Quad angle = {bflt(d2s(c.f[1])), bflt(d2s(c.f[2])), bflt(d2s(c.f[3])), 0.0f};
    if (vaddvq_u32(vmvnq_u32(vceqq_f32(angle, angle)))) return false;  // a NaN converts to another integer here
    struct Sine {
        Quad y, part, sq, a, b, turns;  // y the sine, part the sum before the last term, a and b the last products
        int32x4_t n;
    };
    auto sine = [&](Quad x) {
        Sine s;
        const uint32x4_t negative = vcltq_f32(x, vdupq_n_f32(zero));
        const Quad q = vmulq_lane_f32(vabsq_f32(x), f6, 0);
        s.n = vcvtq_s32_f32(q);
        s.turns = vcvtq_f32_s32(s.n);
        const Quad rest = vmulq_lane_f32(vsubq_f32(q, s.turns), f6, 1);
        const Quad y0 = vbslq_f32(vtstq_s32(s.n, vdupq_n_s32(1)), vsubq_f32(rest, vdupq_lane_f32(f6, 1)), rest);
        s.sq = vmulq_f32(y0, y0);
        const uint32x4_t u = vreinterpretq_u32_s32(s.n);
        const uint32x4_t flip = vshlq_n_u32(veorq_u32(vshrq_n_u32(u, 1), u), 31);  // the 2nd and 3rd quarter
        const Quad y = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(y0), flip));
        const Quad a = vmulq_f32(vmulq_lane_f32(y, f0, 0), s.sq);
        s.a = vmulq_f32(a, s.sq);
        s.b = vmulq_f32(vmulq_f32(vmulq_lane_f32(y, f0, 1), s.sq), s.sq);
        const uint32x4_t sign = vshlq_n_u32(negative, 31);
        const Quad part = vaddq_f32(y, a);
        s.part = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(part), sign));
        s.y = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(vaddq_f32(part, s.b)), sign));
        return s;
    };
    const Sine s = sine(angle);
    st(ps_, lo(s.y)), sts(ps_ + 8, vgetq_lane_f32(s.y, 2));
    const Quad shifted = vaddq_f32(angle, vdupq_lane_f32(f6, 1));
    const Sine t = sine(shifted);
    st(pc, lo(t.y)), sts(pc + 8, vgetq_lane_f32(t.y, 2));
    const u32 n0 = u32(vgetq_lane_s32(t.n, 0)), n1 = u32(vgetq_lane_s32(t.n, 1));
    compared(c, order(vgetq_lane_f32(shifted, 2), zero));
    c.r[5] = 0x8005F594u;
    c.r[6] = 36;
    c.r[7] = crPack(c.cr[0], c.cr[1], c.cr[2], c.cr[3], c.cr[4], c.cr[5], c.cr[6], c.cr[7]);
    c.r[8] = n0 ^ 0x80000000u, c.r[9] = ((n0 >> 1) ^ n0) & 1;
    c.r[10] = n1 & 1, c.r[11] = n1 ^ 0x80000000u, c.r[12] = ((n1 >> 1) ^ n1) & 1;
    const Quad y01 = vzip1q_f32(t.y, t.part), y2 = vzip2q_f32(t.y, t.part), ab01 = vzip1q_f32(t.a, t.b);
    toCtx4(c, 0, pair(f0, lo(y01)), pair(hi(y01), lo(y2)));
    c.f[4] = bdbl(rd64(0x8005F558u));  // only its ps0
    toCtx4(c, 5, pair(vdup_laneq_f32(t.sq, 0), f6), pair(vdup_laneq_f32(t.turns, 0), lo(ab01)));
    toCtx4(c, 9, pair(vdup_laneq_f32(t.sq, 1), vrev64_f32(f6)), pair(vdup_laneq_f32(t.turns, 1), hi(ab01)));
    toCtx(c, 13, vdup_laneq_f32(t.sq, 2));
    return true;
}

// 0x7F209C4C: r3 = the vector r4 turned by the quaternion r5. The quaternion is read again after each store: it may
// overlap the result.
bool quatRotate(Ctx& c) {
    const u8 *pv = rdPtr(c.r[4], 12), *pq = rdPtr(c.r[5], 16);
    u8* pd = wrPtr(c.r[3], 12);
    if (!pv || !pq || !pd) return false;
    auto fma = [](float a, float b, float x) { return __builtin_fmaf(a, b, x); };
    const float vx = lds(pv), vy = lds(pv + 4), vz = lds(pv + 8);
    float x = lds(pq), y = lds(pq + 4), z = lds(pq + 8), w = lds(pq + 12);
    // The product with the vector as a quaternion: w, x, y, z. fma(-a, b, -c) and not -fma(a, b, c): Clang compiles the
    // recompiled body's -fmaF to fnmadd, which gives +0 where the terms cancel.
    const float f8 = fma(-z, vz, -fma(x, vx, y * vy));
    const float f7 = fma(w, vx, y * vz) - z * vy;
    const float f4 = z * vx, f9 = x * vz, f10 = fma(w, vy, f4) - f9;
    const float f5 = fma(w, vz, x * vy) - y * vx;
    const float f6 = f10 * z;
    sts(pd, fma(f5, y, fma(w, f7, -(f8 * x))) - f6);
    x = lds(pq), y = lds(pq + 4), z = lds(pq + 8), w = lds(pq + 12);
    const float f11 = fma(w, f10, -(f8 * y));
    sts(pd + 4, fma(f7, z, f11) - f5 * x);
    x = lds(pq), y = lds(pq + 4), z = lds(pq + 8), w = lds(pq + 12);
    const float f8b = f8 * z, f0 = fma(w, f5, -f8b), f7b = f7 * y, f10b = fma(f10, x, f0) - f7b;
    sts(pd + 8, f10b);
    c.r[9] = c.r[3];
    single(c, 0, f0);
    singles(c, 3, Quad{vz, f4, f5, f6});
    singles(c, 7, Quad{f7b, f8b, f9, f10b});
    single(c, 11, f11), single(c, 12, y), single(c, 13, x);
    return true;
}

// 0x7F3DB6A8: the order of 127 weights (r3 + 520), largest first, as bytes at r3 + 1538, and at +1536 the number that
// reach the limit at +516. Equal weights compare by the words at +1028; where that word is 0 the weight becomes a
// constant first. An exchange sort: elements equal in both keep the order its swaps give them, so it stays one.
bool weightSort(Ctx& c) {
    u8* const M = memBase();
    constexpr u32 kCount = 127;
    const u32 base = c.r[3], weights = base + 520, ties = base + 1028, order_ = base + 1538;
    float weight[kCount];
    u64 rank[kCount];  // the weight as an integer of the same order, then the word
    const float limit = bflt(rd32V(M, base + 516));
    if (limit != limit) return false;
    const u32 none = rd32V(M, 0x7F7641C8u);
    for (u32 i = 0; i < kCount; i++) {
        const u32 tie = rd32V(M, ties + 4 * i);
        if (!tie) wr32V(M, weights + 4 * i, none);
        weight[i] = bflt(rd32V(M, weights + 4 * i));
        if (weight[i] != weight[i]) return false;
        const u32 bits = fbits(weight[i] + 0.0f);  // -0 is 0
        rank[i] = u64(bits & 0x80000000u ? ~bits : bits | 0x80000000u) << 32 | tie;
    }
    u8 place[kCount];
    for (u32 i = 0; i < kCount; i++) place[i] = u8(i);
    for (u32 i = 0; i + 1 < kCount; i++) {
        u64 best = rank[i];
        u8 at = place[i];
        for (u32 j = i + 1; j < kCount; j++)
            if (best < rank[j]) std::swap(best, rank[j]), std::swap(at, place[j]);
        place[i] = at;
    }
    for (u32 i = 0; i < kCount; i++) wr8V(M, order_ + i, place[i]);
    u32 n = 0;
    while (n < kCount && weight[place[n]] >= limit) n++;
    compared(c, n < kCount ? 8 : order(weight[place[kCount - 1]], limit));
    wr16V(M, base + 1536, n);
    c.r[3] = c.r[5] = order_;
    c.r[4] = ties;
    c.r[6] = n;
    c.r[12] = weights;
    single(c, 13, limit);
    return true;
}

}  // namespace
#endif  // R2_HOT

// address, native (hooks.txt lists the same addresses)
#define R2_NATIVES(X) \
    X(8003FA74, stripEdge) \
    X(8003FB34, stripAlong) \
    X(8003FDD0, stripBetween) \
    X(8003EBA8, mtxConcat) \
    X(8003E7A0, mtxVec) \
    X(8003E710, mtxVec2) \
    X(8003F0E4, sphereInside) \
    X(8003F08C, pointInside) \
    X(8004136C, mtxFromObject) \
    X(8003EB74, vecCross) \
    X(8003E978, mtxVecPair) \
    X(8003E244, quatMul) \
    X(80038C48, quatFromAngles) \
    X(80039038, mtxFromParts) \
    X(8003EDB8, vecLength) \
    X(8003EE04, vecNormalize) \
    X(8003EE74, vecNormalizeTo) \
    X(8003EEF8, vecNormalizeFast) \
    X(8003F6F4, (gridStrips<8, 18>)) \
    X(8003F804, (gridStrips<4, 10>)) \
    X(8003F8B4, (gridStrips<2, 6>)) \
    X(8003F934, (gridStrips<1, 4>)) \
    X(7F36B53C, tileFind) \
    X(7F63A094, gxLoadTexObj) \
    X(7F63B978, gxSetTevOrder) \
    X(7F6370F4, gxFlushVat) \
    X(7F63A8E4, gxTexCoordSize) \
    X(7F63C928, gxMtxIndex) \
    X(7F637410, gxSetArray) \
    X(8003D8A8, sinCos3) \
    X(7F209C4C, quatRotate) \
    X(7F3DB6A8, weightSort)

#if defined(R2_HOT)
namespace {
enum Routine {
#define R2_ID(addr, fn) k##addr,
    R2_NATIVES(R2_ID)
#undef R2_ID
    kRoutines
};
enum : u8 { kUnread, kNative, kRecompiled };
u8 s_state[kRoutines];
[[gnu::noinline]] bool readState(Routine r, const char* addr) {  // at the first call: settings.cfg is loaded by then
    const char* e = getenv("R2_NATIVE_HOT");
    const bool off = e && (*e == '0' || strstr(e, addr));
    s_state[r] = off ? kRecompiled : kNative;
    return !off;
}
inline bool native(Routine r, const char* addr) {
    return s_state[r] == kNative || (s_state[r] == kUnread && readState(r, addr));
}
}  // namespace
#define R2_NATIVE(addr, fn)                                          \
    void hle_##addr(Ctx& c) {                                        \
        if (native(k##addr, "-" #addr) && fn(c)) [[likely]] return;  \
        f_##addr##_orig(c);                                          \
    }
#else
#define R2_NATIVE(addr, fn) \
    void hle_##addr(Ctx& c) { f_##addr##_orig(c); }
#endif
R2_NATIVES(R2_NATIVE)

}  // namespace rt
#endif
