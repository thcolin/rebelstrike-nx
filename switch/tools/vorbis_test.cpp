// Host side of vorbis_test.py: the game's recompiled Vorbis decoder and vorbis_native.cpp on the same streams, each
// in its own copy of the guest memory, compared after every chunk of the disc: the samples handed to the game's
// callback and the decoder's state (vorbis_dsp_state, vorbis_block, their overlap and sample buffers). From stream to
// stream the decoder, its heap and its input move, each on its own, between MEM1 and the VM region (the game's HeapAlloc
// takes the VM region first). With a flat VM (-DRL_NX_VM_FLAT) the native code must take them all; with a paged one, whose
// pages are scattered here, it must leave to the translated code whatever touches the region.
//   vorbis_test <image: sections> <streams> [damage]    damage: flips a bit in one packet out of eight
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "funcs.h"
#include "runtime.h"
#include "vorbis_native.h"

namespace rt {

u8* g_ram;
u8* g_vmRead[kVmLen >> 12];
u8* g_vmWrite[kVmLen >> 12];
u8* g_lockedCache;
u8 *g_gpCur, *g_gpLimit, *g_gpLimitP;
volatile u32 g_irqPending;
bool g_trace, g_icount, g_watch;
u64 g_guestInsns;
const psq::QuantScales g_psqScales;

[[noreturn]] void fatal(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    exit(2);
}
void logf(const char*, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
}

u32 rdSlow(u32 a, int n) {
    if (!isVm(a)) fatal("read of %08X", a);
    u32 v = 0;
    for (int i = 0; i < n; i++) v = v << 8 | *vmr(a + i);
    return v;
}
void wrSlow(u32 a, u32 v, int n) {
    if (!isVm(a)) fatal("write of %08X", a);
    for (int i = 0; i < n; i++) *vmw(a + i) = u8(v >> (8 * (n - 1 - i)));
}
// host copies, a page at a time: the paged region's are not neighbours
static void put(u32 a, const u8* from, size_t n) {
    for (size_t i = 0, k; i < n; i += k) {
        k = std::min<size_t>(n - i, 0x1000 - ((a + i) & 0xFFF));
        memcpy(hpw(a + u32(i)), from + i, k);
    }
}
template <typename T>
static void get(T& out, u32 a, size_t n) {
    for (size_t i = 0, k; i < n; i += k) {
        k = std::min<size_t>(n - i, 0x1000 - ((a + i) & 0xFFF));
        const auto* p = reinterpret_cast<const typename T::value_type*>(hpr(a + u32(i)));
        out.insert(out.end(), p, p + k);
    }
}
u8* vmMiss(u32 a, bool) { fatal("VM miss %08X", a); }
u8* lockedCachePtr() { fatal("locked cache"); }
void gxGatherBurst() { fatal("gather pipe"); }
void safepoint(Ctx&, u32) {}
void traceEnter(Ctx&, u32) {}
void dcbz(Ctx&, u32 a) { memset(hpw(a & ~31u), 0, 32); }
void psqLoadQv(Ctx&, u32 a, bool, u32, double*) { fatal("quantized load at %08X", a); }
void psqStoreQv(Ctx&, u32 a, bool w, u32 gqr, double p0, double p1) {
    if ((gqr & 7) != 7 || w) fatal("quantized store of type %u", gqr & 7);
    psq::store<7>(hpw(a), p0, g_psqScales.store[(gqr >> 8) & 0x3F]);
    psq::store<7>(hpw(a + 2), p1, g_psqScales.store[(gqr >> 8) & 0x3F]);
}

static bool s_native;
enum { kObject, kHeap, kInput, kPlaces };
static u32 s_at[kPlaces], s_mallocs;     // where this stream's decoder, its heap and its input are
static u32 s_parsed, s_natives, s_translated;
static bool mayRunNative(bool input) { return kVmFlat || !(isVm(s_at[kObject]) || isVm(s_at[kHeap]) || (input && isVm(s_at[kInput]))); }
static bool checked(bool native, bool input, const char* what) {
    if (native != mayRunNative(input))
        fatal("%s: %s with the decoder at %08X, its heap at %08X, its input at %08X", what, native ? "native" : "declined", s_at[kObject],
              s_at[kHeap], s_at[kInput]);
    return native;
}
void hle_VorbisHeaders(Ctx& c) {
    if (!s_native) return orig_VorbisHeaders(c);
    const u32 before = s_parsed;
    const bool copied = vorbisHeaders(c, [](Ctx& g) {
        s_parsed++;
        orig_VorbisHeaders(g);
    });
    if (copied == (s_parsed != before) || (copied && !mayRunNative(true))) fatal("headers copied and parsed, or copied from paged memory");
}
void hle_VorbisInverse(Ctx& c) {
    if (!s_native) return orig_VorbisInverse(c);
    const bool native = checked(vorbisInverse(c), true, "vorbisInverse");
    if (!native) orig_VorbisInverse(c);
    (native ? s_natives : s_translated)++;
}
void hle_VorbisBlockin(Ctx& c) {
    if (!s_native || !checked(vorbisBlockin(c), false, "vorbisBlockin")) orig_VorbisBlockin(c);
}

constexpr u32 kMalloc = 0x90000000u, kFree = 0x90000004u, kOutput = 0x90000008u;  // guest callbacks, served below
constexpr u32 kRoom = 0x40000u;  // of each place
static std::vector<u8> s_pcm;

void dispatch(Ctx& c, u32 addr) {
    if (addr == kMalloc) {
        c.r[3] = s_at[s_mallocs++];  // the decoder, then its heap
    } else if (addr == kOutput) {  // (count, s16** channels, samples, user)
        const u32 n = c.r[5] < 0x4000 ? c.r[5] : 0;  // (negative past a damaged end marker)
        for (u32 ch = 0; ch < c.r[3]; ch++) {
            get(s_pcm, rd32(c.r[4] + 4 * ch), 2 * n);
        }
        c.r[3] = 1;
    } else if (addr == 0x7F6144A8u) f_7F6144A8(c);  // floor1's qsort comparison
    else if (addr != kFree) fatal("call of %08X", addr);
}

}  // namespace rt

