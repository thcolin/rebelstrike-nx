// Red Three: checks and times the native leaf routines of src/runtime/hle_hot.cpp against the recompiled bodies they
// replace, on any arm64 host. Built and run by switch/tools/hot_test.sh, which compiles the real generated files, the
// real cpu.cpp, memory_switch.cpp and gx_fifo.cpp, and hle_hot.cpp; this file is the rest of the runtime (a pager that
// maps a page at its first touch) and the inputs.
//   hot_test [check | time] [routine]
// check: random and edge inputs (denormals, infinities, NaN, unaligned addresses, ranges over a page edge, the end of the
// arena or of the locked cache, unmapped pages, the uncached view); every register, every byte of the memory in play and
// every byte sent to the pipe must match. Two NaNs count as equal whatever their payload; the bytes below the stack
// pointer, the word where a callee saves lr and the registers listed with a routine (volatile, not stored at the recompiled body's return) do not count.
#include "funcs.h"
#include "hw/gx_fifo.h"
#include "perfmon.h"
#include "runtime.h"

#include <libproc.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace rt;

// --- the rest of the runtime -------------------------------------------------------------------------------------
RlPmCounters rl_pm;
namespace rt {
u8* g_vmRead[kVmLen >> 12] RT_HIDDEN;
u8* g_vmWrite[kVmLen >> 12] RT_HIDDEN;
constexpr u32 kPages = 8;                 // the VM pages in play, from kVmStart, on scattered host pages
static u8 s_vmMem[kPages * 2 * 4096];
static u8* vmHost(u32 page) { return s_vmMem + ((page * 5) % (kPages * 2)) * 4096; }
static std::map<u32, std::array<u8, 4096>> s_const;  // the modules' constants the routines read: any numbers do
static u8* constPage(u32 page) {
    auto [it, fresh] = s_const.try_emplace(page);
    if (fresh)
        for (u32 i = 0; i < 1024; i++) st32be(&it->second[4 * i], fbits(std::pow(10.0f, float(i % 256) * 0.027f - 6.0f)));
    return it->second.data();
}
static u32 s_faults = 0;
u8* vmMiss(u32 a, bool write) {
    const u32 page = (a - kVmStart) >> 12;
    if (page >= kPages && !write) return g_vmRead[page] = constPage(page);
    if (page >= kPages) {
        printf("access outside the test's memory: %08X\n", a);
        abort();
    }
    s_faults++;
    if (write) g_vmWrite[page] = vmHost(page);
    return g_vmRead[page] = vmHost(page);
}
u32 rdSplit(u32 a, int n) {
    u32 v = 0;
    for (int i = 0; i < n; i++) v = (v << 8) | *vmr(a + u32(i));
    return v;
}
void wrSplit(u32 a, u32 v, int n) {
    for (int i = 0; i < n; i++) *vmw(a + u32(i)) = u8(v >> (8 * (n - 1 - i)));
}
u32 ioRead(u32, int) { return 0; }
void ioWrite(u32 a, u32, int) {
    printf("write to a register: %08X\n", a);
    abort();
}
void logf(const char*, const char*, ...) {}
[[noreturn]] void fatal(const char* f, ...) {
    va_list v;
    va_start(v, f);
    vprintf(f, v);
    abort();
}
void safepoint(Ctx&, u32) {}
bool g_oracleIo = false;
std::string describeAddr(u32) { return {}; }
std::string guestBacktrace() { return {}; }
bool envFlag(const char*) { return false; }
static u32 s_irq = 0;
void piSetIrq(u32 bits, bool on) { s_irq = on ? s_irq | bits : s_irq & ~bits; }
void peToken(u16, bool) {}
void peFinish() {}
void wakeGuest() {}
u32 peekGuest32(u32) { return 0; }
u64 tbHostNow() { return 0; }
static Ctx s_cur;
Ctx& curCtx() { return s_cur; }
namespace mods { std::string userDir() { return {}; } }
}  // namespace rt

