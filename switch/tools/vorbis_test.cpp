// Host side of vorbis_test.py: the game's recompiled Vorbis decoder and vorbis_native.cpp on the same streams, each
// in its own copy of the guest memory, compared after every chunk of the disc: the samples handed to the game's
// callback and the decoder's state (vorbis_dsp_state, vorbis_block, their overlap and sample buffers).
//   vorbis_test <image: sections> <streams> [damage]    damage: flips a bit in one packet out of eight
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
    if (!isVm(a) || crossesPage(a, u32(n))) fatal("read of %08X", a);
    const u8* p = vmr(a);
    return n == 1 ? *p : n == 2 ? u32(p[0]) << 8 | p[1] : ld32be(p);
}
void wrSlow(u32 a, u32 v, int n) {
    if (!isVm(a) || crossesPage(a, u32(n))) fatal("write of %08X", a);
    u8* p = vmw(a);
    for (int i = 0; i < n; i++) p[i] = u8(v >> (8 * (n - 1 - i)));
}
u8* vmMiss(u32 a, bool) { fatal("VM miss %08X", a); }
void gxGatherBurst() { fatal("gather pipe"); }
void safepoint(Ctx&, u32) {}
void traceEnter(Ctx&, u32) {}
void dcbz(Ctx&, u32 a) { memset(memPtr(a & ~31u), 0, 32); }
void psqLoadQv(Ctx&, u32 a, bool, u32, double*) { fatal("quantized load at %08X", a); }
void psqStoreQv(Ctx&, u32 a, bool w, u32 gqr, double p0, double p1) {
    if ((gqr & 7) != 7 || w) fatal("quantized store of type %u", gqr & 7);
    psq::store<7>(memPtr(a), p0, g_psqScales.store[(gqr >> 8) & 0x3F]);
    psq::store<7>(memPtr(a + 2), p1, g_psqScales.store[(gqr >> 8) & 0x3F]);
}

static bool s_native;
static u32 s_headerRuns;
void hle_VorbisHeaders(Ctx& c) {
    if (!s_native) return orig_VorbisHeaders(c);
    vorbisHeaders(c, [](Ctx& g) {
        s_headerRuns++;
        orig_VorbisHeaders(g);
    });
}
void hle_VorbisInverse(Ctx& c) {
    if (!s_native) orig_VorbisInverse(c);
    else if (!vorbisInverse(c)) fatal("vorbisInverse declined");
}
void hle_VorbisBlockin(Ctx& c) {
    if (!s_native) orig_VorbisBlockin(c);
    else if (!vorbisBlockin(c)) fatal("vorbisBlockin declined");
}

constexpr u32 kMalloc = 0x90000000u, kFree = 0x90000004u, kOutput = 0x90000008u;  // guest callbacks, served below
constexpr u32 kStack = 0x81700000u, kInput = 0x81000000u, kHeap = 0x80800000u, kHeapRoom = 0x100000u;
static u32 s_heap, s_gap;
static std::vector<u8> s_pcm;