using namespace rt;

static std::vector<u8> readFile(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) fatal("cannot open %s", path);
    fseek(f, 0, SEEK_END);
    std::vector<u8> d(size_t(ftell(f)));
    fseek(f, 0, SEEK_SET);
    if (fread(d.data(), 1, d.size(), f) != d.size()) fatal("cannot read %s", path);
    fclose(f);
    return d;
}

// The packets of a chunk (0x7F60A088): a 4-bit length n, the size in n + 1 bits, to the next byte. Damage stays inside
// them: the game's reader never comes back from a length it does not know.
static std::vector<std::pair<u32, u32>> packets(const std::vector<u8>& d) {
    std::vector<std::pair<u32, u32>> out;
    for (size_t p = 0; p + 4 < d.size();) {
        const u32 word = d[p] | d[p + 1] << 8 | d[p + 2] << 16 | u32(d[p + 3]) << 24, n = word & 15;
        if (!n && (word >> 4 & 15) != 8) break;
        const u32 size = n ? word >> 4 & ((2u << n) - 1) : 1, head = n ? (n + 12) / 8 : 1;
        if (p + head + size > d.size()) break;
        out.push_back({u32(p + head), size});
        p += head + size;
    }
    return out;
}

struct World {
    std::vector<u8> memory = std::vector<u8>(kVmLen + kMem1Mapped + kArenaSlack);  // the VM region, then MEM1
    Ctx c{};
    double seconds = 0;
    void enter() {
        g_ram = memory.data() + kVmLen;
        for (u32 i = 0; i < (kVmLen >> 12); i++) g_vmRead[i] = g_vmWrite[i] = memory.data() + ((kVmFlat ? i : i ^ 0x155) << 12);
    }
    u32 call(GuestFn fn, u32 r3, u32 r4, u32 r5, u32 r6 = 0, u32 r7 = 0, u32 r8 = 0) {
        c.r[3] = r3, c.r[4] = r4, c.r[5] = r5, c.r[6] = r6, c.r[7] = r7, c.r[8] = r8;
        fn(c);
        return c.r[3];
    }
    // vorbis_dsp_state (+0x40) and vorbis_block (+0x98) with the arrays they point to; not the block's scratch heap and
    // packet reader, which the native form leaves alone
    std::string state() const {
        std::string s;
        const u32 v = s_at[kObject] + 0x40, vb = s_at[kObject] + 0x98, vi = rd32(v), n1 = rd32(rd32(vi + 28) + 4);
        get(s, v, 88);
        get(s, vb + 24, 24);
        for (u32 ch = 0; ch < rd32(vi + 4); ch++) {
            get(s, rd32(rd32(v + 4) + 4 * ch), 4 * n1);
            get(s, rd32(rd32(v + 8) + 4 * ch), 2 * n1);
            if (rd32(vb)) get(s, rd32(rd32(vb) + 4 * ch), 4 * rd32(vb + 36));
        }
        return s;
    }
};