// --- inputs --------------------------------------------------------------------------------------------------------
static u64 s_seed = 0x9E3779B97F4A7C15ull;
static u32 rnd() {
    s_seed ^= s_seed << 13, s_seed ^= s_seed >> 7, s_seed ^= s_seed << 17;
    return u32(s_seed >> 16);
}
static u32 rnd(u32 n) { return rnd() % n; }
static bool s_wild = false;  // this input may hold any bits and any address
static float unit() { return float(rnd(200001)) / 100000.0f - 1.0f; }
static float value() {
    if (!s_wild || rnd(4)) return unit() * float(1u << rnd(12));
    static const u32 kEdge[] = {0,          0x80000000, 1,          0x807FFFFF, 0x00800000, 0x7F800000, 0xFF800000,
                                0x7FC00000, 0xFFC12345, 0x7F7FFFFF, 0xFF7FFFFF, 0x3F800000, 0x33800000, 0xBF800000};
    return bflt(rnd(3) ? kEdge[rnd(sizeof kEdge / sizeof *kEdge)] : rnd());
}

struct Range {
    u32 a, n;
};
constexpr u32 kStack = 0x80100000u, kStackLen = 0x2000u, kSp = kStack + 0x1800u;
constexpr u32 kData = 0x80200000u, kDataLen = 0x10000u;
constexpr u32 kEnd = 0x8FFFF000u, kEndLen = 0x1000u + 256u;  // the arena's last page and its slack
constexpr u32 kFifo = 0x80300000u, kFifoLen = 0x1000u;       // the CPU FIFO
static u32 s_next;                                           // the next free byte of kData: operands do not overlap by accident
// The address of an operand of n bytes (a multiple of 4 unless wild)
static u32 place(u32 n, u32 align = 4) {
    if (!s_wild) {  // the arena or one VM page, as in the profiled scene
        if (rnd(2)) return kVmStart + rnd(kPages) * 4096 + rnd((4096 - n) / align) * align;
    } else {
        const u32 off = rnd(3) ? rnd(16) * 4 : rnd(64);
        switch (rnd(8)) {
        case 0: return kVmStart + (1 + rnd(kPages - 1 - n / 4096)) * 4096 - rnd(n + 1);  // over a page edge
        case 1: return kVmStart + rnd(kPages * 4096 - n);
        case 2: return kLockedCacheBase + rnd(0x4000 - n);
        case 3: return n > 256 ? kEnd + off : 0x90000000u - n + rnd(4);  // the last element straddles the arena's end
        case 4: return kUncachedBase + (kData - kGuestRamBase) + rnd(kDataLen - n);
        case 5: return kData + rnd(kDataLen - n);  // may overlap another operand
        default: break;
        }
    }
    const u32 a = s_next + (s_wild ? rnd(4) : 0);
    s_next += (n + 63) & ~31u;
    if (s_next > kData + kDataLen) s_next = kData;
    return a;
}
static void put32(u32 a, u32 v) { wr32(a, v); }
static void putF(u32 a, float v) { wr32(a, fbits(v)); }
static u32 floats(u32 n) {
    const u32 a = place(4 * n);
    for (u32 i = 0; i < n; i++) putF(a + 4 * i, value());
    return a;
}

static u32 matrix() { return floats(12); }

// --- the memory in play ---------------------------------------------------------------------------------------------
struct Image {
    std::vector<u8> bytes;
    u8* rd[kPages];
    u8* wr[kPages];
};
static std::vector<std::pair<u8*, size_t>> blocks() {
    return {{memPtr(kStack), kStackLen}, {memPtr(kData), kDataLen}, {memPtr(kEnd), kEndLen}, {memPtr(kFifo), kFifoLen}, {s_vmMem, sizeof s_vmMem},
            {lockedCachePtr(), 0x4000}};
}
static void save(Image& m) {
    m.bytes.clear();
    for (auto [p, n] : blocks()) m.bytes.insert(m.bytes.end(), p, p + n);
    memcpy(m.rd, g_vmRead, sizeof m.rd), memcpy(m.wr, g_vmWrite, sizeof m.wr);
}
static void load(const Image& m) {
    size_t o = 0;
    for (auto [p, n] : blocks()) memcpy(p, m.bytes.data() + o, n), o += n;
    memcpy(g_vmRead, m.rd, sizeof m.rd), memcpy(g_vmWrite, m.wr, sizeof m.wr);
}
static bool nanWord(const u8* a, const u8* b) {  // both hold a NaN there
    for (int o = -3; o <= 0; o++) {
        const float x = bflt(ld32be(a + o)), y = bflt(ld32be(b + o));
        if (x != x && y != y) return true;
    }
    return false;
}

// --- the routines -----------------------------------------------------------------------------------------------------
struct Routine {
    const char* name;
    GuestFn orig, native;
    std::function<void(Ctx&)> input;
    std::string free;  // registers that do not count: "r0 f3 (both halves) p30 c0 ctr"; "-0": nor the sign of a zero
    int calls;         // time mode
};
static std::vector<Routine> s_routines;
static int s_left = 0;  // calls a native left to the recompiled body

