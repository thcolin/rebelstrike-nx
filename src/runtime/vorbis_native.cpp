// Native forms of the heavy functions of Rebel Strike's Vorbis decoder (vorbis_native.h). They read the game's
// codebooks, floors, residues and MDCT tables in place, so no stream's state is kept outside guest memory (save states,
// two streams, a stop in the middle of one: nothing to track). Every float operation is the guest's, in its order:
// switch/tools/vorbis_test.py decodes the disc's streams with both and compares every bit.
// The layouts are libvorbis 1.0's (codec_internal.h, codebook.h, mdct.h), 4 bytes a field, offsets read in the
// functions named beside them.
#include "vorbis_native.h"

#include "runtime.h"

#if defined(__aarch64__)
#include <arm_neon.h>

#pragma clang fp contract(off)

namespace rt {
namespace {

constexpr u32 kMaxChannels = 2, kMaxBlock = 2048, kMaxPosts = 65, kMaxPartitions = 256;
constexpr u32 kDecoder = 0xF8, kBlock = 92;  // sizes of the decoder object and of the vorbis_block in it
constexpr u32 kFromDb = 0x7F804BC8u;  // FLOOR_fromdB_LOOKUP[256], in the VM data

inline u32 be32(const u8* p) {
    u32 v;
    memcpy(&v, p, 4);
    return __builtin_bswap32(v);
}
inline void st32(u8* p, u32 v) {
    v = __builtin_bswap32(v);
    memcpy(p, &v, 4);
}

// The guest memory whose host addresses follow the guest's: cached MEM1, and the VM region when it is flat (ctx.h
// kVmFlat). The game's HeapAlloc (0x8000CF84) puts its decoders in the virtual heap first, at 0x7E000000. direct: n
// bytes from a lie in one of the two; everything a decoder points to is in the decoder or in its heap, one block each.
inline bool direct(u32 a, u32 n) {
    const auto inside = [&](u32 base, u32 len) { return a - base < len && n <= len - (a - base); };
    return inside(0x80000000u, kMem1Mapped) || (kVmFlat && inside(kVmStart, kVmLen));
}
inline u8* at(u32 a) {
#if defined(__SWITCH__)
    return arenaPtr(a);
#else
    return memPtr(a);
#endif
}
inline u32 word(u32 a) { return be32(at(a)); }
inline u8* ptrAt(u32 a) { return at(word(a)); }

using P = float32x2_t;
inline P ldBe(const u8* p) { return vreinterpret_f32_u8(vrev32_u8(vld1_u8(p))); }
inline float32x4_t ldBeQ(const u8* p) { return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(p))); }
inline void stBeQ(u8* p, float32x4_t v) { vst1q_u8(p, vrev32q_u8(vreinterpretq_u8_f32(v))); }

// --- the packet's bits (oggpack_look 0x7F615FB4, oggpack_read 0x7F616090) -------------------------------------------
struct Bits {
    const u8* base;
    u32 pos, end;  // in bits
    u32 peek(u32 n) const {
        u64 v;
        memcpy(&v, base + (pos >> 3), 8);
        return u32(v >> (pos & 7)) & u32((u64(1) << n) - 1);
    }
    s32 look(u32 n) const { return n && pos + n > end ? -1 : s32(peek(n)); }
    u32 read(u32 n) {  // unchecked past the end of the packet, like the guest's
        const u32 v = peek(n);
        pos += n;
        return v;
    }
};

// --- codebooks ------------------------------------------------------------------------------------------------------
constexpr u32 kBookSize = 44;
struct Book {
    u32 dim, used, firstBits, maxBits;
    const u8 *values, *codes, *index, *lengths, *first;
    explicit Book(const u8* b)
        : dim(be32(b)), used(be32(b + 8)), firstBits(be32(b + 36)), maxBits(be32(b + 40)), values(at(be32(b + 16))),
          codes(at(be32(b + 20))), index(at(be32(b + 24))), lengths(at(be32(b + 28))),
          first(at(be32(b + 32))) {}