int main(int argc, char** argv) {
    if (argc < 3) fatal("usage: vorbis_test <image> <streams> [damage]");
    const std::vector<u8> image = readFile(argv[1]), streams = readFile(argv[2]);
    const bool damage = argc > 3;
    World worlds[2];  // [0] recompiled, [1] native
    for (World& w : worlds) {
        w.enter();
        for (size_t p = 0; p < image.size(); p += 8 + ld32be(&image[p + 4])) put(ld32be(&image[p]), &image[p + 8], ld32be(&image[p + 4]));
    }
    u64 chunks = 0, samples = 0, seed = 1;
    const auto random = [&] { return u32((seed = seed * 6364136223846793005ull + 1442695040888963407ull) >> 33); };
    u32 count = 0, stack = 0, placed[8] = {};
    // a stream: the size of its headers, vorbis_block's heap, the headers; its chunks (size, bytes); a zero
    for (size_t p = 0; p < streams.size(); count++) {
        const u32 headSize = ld32be(&streams[p]), blockHeap = ld32be(&streams[p + 4]);
        // where the last stream's were freed, or elsewhere; the input and the stack move anyway
        const bool again = count && random() % 2;
        for (u32 i = 0; i < kPlaces; i++)
            if (!again || i == kInput)
                s_at[i] = (random() % 2 ? 0x7E100000u : 0x80800000u) + i * kRoom + (random() % 512) * 32;
        stack = 0x81700000u - (random() % 512) * 32;
        placed[(isVm(s_at[kObject]) ? 4 : 0) + (isVm(s_at[kHeap]) ? 2 : 0) + (isVm(s_at[kInput]) ? 1 : 0)]++;
        std::string after[2];
        for (int n = 0; n < 2; n++) {
            World& w = worlds[n];
            s_native = n == 1;
            w.enter();
            s_mallocs = 0;
            for (u32 i = 0; i < kPlaces * kRoom; i += 4)  // what the game's heap left there
                wr32(0x7E100000u + i, i * 2654435761u + count), wr32(0x80800000u + i, i * 2654435761u - count);
            put(s_at[kInput], &streams[p + 8], headSize);
            w.c = Ctx{};
            w.c.r[1] = stack, w.c.r[2] = 0x800B88A0u, w.c.r[13] = 0x800A88A0u;  // the small data areas (0x80003108)
            if (w.call(f_7F60513C, kMalloc, kFree, 0x25800) != s_at[kObject] || s_mallocs != 2) fatal("stream %u: not created", count);
            if (w.call(f_7F6051DC, s_at[kObject], s_at[kInput], headSize, blockHeap) != 1) fatal("stream %u: headers refused", count);
            get(after[n], s_at[kObject], 0xF8);
            get(after[n], s_at[kHeap], 0x25800 + 4);
        }
        if (after[0] != after[1]) {
            printf("stream %u: the headers leave different states\n", count);
            return 1;
        }
        p += 8 + headSize;
        while (const u32 size = ld32be(&streams[p])) {
            std::vector<u8> data(&streams[p + 4], &streams[p + 4] + size);
            p += 4 + size;
            if (damage)
                for (const auto& [at, len] : packets(data))
                    if (random() % 8 == 0) data[at + random() % len] ^= u8(1u << (random() & 7));
            std::vector<u8> pcm[2];
            std::string state[2];
            data.resize(size + 64);
            for (int n = 0; n < 2; n++) {
                World& w = worlds[n];
                s_native = n == 1;
                w.enter();
                put(s_at[kInput], data.data(), size + 64);
                s_pcm.clear();
                const auto t = std::chrono::steady_clock::now();
                w.call(f_7F6052AC, s_at[kObject], s_at[kInput], size, 0, kOutput, 0);
                w.seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
                pcm[n] = s_pcm;
                state[n] = w.state();
            }
            chunks++;
            samples += pcm[0].size() / 2;
            if (pcm[0] != pcm[1] || state[0] != state[1]) {
                size_t at = 0;
                while (at < state[0].size() && at < state[1].size() && state[0][at] == state[1][at]) at++;
                printf("stream %u, chunk %llu of the run: samples %s (%zu and %zu), states differ from byte %zu of %zu\n", count,
                       (unsigned long long)chunks, pcm[0] == pcm[1] ? "identical" : "different", pcm[0].size() / 2, pcm[1].size() / 2, at,
                       state[0].size());
                return 1;
            }
        }
        p += 4;
    }
    printf("%u streams, %llu chunks, %llu samples%s: identical\n", count, (unsigned long long)chunks, (unsigned long long)samples,
           damage ? ", damaged" : "");
    printf("%s VM: %u packets native, %u translated; headers parsed %u times; streams by place of decoder, heap, input (0 MEM1, 1 VM):",
           kVmFlat ? "flat" : "paged", s_natives, s_translated, s_parsed);
    for (u32 i = 0; i < 8; i++) printf(" %u%u%u:%u", i >> 2, i >> 1 & 1, i & 1, placed[i]);
    printf("\n");
    for (const u32 n : placed)
        if (!n) fatal("a place was not tried");
    printf("host time: recompiled %.3f s, native %.3f s, %.1f times\n", worlds[0].seconds, worlds[1].seconds,
           worlds[0].seconds / worlds[1].seconds);
    return 0;
}