struct Out {
    Ctx c;
    Image m;
    std::vector<u8> pipe;
};
static u8* pipeBuf() { return g_gpLimit - 32; }
static void resetPipe(u32 fill, u32 at) {  // fill bytes waiting, the next burst at kFifo + at
    gxCpWrite(0x02, 0);
    gxPiWrite(0x0C, kFifo), gxPiWrite(0x10, kFifo + kFifoLen - 32), gxPiWrite(0x14, kFifo + at);
    memset(pipeBuf(), 0xA5, 32);
    g_gpCur = pipeBuf() + fill;
}
static void run(GuestFn f, const Ctx& in, const Image& mem, u32 fill, Out& o) {
    load(mem);
    resetPipe(fill & 31, (fill >> 5) * 32);
    o.c = in;
    f(o.c);
    const u32 wp = gxPiRead(0x14);  // the bytes sent are in the memory compared
    o.pipe.assign(reinterpret_cast<const u8*>(&wp), reinterpret_cast<const u8*>(&wp + 1));
    o.pipe.insert(o.pipe.end(), pipeBuf(), g_gpCur);
    save(o.m);
}
static bool isFree(const Routine& r, const std::string& reg) {
    return (" " + r.free + " ").find(" " + reg + " ") != std::string::npos;
}
static int diff(const Routine& r, const Out& a, const Out& b, bool show) {
    int bad = 0;
    auto say = [&](const char* f, auto... v) {
        if (show && bad < 12) printf("    "), printf(f, v...), printf("\n");
        bad++;
    };
    for (int i = 0; i < 32; i++) {
        const std::string n = std::to_string(i);
        if (a.c.r[i] != b.c.r[i] && !isFree(r, "r" + n)) say("r%d: %08X, native %08X", i, a.c.r[i], b.c.r[i]);
        auto same = [&](double x, double y) {
            return dbits(x) == dbits(y) || (x != x && y != y) || (x == 0 && y == 0 && isFree(r, "-0"));
        };
        if (!same(a.c.f[i], b.c.f[i]) && !isFree(r, "f" + n)) say("f%d: %.17g, native %.17g", i, a.c.f[i], b.c.f[i]);
        if (!same(a.c.ps1[i], b.c.ps1[i]) && !isFree(r, "f" + n) && !isFree(r, "p" + n))
            say("ps1 of f%d: %.17g, native %.17g", i, a.c.ps1[i], b.c.ps1[i]);
        if (i < 8 && a.c.cr[i] != b.c.cr[i] && !isFree(r, "c" + n)) say("cr%d: %X, native %X", i, a.c.cr[i], b.c.cr[i]);
    }
    if (a.c.lr != b.c.lr) say("lr: %08X, native %08X", a.c.lr, b.c.lr);
    if (a.c.ctr != b.c.ctr && !isFree(r, "ctr")) say("ctr: %08X, native %08X", a.c.ctr, b.c.ctr);
    if (a.c.ca != b.c.ca && !isFree(r, "ca")) say("ca: %u, native %u", a.c.ca, b.c.ca);
    if (a.c.fpscr != b.c.fpscr) say("fpscr: %08X, native %08X", a.c.fpscr, b.c.fpscr);
    if (memcmp(a.c.gqr, b.c.gqr, sizeof a.c.gqr)) say("a GQR changed");
    if (a.pipe != b.pipe) {
        size_t i = 0;
        while (i < a.pipe.size() && i < b.pipe.size() && a.pipe[i] == b.pipe[i]) i++;
        say("pipe: %zu bytes, native %zu, first difference at %zu (%02X, native %02X)", a.pipe.size(), b.pipe.size(), i,
            i < a.pipe.size() ? a.pipe[i] : 0, i < b.pipe.size() ? b.pipe[i] : 0);
    }
    const u8 *x = a.m.bytes.data(), *y = b.m.bytes.data();
    if (memcmp(x, y, a.m.bytes.size())) {
        // below the stack pointer, and the caller's word at sp + 4, where a callee saves lr
        const size_t dead0 = kSp - kStack - 0x800, dead1 = kSp - kStack, lr0 = dead1 + 4, lr1 = lr0 + 4;
        for (size_t i = 0; i < a.m.bytes.size(); i++)
            if (x[i] != y[i] && !(i >= dead0 && i < dead1) && !(i >= lr0 && i < lr1) && !(i > 3 && i + 4 < a.m.bytes.size() && nanWord(x + i, y + i)))
                say("memory byte %zx: %02X, native %02X", i, x[i], y[i]);
    }
    return bad;
}