    // decode_packed_entry_number 0x7F60C2AC
    s32 entry(Bits& in) const {
        s32 lo = 0, hi = s32(used);
        if (const s32 k = in.look(firstBits); k >= 0) {
            const u32 e = be32(first + 4 * k);
            if (!(e & 0x80000000u)) {
                if (e == 0) return -1;
                in.pos += lengths[e - 1];
                return s32(e - 1);
            }
            lo = (e >> 15) & 0x7FFF;
            hi = s32(used - (e & 0x7FFF));
        }
        u32 n = maxBits;
        s32 bits = in.look(n);
        while (bits < 0 && n > 1) bits = in.look(--n);
        if (bits < 0) return -1;
        const u32 code = __builtin_bitreverse32(u32(bits));
        while (hi - lo > 1) {
            const s32 half = (hi - lo) >> 1;
            if (be32(codes + 4 * (lo + half)) > code) hi -= half;
            else lo += half;
        }
        if (lengths[lo] <= n) {
            in.pos += lengths[lo];
            return lo;
        }
        in.pos += n;
        return -1;
    }
    // vorbis_book_decode 0x7F60C54C
    s32 decode(Bits& in) const {
        const s32 e = entry(in);
        return e < 0 ? e : s32(be32(index + 4 * e));
    }
    // vorbis_book_decodev_add 0x7F60C864; with interleaved channels also vorbis_book_decodevv_add 0x7F60CF18
    bool add(Bits& in, float* out, u32 n) const {
        for (const float* stop = out + n; out < stop; out += dim) {
            const s32 e = entry(in);
            if (e < 0) return false;
            const u8* v = values + 4 * dim * u32(e);
            u32 i = 0;
            for (; i + 2 <= dim; i += 2) vst1_f32(out + i, vadd_f32(vld1_f32(out + i), ldBe(v + 4 * i)));
            for (; i < dim; i++) {
                const u32 b = be32(v + 4 * i);
                float f;
                memcpy(&f, &b, 4);
                out[i] += f;
            }
        }
        return true;
    }
};

// --- floor 1 --------------------------------------------------------------------------------------------------------
inline u32 bitsFor(u32 v) { return v ? 32 - u32(__builtin_clz(v)) : 0; }  // ilog 0x7F611CCC

// render_point 0x7F61497C
inline s32 renderPoint(s32 x0, s32 x1, s32 y0, s32 y1, s32 x) {
    y0 &= 0x7FFF;
    y1 &= 0x7FFF;
    const s32 dy = y1 - y0, off = (dy < 0 ? -dy : dy) * (x - x0) / (x1 - x0);
    return dy < 0 ? y0 - off : y0 + off;
}

// floor1_inverse1 0x7F614C48: the posts' heights into fit; false: the floor is unused
bool floorPosts(Bits& in, const u8* look, const u8* books, s32* fit) {
    const u8* info = at(be32(look + 1296));
    const s32 quant = s32(be32(look + 1292));
    const u32 posts = be32(look + 1284);
    if (in.read(1) != 1) return false;
    fit[0] = s32(in.read(bitsFor(u32(quant - 1))));
    fit[1] = s32(in.read(bitsFor(u32(quant - 1))));
    const u32 partitions = be32(info);
    for (u32 i = 0, j = 2; i < partitions; i++) {
        const u32 cls = be32(info + 4 + 4 * i), dim = be32(info + 128 + 4 * cls), sub = be32(info + 192 + 4 * cls);
        s32 val = 0;
        if (sub) {
            val = Book(books + kBookSize * be32(info + 256 + 4 * cls)).decode(in);
            if (val == -1) return false;
        }
        for (u32 k = 0; k < dim; k++) {
            const s32 book = s32(be32(info + 320 + 32 * cls + 4 * (u32(val) & ((1u << sub) - 1))));
            val >>= sub;
            s32 y = 0;
            if (book >= 0) {
                y = Book(books + kBookSize * u32(book)).decode(in);
                if (y == -1) return false;
            }
            fit[j + k] = y;
        }
        j += dim;
    }
    const auto post = [&](u32 i) { return s32(be32(info + 836 + 4 * i)); };
    for (u32 i = 2; i < posts; i++) {
        const u32 lo = be32(look + 1032 + 4 * (i - 2)), hi = be32(look + 780 + 4 * (i - 2));
        const s32 predicted = renderPoint(post(lo), post(hi), fit[lo], fit[hi], post(i));
        const s32 hiroom = quant - predicted, loroom = predicted, room = (hiroom < loroom ? hiroom : loroom) * 2;
        s32 val = fit[i];
        if (val) {
            if (val >= room) val = hiroom > loroom ? val - loroom : -1 - (val - hiroom);
            else val = val & 1 ? -((val + 1) >> 1) : val >> 1;
            fit[i] = val + predicted;
            fit[lo] &= 0x7FFF;
            fit[hi] &= 0x7FFF;
        } else {
            fit[i] = predicted | 0x8000;
        }
    }
    return true;
}