void dispatch(Ctx& c, u32 addr) {
    if (addr == kMalloc) {
        const u32 p = s_heap;
        s_heap = (s_heap + s_gap + c.r[3] + 31) & ~31u;
        c.r[3] = p;
    } else if (addr == kOutput) {  // (count, s16** channels, samples, user)
        const u32 n = c.r[5] < 0x4000 ? c.r[5] : 0;  // (negative past a damaged end marker)
        for (u32 ch = 0; ch < c.r[3]; ch++) {
            const u8* p = memPtr(rd32(c.r[4] + 4 * ch));
            s_pcm.insert(s_pcm.end(), p, p + 2 * n);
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
    std::vector<u8> ram = std::vector<u8>(kMem1Size + kArenaSlack), vm = std::vector<u8>(kVmLen);
    Ctx c{};
    u32 decoder = 0;
    double seconds = 0;
    void enter() {
        g_ram = ram.data();
        for (u32 i = 0; i < (kVmLen >> 12); i++) g_vmRead[i] = g_vmWrite[i] = vm.data() + (size_t(i) << 12);
    }
    u32 call(GuestFn fn, u32 r3, u32 r4, u32 r5, u32 r6 = 0, u32 r7 = 0, u32 r8 = 0) {
        c.r[1] = kStack;
        c.r[3] = r3, c.r[4] = r4, c.r[5] = r5, c.r[6] = r6, c.r[7] = r7, c.r[8] = r8;
        fn(c);
        return c.r[3];
    }
    // vorbis_dsp_state (+0x40) and vorbis_block (+0x98) with the arrays they point to; not the block's scratch heap and
    // packet reader, which the native form leaves alone
    std::string state() const {
        std::string s;
        const auto put = [&](u32 a, u32 len) { s.append(reinterpret_cast<const char*>(memPtr(a)), len); };
        const u32 v = decoder + 0x40, vb = decoder + 0x98, vi = rd32(v), n1 = rd32(rd32(vi + 28) + 4);
        put(v, 88);
        put(vb + 24, 24);
        for (u32 ch = 0; ch < rd32(vi + 4); ch++) {
            put(rd32(rd32(v + 4) + 4 * ch), 4 * n1);
            put(rd32(rd32(v + 8) + 4 * ch), 2 * n1);
            if (rd32(vb)) put(rd32(rd32(vb) + 4 * ch), 4 * rd32(vb + 36));
        }
        return s;
    }
};

int main(int argc, char** argv) {
    if (argc < 3) fatal("usage: vorbis_test <image> <streams> [damage]");
    const std::vector<u8> image = readFile(argv[1]), streams = readFile(argv[2]);
    const bool damage = argc > 3;
    World worlds[2];  // [0] recompiled, [1] native
    for (World& w : worlds)
        for (size_t p = 0; p < image.size();) {
            const u32 addr = ld32be(&image[p]), size = ld32be(&image[p + 4]);
            memcpy(isVm(addr) ? &w.vm[addr - kVmStart] : &w.ram[addr - kGuestRamBase], &image[p + 8], size);
            p += 8 + size;
        }
    u64 chunks = 0, samples = 0, seed = 1;
    const auto random = [&] { return u32((seed = seed * 6364136223846793005ull + 1442695040888963407ull) >> 33); };
    u32 count = 0, base = kHeap;
    // a stream: the size of its headers, vorbis_block's heap, the headers; its chunks (size, bytes); a zero
    for (size_t p = 0; p < streams.size(); count++) {
        const u32 headSize = ld32be(&streams[p]), blockHeap = ld32be(&streams[p + 4]);
        // the decoder and its heap at the same place as the last stream's, or elsewhere
        if (random() % 2) base = kHeap + (random() % 1024) * 32, s_gap = (random() % 1024) * 32;
        for (World& w : worlds) {
            s_native = &w == &worlds[1];
            w.enter();
            s_heap = base;
            for (u32 i = 0; i < kHeapRoom; i += 4) wr32(kHeap + i, i * 2654435761u + count);  // what the game's heap left there
            memcpy(memPtr(kInput), &streams[p + 8], headSize);
            w.c = Ctx{};
            w.c.r[2] = 0x800B88A0u, w.c.r[13] = 0x800A88A0u;  // the small data areas (0x80003108)
            w.decoder = w.call(f_7F60513C, kMalloc, kFree, 0x25800);
            if (w.call(f_7F6051DC, w.decoder, kInput, headSize, blockHeap) != 1) fatal("stream %u: headers refused", count);
        }
        const u32 dec = worlds[0].decoder, heap = kHeap - kGuestRamBase;
        if (dec != worlds[1].decoder || memcmp(&worlds[0].ram[heap], &worlds[1].ram[heap], kHeapRoom)) {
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
            for (int n = 0; n < 2; n++) {
                World& w = worlds[n];
                s_native = n == 1;
                w.enter();
                memcpy(memPtr(kInput), data.data(), size);
                memset(memPtr(kInput) + size, 0, 64);
                s_pcm.clear();
                const auto t = std::chrono::steady_clock::now();
                w.call(f_7F6052AC, w.decoder, kInput, size, 0, kOutput, 0);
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
    printf("headers: %u streams, parsed %u times\n", count, s_headerRuns);
    printf("host time: recompiled %.3f s, native %.3f s, %.1f times\n", worlds[0].seconds, worlds[1].seconds,
           worlds[0].seconds / worlds[1].seconds);
    return 0;
}