static void prepare(const Routine& r, Ctx& c, Image& m) {
    memset(&c, 0, sizeof c);
    for (auto [p, n] : blocks())
        for (size_t i = 0; i + 4 <= n; i += 4) {
            const u32 v = rnd();
            memcpy(p + i, &v, 4);
        }
    for (u32 i = 0; i < kPages; i++) g_vmRead[i] = g_vmWrite[i] = vmHost(i);
    s_next = kData;
    g_gpLimitP = g_gpLimit;
    for (int i = 0; i < 32; i++) c.r[i] = rnd(), c.f[i] = double(unit()), c.ps1[i] = double(unit());
    for (int i = 0; i < 8; i++) c.cr[i] = u8(1u << (1 + rnd(3)));
    c.ctr = rnd(), c.lr = rnd() & ~3u, c.ca = rnd(2);
    c.r[1] = kSp, c.r[13] = 0x800A88A0;
    r.input(c);
    if (s_wild)  // some pages are not in the TLB, or only for reads
        for (u32 i = 0; i < kPages; i++)
            if (!rnd(4)) {
                g_vmWrite[i] = nullptr;
                if (rnd(2)) g_vmRead[i] = nullptr;
            }
    save(m);
}

static bool check(const Routine& r, int rounds) {
    static Ctx in;
    static Image mem;
    static Out a, b;
    int failed = 0, left[2] = {};
    for (int i = 0; i < rounds; i++) {
        s_wild = i & 1;
        prepare(r, in, mem);
        const u32 fill = rnd(kFifoLen);
        run(r.orig, in, mem, fill, a);
        s_left = 0;
        run(r.native, in, mem, fill, b);
        left[s_wild] += s_left;
        if (diff(r, a, b, false) && failed++ < 3) printf("  round %d%s\n", i, s_wild ? " (wild)" : ""), diff(r, a, b, true);
    }
    printf("%-10s %d rounds, %d differ; left to the recompiled body: %d %% of the plain inputs, %d %% of the wild ones\n",
           r.name, rounds, failed, left[0] * 200 / rounds, left[1] * 200 / rounds);
    return !failed;
}

static u64 instructions() {
    rusage_info_v4 u;
    proc_pid_rusage(getpid(), RUSAGE_INFO_V4, reinterpret_cast<rusage_info_t*>(&u));
    return u.ri_instructions;
}
// gxGatherBulk against byte writes, the GP linked and reading: commands of every length, cut anywhere
static bool checkBulk() {
    static std::vector<u8> s_seen;
    gxSetSink([](const u8* p, u32 n) { s_seen.insert(s_seen.end(), p, p + n); });
    auto cp = [](u32 off, u32 v) { gxCpWrite(off, u16(v)), gxCpWrite(off + 2, u16(v >> 16)); };
    int failed = 0;
    constexpr int kRounds = 3000;
    for (int i = 0; i < kRounds; i++) {
        std::vector<u8> stream;
        auto byte = [&](u32 v) { stream.push_back(u8(v)); };
        for (u32 reg : {0x50u, 0x60u, 0x70u, 0x80u, 0x90u}) {  // format 0: a position of 3 bytes
            const u32 v = reg == 0x50 ? 1u << 9 : reg == 0x70 ? 1 : 0;
            for (u32 b : {0x08u, reg, v >> 24, v >> 16, v >> 8, v}) byte(b);
        }
        while (stream.size() < 3000) {
            if (rnd(2)) {
                const u32 n = rnd(60);
                byte(0x98), byte(n >> 8), byte(n);
                for (u32 k = 0; k < 3 * n; k++) byte(rnd());
            } else if (rnd(2)) byte(0x61), byte(0x10), byte(rnd()), byte(rnd()), byte(rnd());
            else byte(0);
        }
        const u32 at = rnd(kFifoLen / 32) * 32, fill = rnd(8), seed = rnd();
        std::string state[2];
        std::vector<u8> seen[2], mem[2];
        for (int bulk = 0; bulk < 2; bulk++) {
            memset(memPtr(kFifo), 0, kFifoLen);
            resetPipe(0, at);
            memset(pipeBuf(), 0, fill), g_gpCur += fill;
            cp(0x20, kFifo), cp(0x24, kFifo + kFifoLen - 32), cp(0x28, 0xF00), cp(0x2C, 0x100);
            cp(0x34, kFifo + at), cp(0x38, kFifo + at), cp(0x3C, kFifo);
            gxCpWrite(0x02, 0x11 | (i & 1 ? 0x04 : 0));
            s_seen.clear();
            u64 keep = s_seed;
            s_seed = seed | 1;
            for (size_t o = 0; o < stream.size();) {
                const u32 n = std::min<u32>(1 + rnd(rnd(2) ? 600 : 40), u32(stream.size() - o));
                if (bulk) gxGatherBulk(&stream[o], n);
                else
                    for (u32 k = 0; k < n; k++) wr8(0xCC008000u, stream[o + k]);
                o += n;
            }
            s_seed = keep;
            state[bulk] = gxFifoState() + std::to_string(gxPiRead(0x14)) + " irq " + std::to_string(s_irq);
            seen[bulk] = s_seen;
            seen[bulk].insert(seen[bulk].end(), pipeBuf(), g_gpCur);
            mem[bulk].assign(memPtr(kFifo), memPtr(kFifo) + kFifoLen);
        }
        if ((state[0] != state[1] || seen[0] != seen[1] || mem[0] != mem[1] || seen[0].empty()) && failed++ < 3)
            printf("  round %d: %s  bulk: %s  commands %zu, bulk %zu\n", i, state[0].c_str(), state[1].c_str(), seen[0].size(), seen[1].size());
    }
    gxSetSink(nullptr);
    printf("%-10s %d rounds, %d differ\n", "bulk pipe", kRounds, failed);
    return !failed;
}