// floor1_inverse2 0x7F61529C with render_line 0x7F614A5C: d *= the floor's curve
void floorCurve(const u8* look, const s32* fit, const float* fromDb, float* d, s32 n) {
    const u8* info = at(be32(look + 1296));
    const s32 mult = s32(be32(info + 832));
    const u32 posts = be32(look + 1284);
    s32 lx = 0, ly = fit[0] * mult;
    for (u32 j = 1; j < posts; j++) {
        const u32 cur = be32(look + 260 + 4 * j);
        if ((fit[cur] & 0x7FFF) != fit[cur]) continue;
        const s32 hy = fit[cur] * mult, hx = s32(be32(info + 836 + 4 * cur));
        const s32 dy = hy - ly, adx = hx - lx, base = dy / adx, up = dy < 0 ? base - 1 : base + 1;
        const s32 ady = (dy < 0 ? -dy : dy) - (base * adx < 0 ? -(base * adx) : base * adx);
        s32 y = ly, err = 0;
        for (s32 x = lx; x < hx && x < n; x++) {
            d[x] *= fromDb[y & 0xFF];
            err += ady;
            const bool step = err >= adx;
            err -= step ? adx : 0;
            y += step ? up : base;
        }
        lx = hx;
        ly = hy;
    }
    const float level = fromDb[ly & 0xFF];
    for (s32 x = lx; x < n; x++) d[x] *= level;
}

// --- residues 1 and 2 (_01inverse 0x7F612468, res2_inverse 0x7F612B9C) ------------------------------------------------
// out: the channels to fill, one array each. Residue 2 is residue 1 on its channels interleaved in one array.
void residue(Bits& in, const u8* look, float* const* out, u32 channels) {
    const u8* info = at(be32(look));
    const u32 stages = be32(look + 8), begin = be32(info), group = be32(info + 8);
    const Book phrase(at(be32(look + 16)));
    const u8 *parts = at(be32(look + 20)), *map = at(be32(look + 28));
    const u32 count = (be32(info + 4) - begin) / group;
    const u8* classes[kMaxChannels][kMaxPartitions];  // the decodemap row of each phrase
    for (u32 s = 0; s < stages; s++) {
        for (u32 i = 0, l = 0; i < count; l++) {
            if (s == 0)
                for (u32 ch = 0; ch < channels; ch++) {
                    const s32 k = phrase.decode(in);
                    if (k == -1) return;
                    const u32 row = be32(map + 4 * k);
                    if (!row) return;
                    classes[ch][l] = at(row);
                }
            for (u32 k = 0; k < phrase.dim && i < count; k++, i++)
                for (u32 ch = 0; ch < channels; ch++) {
                    const u32 cls = be32(classes[ch][l] + 4 * k);
                    if (!(be32(info + 20 + 4 * cls) >> s & 1)) continue;
                    const u32 book = be32(at(be32(parts + 4 * cls)) + 4 * s);
                    if (book && !Book(at(book)).add(in, out[ch] + begin + i * group, group)) return;
                }
        }
    }
}

// --- MDCT (mdct_backward 0x7F615C40): hand-written paired singles in the guest, here one P for each pair -------------
constexpr P kPlusMinus = {1.f, -1.f}, kMinusPlus = {-1.f, 1.f};
constexpr float kPi1 = 0x1.d906bcp-1f, kPi2 = 0x1.6a09e6p-1f, kPi3 = 0x1.87de2ap-2f;  // cPI1_8, cPI2_8, cPI3_8
inline P swap(P a) { return vrev64_f32(a); }                             // ps_merge10 a,a
inline P merge10(P a, P b) { return vext_f32(a, b, 1); }
inline P sums(P a, P u, P b, P v) { return vpadd_f32(vmul_f32(a, u), vmul_f32(b, v)); }  // ps_mul x2, ps_sum0, ps_sum1
inline P rotate(P d, P u, P v) { return sums(d, u, d, v); }
inline P part(P& a, P b) {  // a + b in a, a - b returned
    const P d = vsub_f32(a, b);
    a = vadd_f32(a, b);
    return d;
}

// mdct_butterfly_first 0x7F615804 (step 4), mdct_butterfly_generic 0x7F61593C (step: floats between two twiddles)
void butterfly(const u8* t, float* x, u32 points, u32 step) {
    float *x1 = x + points - 8, *x2 = x + points / 2 - 8;
    for (; x2 >= x; x1 -= 8, x2 -= 8)
        for (int k = 6; k >= 0; k -= 2, t += 4 * step) {
            const P w = ldBe(t);
            P a = vld1_f32(x1 + k);
            const P d = part(a, vld1_f32(x2 + k));
            vst1_f32(x1 + k, a);
            vst1_f32(x2 + k, rotate(d, w, vmul_f32(swap(w), kMinusPlus)));
        }
}

inline void butterfly8(P* f) {
    P a = f[3], s = f[2];
    const P b = part(a, f[1]), d = swap(part(s, f[0]));
    f[0] = vfma_f32(b, d, kPlusMinus);
    f[1] = vfma_f32(b, d, kMinusPlus);
    f[2] = vsub_f32(a, s);
    f[3] = vadd_f32(a, s);
}
inline void butterfly16(P* f) {
    const P c = vdup_n_f32(kPi2);
    P d = vsub_f32(f[0], f[4]);
    f[4] = vadd_f32(f[4], f[0]);
    f[0] = vfma_f32(vmul_lane_f32(c, d, 1), vmul_lane_f32(kPlusMinus, d, 0), c);
    d = vsub_f32(merge10(f[1], f[5]), merge10(f[5], f[1]));
    f[5] = vadd_f32(f[5], f[1]);
    f[1] = d;
    d = part(f[6], f[2]);
    f[2] = vfma_f32(vmul_lane_f32(c, d, 0), vmul_lane_f32(kMinusPlus, d, 1), c);
    f[3] = part(f[7], f[3]);
    butterfly8(f);
    butterfly8(f + 4);
}
// mdct_butterfly_32 0x7F615510
void butterfly32(float* x) {
    P f[16];
    for (int i = 0; i < 16; i++) f[i] = vld1_f32(x + 2 * i);
    f[7] = part(f[15], f[7]);
    f[6] = rotate(part(f[14], f[6]), P{kPi1, -kPi3}, P{kPi3, kPi1});
    f[5] = rotate(part(f[13], f[5]), P{kPi2, -kPi2}, P{kPi2, kPi2});
    f[4] = rotate(part(f[12], f[4]), P{kPi3, -kPi1}, P{kPi1, kPi3});
    const P d3 = vsub_f32(merge10(f[3], f[11]), merge10(f[11], f[3]));
    f[11] = vadd_f32(f[11], f[3]);
    f[3] = d3;
    P d = part(f[2], f[10]);
    f[10] = f[2];
    f[2] = rotate(d, P{kPi3, kPi1}, P{-kPi1, kPi3});
    d = part(f[1], f[9]);
    f[9] = f[1];
    f[1] = rotate(d, P{kPi2, kPi2}, P{-kPi2, kPi2});
    d = part(f[0], f[8]);
    f[8] = f[0];
    f[0] = rotate(d, P{kPi1, kPi3}, P{-kPi3, kPi1});
    butterfly16(f);
    butterfly16(f + 8);
    for (int i = 0; i < 16; i++) vst1_f32(x + 2 * i, f[i]);
}

// mdct_bitreverse 0x7F615A84; the table holds byte offsets
void bitreverse(const u8* t, const u8* bit, float* w0, u32 n) {
    const u8* x = reinterpret_cast<const u8*>(w0 + n / 2);
    float* w1 = w0 + n / 2;
    const auto one = [&](float* lo, float* hi) {
        const P tw = ldBe(t);
        const P x0 = vld1_f32(reinterpret_cast<const float*>(x + be32(bit)));
        const P x1 = vld1_f32(reinterpret_cast<const float*>(x + be32(bit + 4)));
        const P r = rotate(vfma_f32(x0, x1, kPlusMinus), tw, vmul_f32(swap(tw), kPlusMinus));
        const P h = swap(vmul_n_f32(vfma_f32(x0, x1, kMinusPlus), 0.5f));
        const P up = {vget_lane_f32(h, 0), vget_lane_f32(r, 1)}, down = {vget_lane_f32(r, 0), vget_lane_f32(h, 1)};
        vst1_f32(lo, vadd_f32(h, r));
        vst1_f32(hi, vsub_f32(up, down));
        t += 8;
        bit += 8;
    };
    do {
        w1 -= 4;
        one(w0, w1 + 2);
        one(w0 + 2, w1);
        w0 += 4;
    } while (w0 < w1);
}