[[gnu::noinline]] static void nothing(Ctx&) { asm volatile(""); }
static void timeOne(const Routine& r) {
    constexpr int kInputs = 64;
    s_wild = false;
    s_left = 0;
    const GuestFn fns[3] = {nothing, r.orig, r.native};
    double ns[3], insns[3];
    for (int which = 0; which < 3; which++) {
        ns[which] = insns[which] = 0;
        for (int k = 0; k < kInputs; k++) {
            static Ctx in, c;
            static Image mem;
            static u8 args[0x200];
            s_seed = 0x1234567 + u64(k) * 77;
            prepare(r, in, mem);
            memcpy(args, memPtr(kSp), sizeof args);
            double best = 1e30, n = 0;
            for (int pass = 0; pass < 5; pass++) {
                load(mem);
                resetPipe(0, 0);
                const u64 i0 = instructions();
                const auto t0 = std::chrono::steady_clock::now();
                for (int j = 0; j < r.calls; j++) {
                    c = in;
                    memcpy(memPtr(kSp), args, sizeof args);  // what the caller passes on the stack
                    fns[which](c);
                }
                best = std::min(best, std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count());
                n = double(instructions() - i0);
            }
            ns[which] += best / kInputs / r.calls;
            insns[which] += n / kInputs / r.calls;
        }
    }
    for (int i : {1, 2}) ns[i] -= ns[0], insns[i] -= insns[0];
    printf("%-10s %8.1f ns -> %7.1f ns  x%4.1f   %7.0f -> %6.0f instructions  x%4.1f\n", r.name, ns[1], ns[2], ns[1] / ns[2],
           insns[1], insns[2], insns[1] / insns[2]);
    if (s_left) printf("           %d calls left to the recompiled body\n", s_left);
}

// --- terrain strips
static void stripInput(Ctx& c) {
    c.gqr[1] = 0x08070804, c.gqr[2] = 0x07070807, c.gqr[3] = 0x01040104, c.gqr[4] = 0x01060106;
    c.gqr[5] = 0x00040004, c.gqr[6] = 0x10050707, c.gqr[7] = 0x00060006;
    if (s_wild && !rnd(8)) c.gqr[1 + rnd(7)] ^= rnd(2) ? 0x00010000 : 0x00000100;
    c.r[3] = rnd(2) ? rnd(4096) : rnd(), c.r[4] = rnd(4096), c.r[5] = 1 + rnd(40);
    c.r[6] = 1u << rnd(6), c.r[7] = rnd(3) ? 0 : (rnd(2) ? c.r[6] : 0u - c.r[6]);
    // the blend across the strip: none, all the way, or crossing
    const s32 kStart[] = {-0x4000000, 0, 0x3000000, 0x7F00000, 0x8000000, 0x9000000};
    c.r[8] = u32(kStart[rnd(6)]) + rnd(0x1000000);
    c.r[9] = rnd(0x800000) - 0x400000;
    c.r[10] = rnd(0x40000) - 0x20000;
    if (s_wild && !rnd(4)) c.r[8] = rnd(), c.r[9] = rnd(), c.r[10] = rnd();
    const u32 tab = kSp + 0x100;
    put32(kSp + 8, tab), put32(kSp + 12, tab + 16), put32(kSp + 16, tab + 32), put32(kSp + 20, rnd(2));
    for (u32 i = 0; i < 4; i++) {
        const u32 w = 8 + rnd(24), at = rnd(w);
        const u32 rows = place(6 * 160, s_wild ? 1 : 2) + 6 * 60;  // one routine takes two rows back by one width
        put32(tab + 4 * i, rows + 6 * at);
        put32(tab + 16 + 4 * i, w);
        put32(tab + 32 + 4 * i, s_wild && !rnd(8) ? 0 : w - at);
    }
}