void mdct(const u8* init, const float* in, float* out) {
    const u32 n = be32(init), n2 = n / 2, n4 = n / 4;
    const u8 *trig = at(be32(init + 8)), *t = trig + 4 * n4;
    float* o = out + n2 + n4;
    for (s32 i = s32(n2) - 7; i >= 0; i -= 8, t += 16) {
        const P a = {in[i], in[i + 2]}, b = {in[i + 4], in[i + 6]}, ta = ldBe(t + 8), tb = ldBe(t);
        o -= 4;
        vst1_f32(o, vfma_lane_f32(vmul_lane_f32(vneg_f32(a), ta, 0), (P{-in[i + 2], in[i]}), ta, 1));
        vst1_f32(o + 2, vfma_lane_f32(vmul_lane_f32(vneg_f32(b), tb, 0), (P{-in[i + 6], in[i + 4]}), tb, 1));
    }
    t = trig + 4 * n4;
    o = out + n2 + n4;
    for (s32 i = s32(n2) - 8; i >= 0; i -= 8, o += 4) {
        t -= 16;
        const P ta = ldBe(t), tb = ldBe(t + 8);
        vst1_f32(o, vfma_n_f32(vmul_n_f32(swap(tb), in[i + 4]), vmul_f32(tb, kPlusMinus), in[i + 6]));
        vst1_f32(o + 2, vfma_n_f32(vmul_n_f32(swap(ta), in[i]), vmul_f32(ta, kPlusMinus), in[i + 2]));
    }

    // mdct_butterflies 0x7F615B80
    const s32 stages = s32(be32(init + 4)) - 6;
    float* x = out + n2;
    if (stages > 0) butterfly(trig, x, n2, 4);
    for (s32 i = 1; i < stages; i++)
        for (u32 j = 0; j < 1u << i; j++) butterfly(trig, x + (n2 >> i) * j, n2 >> i, 4u << i);
    for (u32 j = 0; j < n2; j += 32) butterfly32(x + j);
    bitreverse(trig + 4 * n, at(be32(init + 12)), out, n);

    t = trig + 4 * n2;
    float *o1 = out + n2 + n4, *o2 = o1;
    const float* i = out;
    do {
        const P t0 = ldBe(t), t1 = ldBe(t + 8), t2 = ldBe(t + 16), t3 = ldBe(t + 24);
        const P a = vld1_f32(i), b = vld1_f32(i + 2), c = vld1_f32(i + 4), d = vld1_f32(i + 6);
        const auto turned = [](P w) { return vmul_f32(swap(w), kPlusMinus); };
        o1 -= 4;
        vst1_f32(o1, sums(d, turned(t3), c, turned(t2)));
        vst1_f32(o1 + 2, sums(b, turned(t1), a, turned(t0)));
        vst1_f32(o2, vneg_f32(sums(a, t0, b, t1)));
        vst1_f32(o2 + 2, vneg_f32(sums(c, t2, d, t3)));
        i += 8;
        t += 32;
        o2 += 4;
    } while (i < o1);

    const float* from = out + n2 + n4;
    float *down = out + n4, *up = down;
    do {
        from -= 4;
        down -= 4;
        const P a = vld1_f32(from), b = vld1_f32(from + 2);
        vst1_f32(down, a);
        vst1_f32(down + 2, b);
        vst1_f32(up, swap(vneg_f32(b)));
        vst1_f32(up + 2, swap(vneg_f32(a)));
        up += 4;
    } while (up < from);
    from = down = out + n2 + n4;
    do {
        down -= 4;
        const P a = vld1_f32(from), b = vld1_f32(from + 2);
        vst1_f32(down, swap(b));
        vst1_f32(down + 2, swap(a));
        from += 4;
    } while (down > out + n2);
}

// _vorbis_apply_window 0x7F60E9F4, the result into guest memory at d
void window(const float* s, u8* d, const u8* windows, const u8* sizes, u32 lW, u32 w, u32 nW) {
    if (!w) lW = nW = 0;
    const u32 n = be32(sizes + 4 * w), ln = be32(sizes + 4 * lW), rn = be32(sizes + 4 * nW);
    const u32 left = n / 4 - ln / 4, right = n / 2 + n / 4 - rn / 4;
    const u8 *wl = at(be32(windows + 4 * lW)), *wr = at(be32(windows + 4 * nW)) + 4 * (rn / 2);
    memset(d, 0, 4 * left);
    u32 i = left;
    for (; i < left + ln / 2; i += 4, wl += 16) stBeQ(d + 4 * i, vmulq_f32(vld1q_f32(s + i), ldBeQ(wl)));
    for (; i < right; i += 4) stBeQ(d + 4 * i, vld1q_f32(s + i));
    for (; i < right + rn / 2; i += 4) {
        wr -= 16;
        const float32x4_t v = vrev64q_f32(ldBeQ(wr));
        stBeQ(d + 4 * i, vmulq_f32(vld1q_f32(s + i), vextq_f32(v, v, 2)));
    }
    memset(d + 4 * i, 0, 4 * (n - i));
}

bool blockSizeOk(u32 n) { return n >= 64 && n <= kMaxBlock && !(n & (n - 1)); }

bool refused(const char* what, u32 a = 0) {
    static bool said = false;
    if (!said) logf("stream", "%s (%08X): the game's own Vorbis code decodes it", what, a);
    said = true;
    return false;
}

}  // namespace

bool vorbisInverse(Ctx& c) {
    const u32 dec = c.r[3], vb = c.r[4];
    if (!direct(dec, kDecoder) || !direct(vb, kBlock)) return refused("a decoder in paged memory", dec);
    if (!direct(word(dec + 8), word(dec + 12))) return refused("a heap in paged memory", word(dec + 8));
    const u32 state = word(vb + 48), packet = word(vb + 12), packetSize = word(vb + 20);
    if (!direct(packet, packetSize + 16)) return refused("a packet in paged memory", packet);  // (the reader looks past its end)
    const u8* map = at(c.r[5]);
    const u32 channels = word(word(state) + 4), mask = word(state + 84);
    const u8 *setup = ptrAt(word(state) + 28), *back = ptrAt(state + 80);
    const u32 w = word(vb + 28), n = be32(setup + 4 * w);
    if (channels < 1 || channels > kMaxChannels || be32(map) != 1 || !blockSizeOk(be32(setup)) || !blockSizeOk(be32(setup + 4)))
        return refused("channels, submaps or block sizes it does not know");
    const u32 floorNo = be32(map + 1028), residueNo = be32(map + 1092), type = be32(setup + 1312 + 4 * residueNo);
    const u8* floor = at(be32(at(be32(back + 20)) + 4 * floorNo));
    const u8* res = at(be32(at(be32(back + 24)) + 4 * residueNo));
    if (be32(setup + 800 + 4 * floorNo) != 1 || (type != 1 && type != 2)) return refused("a floor or residue type it does not know");
    const u8* resInfo = at(be32(res));
    const u32 begin = be32(resInfo), end = be32(resInfo + 4), group = be32(resInfo + 8), wide = type == 2 ? channels : 1;
    if (be32(floor + 1284) > kMaxPosts || begin > end || end > wide * n / 2 || !group || (end - begin) / group > kMaxPartitions ||
        (begin | group) % wide)
        return refused("floor or residue sizes it does not know");
    static float fromDb[256];
    if (fromDb[255] == 0.f)  // (read as the guest does: it may page the table in, and take interrupts there)
        for (u32 i = 0; i < 256; i++) {
            const u32 v = rd32(kFromDb + 4 * i);
            memcpy(&fromDb[i], &v, 4);
        }

    st32(at(vb + 36), n);  // pcmend
    Bits in = {at(packet), word(vb + 4) * 8 + word(vb + 8), packetSize * 8};
    s32 fit[kMaxChannels][kMaxPosts];
    bool curve[kMaxChannels], used[kMaxChannels];
    for (u32 ch = 0; ch < channels; ch++)
        used[ch] = curve[ch] = floorPosts(in, floor, at(be32(setup + 2848)), fit[ch]);
    const u32 steps = be32(map + 1156);
    const auto pair = [&](u32 i, u32& m, u32& a) {
        m = be32(map + 1160 + 4 * i) % kMaxChannels;
        a = be32(map + 2184 + 4 * i) % kMaxChannels;
    };
    for (u32 i = 0, m, a; i < steps; i++) {
        pair(i, m, a);
        if (used[m] || used[a]) used[m] = used[a] = true;
    }

    constexpr u32 kSlack = 64;  // a book's last vector may pass the end of its partition
    alignas(16) float spec[kMaxChannels][kMaxBlock / 2 + kSlack], pcm[kMaxBlock];
    if (type == 2) {
        if (used[0] || used[channels - 1]) {
            alignas(16) float both[kMaxChannels * kMaxBlock / 2 + kSlack];
            memset(both, 0, wide * n / 2 * 4);
            float* const out = both;
            residue(in, res, &out, 1);
            if (channels == 1) memcpy(spec[0], both, n / 2 * 4);
            else
                for (u32 i = 0; i < n / 2; i += 4) {
                    const float32x4x2_t v = vld2q_f32(both + 2 * i);
                    vst1q_f32(spec[0] + i, v.val[0]);
                    vst1q_f32(spec[1] + i, v.val[1]);
                }
        }
    } else {
        float* out[kMaxChannels];
        u32 count = 0;
        for (u32 ch = 0; ch < channels; ch++) {
            memset(spec[ch], 0, n / 2 * 4);
            if (used[ch]) out[count++] = spec[ch];
        }
        if (count) residue(in, res, out, count);
    }
    for (u32 i = steps, m, a; i-- > 0;) {
        pair(i, m, a);
        if (!used[m]) continue;  // both are zero
        for (u32 k = 0; k < n / 2; k += 4) {
            const float32x4_t mag = vld1q_f32(spec[m] + k), ang = vld1q_f32(spec[a] + k);
            const uint32x4_t up = vcgtzq_f32(ang), same = vceqq_u32(vcgtzq_f32(mag), up);
            const float32x4_t sum = vbslq_f32(same, vsubq_f32(mag, ang), vaddq_f32(mag, ang));
            vst1q_f32(spec[m] + k, vbslq_f32(up, mag, sum));
            vst1q_f32(spec[a] + k, vbslq_f32(up, sum, mag));
        }
    }
    for (u32 ch = 0; ch < channels; ch++) {
        if (!(mask >> ch & 1)) continue;
        u8* d = ptrAt(word(vb) + 4 * ch);
        if (!used[ch]) {
            memset(d, 0, 4 * n);
            continue;
        }
        if (curve[ch]) floorCurve(floor, fit[ch], fromDb, spec[ch], s32(n / 2));
        else memset(spec[ch], 0, n / 2 * 4);
        mdct(ptrAt(be32(back + 8 + 4 * w)), spec[ch], pcm);
        window(pcm, d, back, setup, word(vb + 24), w, word(vb + 32));
    }
    c.r[3] = 0;
    return true;
}