// --- grass tiles: a table filled and emptied as the game does (0x7F36B1F4, 0x7F36B3C0)
static void tileInput(Ctx& c) {
    static const u32 kCounts[] = {3, 4, 7, 16, 61, 64, 257, 509};
    const bool fixed = rnd(4);  // the same address and size again and again: what the native remembers goes stale
    const u32 count = !s_wild ? 509 : fixed ? 61 : kCounts[rnd(8)];
    const u32 table = kData + 0x100, buckets = kData + 0x200 + (fixed ? 0 : 2 * rnd(4096)), nodes = kVmStart + 16 * rnd(8);
    put32(table + 16, buckets), wr16(table + 20, count), put32(table + 24, nodes);
    for (u32 i = 0; i < count; i++) wr16(buckets + 2 * i, 0xFFFF);
    const u32 tiles = rnd(6) ? count * 3 / 4 : rnd(count);
    std::vector<std::pair<u32, u32>> in;
    auto search = [&](u32 x, u32 z, auto stop) {  // the probe order of 0x7F36B1F4
        const u32 h = u32(((u64(x | u32(s32(z) >> 31)) << 32) | z) % count);
        u32 b = h;
        for (u32 p = 1; p < count; p++) {
            if (stop(b)) return b;
            b = ((p & 1) * (p >> 1) * (p >> 1) + h) % count;
        }
        return h;
    };
    const u32 side = s_wild && !rnd(4) ? 3 : 32;
    for (u32 n = 0; n < tiles; n++) {
        const u32 x = rnd(side) - side / 2, z = rnd(side) - side / 2, node = nodes + 16 * n;
        if (std::find(in.begin(), in.end(), std::pair(x, z)) != in.end()) continue;
        const u32 b = search(x, z, [&](u32 k) { return rd16(buckets + 2 * k) == 0xFFFF; });
        put32(node, x), put32(node + 4, z), wr16(node + 8, rd16(buckets + 2 * b)), wr16(node + 12, rnd(0x8000));
        wr16(buckets + 2 * b, n);
        if (s_wild && !rnd(5)) wr16(buckets + 2 * b, rd16(node + 8));  // left since
        else in.push_back({x, z});
    }
    c.r[3] = table;
    const auto t = in.empty() || (s_wild && !rnd(3)) ? std::pair(rnd(side), rnd(side)) : in[rnd(u32(in.size()))];
    c.r[4] = t.first, c.r[5] = t.second;
}

// --- GX: the SDK's state structure, its address where the functions read it
constexpr u32 kGx = kData + 0x8000;
static void gxInput(Ctx& c) {
    put32(c.r[13] - 0x4C68, kGx);
    if (s_wild && !rnd(4)) g_gpLimitP = rnd(2) ? nullptr : g_gpLimit;
}

// counted_<address>: the recompiled body as hle_hot.cpp calls it (hot_test.sh)
#define COUNTED(addr)                   \
    void rt::counted_##addr(Ctx& c) {   \
        s_left++;                       \
        f_##addr##_orig(c);             \
    }
// ROUTINE(address, registers that do not count, calls to time, input)
#define ROUTINE(addr, free, calls, ...) s_routines.push_back({#addr, f_##addr##_orig, hle_##addr, __VA_ARGS__, free, calls})

HOT_LIST(COUNTED)  // hooks.txt's "abi" addresses