bool vorbisBlockin(Ctx& c) {
    if (!direct(c.r[3], 88) || !direct(c.r[4], kBlock)) return refused("a decoder in paged memory", c.r[3]);
    if (!direct(word(c.r[3] + 4), 4)) return refused("a heap in paged memory", word(c.r[3] + 4));
    // the guest's loops go by psq_l/psq_st: plain floats in GQR0, 16-bit samples times 2^15 in GQR6
    if ((c.gqr[0] & 0x00070007u) || (c.gqr[6] & 0x3F07u) != 0x0F07u) return refused("GQR0 or GQR6 it does not know");
    u8 *v = at(c.r[3]), *vb = at(c.r[4]);
    const u8* vi = at(be32(v));
    const u8* setup = at(be32(vi + 28));
    const u32 channels = be32(vi + 4), mask = be32(v + 84);
    const s32 current = s32(be32(v + 20)), returned = s32(be32(v + 24));
    const u32 lW = be32(v + 36), w = be32(vb + 28);
    if (!blockSizeOk(be32(setup)) || !blockSizeOk(be32(setup + 4))) return refused("block sizes it does not know");
    if (current > returned && returned != -1) {
        c.r[3] = u32(-131);  // OV_EINVAL
        return true;
    }
    st32(v + 32, lW);
    st32(v + 36, w);
    st32(v + 40, u32(-1));
    c.r[3] = 0;
    if (!be32(vb)) return true;
    const u32 n = be32(setup + 4 * w) / 2, n0 = be32(setup) / 2, n1 = be32(setup + 4) / 2;
    for (u32 i = 0; i < 4; i++) {  // glue_bits, time_bits, floor_bits, res_bits
        const u64 sum = (u64(be32(v + 48 + 8 * i)) << 32 | be32(v + 52 + 8 * i)) + u64(s64(s32(be32(vb + 72 + 4 * i))));
        st32(v + 48 + 8 * i, u32(sum >> 32));
        st32(v + 52 + 8 * i, u32(sum));
    }
    const bool center = be32(v + 44) != 0;
    const u32 here = center ? n1 : 0, prev = center ? 0 : n1;
    const auto samples = [](u8* o, float32x4_t f) {  // quantized to s16: times 2^15, truncated, saturated
        vst1_u8(o, vrev16_u8(vreinterpret_u8_s16(vqmovn_s32(vcvtq_n_s32_f32(f, 15)))));
    };
    for (u32 ch = 0; ch < channels; ch++) {
        if (!(mask >> ch & 1)) continue;
        u8 *f32 = ptrAt(be32(v + 4) + 4 * ch), *s16be = ptrAt(be32(v + 8) + 4 * ch);
        const u8* p = ptrAt(be32(vb) + 4 * ch);
        const auto add = [&](u32 at, const u8* from, u32 count) {
            for (u32 i = 0; i < count; i += 4) {
                const float32x4_t f = vaddq_f32(ldBeQ(f32 + 4 * (at + i)), ldBeQ(from + 4 * i));
                stBeQ(f32 + 4 * (at + i), f);
                samples(s16be + 2 * (at + i), f);
            }
        };
        const auto copy = [&](u32 at, const u8* from, u32 count) {
            memcpy(f32 + 4 * at, from, 4 * count);
            for (u32 i = 0; i < count; i += 4) samples(s16be + 2 * (at + i), ldBeQ(from + 4 * i));
        };
        if (lW && w) add(prev, p, n1);
        else if (lW) add(prev + n1 / 2 - n0 / 2, p, n0);
        else if (w) {
            add(prev, p + 4 * (n1 / 2 - n0 / 2), n0);
            copy(prev + n0, p + 4 * (n1 / 2 + n0 / 2), n1 / 2 - n0 / 2);
        } else add(prev, p, n0);
        copy(here, p + 4 * n, n);
    }
    st32(v + 44, center ? 0 : n1);
    if (returned == -1) {
        st32(v + 24, here);
        st32(v + 20, here);
    } else {
        st32(v + 24, prev);
        st32(v + 20, prev + be32(setup + 4 * lW) / 4 + be32(setup + 4 * w) / 4);
    }
    return true;
}