static void routines() {
    const std::string strips = "r0 r4 r5 r6 r7 r8 r9 r10 r11 r12 f0 f3 f4 f5 f6 f7 f8 f9 f10 f11 f12 f13 c0 ctr";
    ROUTINE(8003FA74, strips, 2000, stripInput);
    ROUTINE(8003FB34, strips, 2000, stripInput);
    ROUTINE(8003FDD0, strips, 2000, stripInput);
    ROUTINE(8003EBA8, "", 20000, [](Ctx& c) { c.r[3] = place(48), c.r[4] = matrix(), c.r[5] = matrix(); });
    ROUTINE(8003E7A0, "", 20000, [](Ctx& c) { c.r[3] = place(12), c.r[4] = matrix(), c.r[5] = floats(3); });
    ROUTINE(8003E710, "", 20000, [](Ctx& c) { c.r[3] = place(12), c.r[4] = matrix(), c.r[5] = matrix(), c.r[6] = floats(3); });
    ROUTINE(8003F0E4, "", 20000, [](Ctx& c) {
        c.r[3] = floats(3), c.r[4] = floats(20), c.f[1] = double(value());
        if (!s_wild && rnd(4)) c.f[1] = 1e5;  // inside
    });
    ROUTINE(8003F08C, "", 20000, [](Ctx& c) {
        c.r[3] = floats(3), c.r[4] = place(100), c.f[1] = rnd(2) ? double(value()) : double(unit()) * 1.0000001;
        for (u32 i = 0; i < 25; i++) putF(c.r[4] + 4 * i, value());
        if (!s_wild) {  // mostly inside
            c.f[1] = -5.0, putF(c.r[3] + 8, -float(1 + rnd(1000))), putF(c.r[4] + 80, -float(rnd(1100)));
            c.f[1] = -2000.0;
        }
    });
    ROUTINE(8004136C, "", 20000, [](Ctx& c) {
        c.r[3] = floats(17), c.r[4] = place(48);
        if (rnd(2)) putF(c.r[3] + 64, 1.0f);
    });
    ROUTINE(8003EB74, "", 20000, [](Ctx& c) { c.r[3] = place(12), c.r[4] = floats(3), c.r[5] = floats(3); });
    ROUTINE(8003E978, "", 20000, [](Ctx& c) {
        c.r[3] = place(12), c.r[4] = place(12), c.r[5] = matrix(), c.r[6] = floats(3), c.r[7] = floats(3);
    });
    ROUTINE(8003E244, "", 20000, [](Ctx& c) { c.r[3] = place(16), c.r[4] = floats(4), c.r[5] = floats(4); });
    ROUTINE(80038C48, "", 20000, [](Ctx& c) { c.r[3] = place(16), c.r[4] = floats(3), c.r[5] = floats(3); });
    ROUTINE(80039038, "", 20000, [](Ctx& c) {
        c.r[3] = place(48), c.r[4] = floats(3), c.r[5] = floats(3), c.r[6] = floats(3), c.r[7] = floats(4), c.r[8] = floats(3);
    });
    auto vector = [](Ctx& c) {
        c.r[3] = floats(3), c.r[4] = floats(3);
        if (s_wild && !rnd(4))
            for (u32 i = 0; i < 3; i++) putF(c.r[3] + 4 * i, 0.0f), putF(c.r[4] + 4 * i, 0.0f);
    };
    ROUTINE(8003EDB8, "", 20000, vector);
    ROUTINE(8003EE04, "", 20000, vector);
    ROUTINE(8003EE74, "", 20000, vector);
    ROUTINE(8003EEF8, "", 20000, vector);
    auto grid = [](Ctx& c) {
        if (rnd(4)) c.r[3] = rnd(1000), c.r[4] = rnd(40);
    };
    const std::string grids = "r0 r5 r6 r7 r8 r9 r10 r11 r12 ctr";
    ROUTINE(8003F6F4, grids, 2000, grid);
    ROUTINE(8003F804, grids, 5000, grid);
    ROUTINE(8003F8B4, grids, 5000, grid);
    ROUTINE(8003F934, grids, 20000, grid);
    ROUTINE(7F36B53C, "ca", 20000, tileInput);  // no compiled code reads the carry of a call
    ROUTINE(7F63A094, "", 20000, [](Ctx& c) {
        gxInput(c);
        c.r[3] = place(32) & ~3u, c.r[4] = place(8), c.r[5] = rnd(8);
        if (((c.r[4] - c.r[3] + 8) & 0x3FFFFFFF) < 48) c.r[4] = kGx - 64;  // the flag below stays as written
        wr8(c.r[3] + 31, rnd() | 2);  // no palette: the game's callback is not here
    });
    ROUTINE(7F63B978, "", 20000, [](Ctx& c) {
        gxInput(c);
        c.r[3] = rnd(16), c.r[4] = rnd(4) ? rnd(8) : 0xFF, c.r[5] = rnd(4) ? rnd(8) : rnd(2) ? 0xFF : 0x100 | rnd(8);
        c.r[6] = rnd(4) ? rnd(9) : 0xFF;
        if (s_wild && !rnd(8)) c.r[5] = rnd();
    });
    ROUTINE(7F6370F4, "", 20000, [](Ctx& c) {
        gxInput(c);
        wr8(kGx + 0x5AB, rnd(3) ? 1u << rnd(8) : s_wild ? rnd() : 0);
    });
    ROUTINE(7F63A8E4, "", 20000, [](Ctx& c) { gxInput(c), c.r[3] = rnd(8), c.r[4] = rnd(8); });
    ROUTINE(7F63C928, "", 20000, [](Ctx& c) { gxInput(c), c.r[3] = rnd(s_wild ? 0x7FFFFFFF : 10) - (s_wild ? 0x3FFFFFFF : 0); });
    ROUTINE(8003D8A8, "", 20000, [](Ctx& c) {
        c.r[3] = place(12), c.r[4] = place(12);
        for (u32 i = 1; i <= 3; i++) c.f[i] = double(s_wild ? value() : unit() * 10.0f);
        if (s_wild && !rnd(8)) c.f[1 + rnd(3)] = double(unit() * 1e10f);
    });
    // "-0": where the terms of a negated multiply-add cancel, Clang's choice of instruction decides the sign of the 0
    ROUTINE(7F209C4C, "-0", 20000, [](Ctx& c) {
        c.r[3] = place(12), c.r[4] = floats(3), c.r[5] = floats(4);
        // an overlap in whole words: a stored NaN, whose payload is free, must not be read back as part of a number
        if (c.r[3] - c.r[5] + 12 < 28) c.r[3] = c.r[5] + ((c.r[3] - c.r[5]) & ~3u);
    });
    // the recompiler's liveness: no caller uses these after it
    ROUTINE(7F3DB6A8, "r0 r7 r8 r9 r10 r11 f0 c0 ctr ca", 200, [](Ctx& c) {
        c.r[3] = place(1668);
        putF(c.r[3] + 516, unit() * 100.0f);
        for (u32 i = 0; i < 127; i++) {
            putF(c.r[3] + 520 + 4 * i, rnd(3) ? unit() * 100.0f : s_wild ? value() : float(rnd(4)));
            put32(c.r[3] + 1028 + 4 * i, rnd(3) ? rnd(3) : rnd());
        }
    });
    ROUTINE(7F637410, "", 20000, [](Ctx& c) {
        gxInput(c);
        c.r[3] = 9 + rnd(17), c.r[4] = rnd(), c.r[5] = rnd(s_wild ? 0xFFFFFFFF : 64);
        if (s_wild && !rnd(8)) c.r[3] = rnd();
    });
}

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "check", only = argc > 2 ? argv[2] : "";
    if (!memInit()) return 2;
    // the executable's constants (0x8005F000-0x8005FFFF and the ones between the routines), from hot_test.sh
    if (FILE* f = fopen(getenv("HOT_TEST_DOL") ? getenv("HOT_TEST_DOL") : "", "rb")) {
        std::vector<u8> d(8 << 20);
        d.resize(fread(d.data(), 1, d.size(), f));
        fclose(f);
        for (int i = 0; i < 18; i++) {
            const u32 off = ld32be(&d[4 * i]), a = ld32be(&d[0x48 + 4 * i]), n = ld32be(&d[0x90 + 4 * i]);
            if (n && off + n <= d.size()) memcpy(memPtr(a), &d[off], n);
        }
    }
    routines();
    bool ok = true;
#define LISTED(addr) \
    if (std::none_of(s_routines.begin(), s_routines.end(), [](const Routine& r) { return !strcmp(r.name, #addr); })) \
        ok = false, printf("%s has no test\n", #addr);
    HOT_LIST(LISTED)
    if (mode == "check" && (only.empty() || only == "bulk")) ok &= checkBulk();
    for (const Routine& r : s_routines) {
        if (!only.empty() && only != r.name) continue;
        if (mode == "time") timeOne(r);
        else ok &= check(r, getenv("HOT_TEST_ROUNDS") ? atoi(getenv("HOT_TEST_ROUNDS")) : 20000);
    }
    return ok ? 0 : 1;
}