// Parsing the headers (codebooks to trees, the MDCT and floor tables) took 7 to 9 ms of the frame a stream starts in.
// It clears the decoder's heap first and writes nothing else than that heap and the decoder, so its result depends on
// the headers and on the addresses. The words that hold an address are the ones that move with the decoder or its heap
// between two results at different places.
bool vorbisHeaders(Ctx& c, GuestFn guest) {
    constexpr u32 kOwn = 16;  // the decoder's first four words (malloc, free, heap, its size) are the caller's
    struct Result {
        std::vector<u8> headers, image;  // image: the decoder, then its heap
        u32 blockHeap = 0, read = 0;     // read: how far the packet reader went
        u32 from[2] = {};                // decoder and heap
        bool movable = false;
        std::vector<u32> pointers[2];    // offsets in image of the addresses in the decoder, in the heap
    };
    static Result kept[6];
    static size_t next = 0;

    const u32 dec = c.r[3], data = c.r[4], size = c.r[5], blockHeap = c.r[6];
    const u32 heap = direct(dec, kDecoder) ? word(dec + 8) : 0;
    const u32 heapSize = heap ? word(dec + 12) + 4 : 0;  // (a last word ends the heap: 0x7F609780)
    if (!heap || heapSize > 0x80000 || !direct(heap, heapSize) || size > 0x4000 || !direct(data, size)) {
        guest(c);
        return false;
    }
    const u32 to[2] = {dec, heap};
    const auto place = [&](u32 off) { return at(off < kDecoder ? dec + off : heap + off - kDecoder); };
    const auto find = [&]() -> Result* {
        for (Result& k : kept)
            if (k.blockHeap == blockHeap && k.image.size() == kDecoder + heapSize && k.headers.size() == size &&
                !memcmp(k.headers.data(), at(data), size))
                return &k;
        return nullptr;
    };
    Result* r = find();
    const bool same = r && r->from[0] == to[0] && r->from[1] == to[1];
    if (r && (same || r->movable)) {
        memcpy(place(kOwn), &r->image[kOwn], kDecoder - kOwn);
        memcpy(place(kDecoder), &r->image[kDecoder], heapSize);
        for (u32 i = 0; i < 2 && !same; i++)
            for (const u32 off : r->pointers[i]) st32(place(off), be32(&r->image[off]) + to[i] - r->from[i]);
        st32(place(0x1C), data + r->read);
        c.r[3] = 1;
        return true;
    }

    // Takes interrupts: another stream's headers may come in between, or a save state be loaded, which puts this stack
    // back as it was (savestate.cpp): no object of the host heap may be on it here.
    guest(c);
    if (c.r[3] != 1) return false;
    r = find();
    std::vector<u8> image(kDecoder + heapSize);
    memcpy(&image[kOwn], place(kOwn), kDecoder - kOwn);
    memcpy(&image[kDecoder], place(kDecoder), heapSize);
    const u32 read = be32(&image[0x1C]) - data;
    st32(&image[0x1C], 0);
    if (!r) {
        r = &kept[next++ % std::size(kept)];
        *r = {};
        r->headers.assign(at(data), at(data) + size);
        r->image = std::move(image);
        r->blockHeap = blockHeap, r->read = read, r->from[0] = to[0], r->from[1] = to[1];
        return false;
    }
    if (r->from[0] == to[0] || r->from[1] == to[1]) return false;  // tells nothing of the one that stayed
    std::vector<u32> pointers[2];
    for (u32 off = kOwn; off < image.size(); off += 4) {
        const u32 was = be32(&r->image[off]), is = be32(&image[off]);
        if (was == is) continue;
        const u32 i = was - r->from[0] < kDecoder ? 0 : 1;
        if (was - r->from[i] > (i ? heapSize : kDecoder) || is - was != to[i] - r->from[i]) return false;  // not an address
        pointers[i].push_back(off);
    }
    for (u32 i = 0; i < 2; i++) r->pointers[i] = std::move(pointers[i]);
    r->movable = true;
    return false;
}

}  // namespace rt

#else   // the native forms are NEON; elsewhere the guest's code decodes
namespace rt {
bool vorbisInverse(Ctx&) { return false; }
bool vorbisBlockin(Ctx&) { return false; }
bool vorbisHeaders(Ctx& c, GuestFn guest) {
    guest(c);
    return false;
}
}  // namespace rt
#endif
