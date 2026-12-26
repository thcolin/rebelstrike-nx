// Red Three: two generations of the recompiled game against each other, on the Mac (arm64), with no console.
//
//   switch/tools/gen-diff.sh <disc image> <gen A> <gen B> [runs per function] [first function, hex] [count]
//
// Every guest function is called with random arguments in both generations, from the same bytes: the game's own data
// (the DOL and the VM module, so vtables, jump tables and constants are real), a heap of random words, floats and
// pointers. Its calls run for real, down the whole call tree. Compared: the registers the EABI keeps (r1-r4, r13-r31,
// f1/f2, f14-f31, cr2-cr4), main memory, the VM region, the locked cache, the guest stack above the entry r1, the
// order and values of the IO and gather pipe writes, and the sequence of functions entered. The accessors are ctx.h's
// Switch forms, compiled natively. Part of the VM pages start unmapped, and a page miss moves other pages (their old
// frame is filled with garbage), as the game's pager does: a host pointer kept across a miss shows up here.
//
// An interrupt is pending at every loop back-edge, in both generations. GEN_DIFF_QUIET=1 leaves generation A without any
// (as most of the time on the console) and B with them: B must not depend on where the interrupts fall. A generation
// that spills at its safepoints does, in hand-written code that passes registers outside the EABI through a jump table
// (the CPU emulator at 0x7F61A000): the spill makes the Ctx fresher than its call sites do.
// This file is the runtime of each generation's library (-DGEN_DIFF_LIB) and the driver.
#include <csetjmp>
#include <cmath>
#include <cstdio>
#include <cstddef>
#include <cstdlib>
#include <initializer_list>

#include "ctx.h"
#include "psq_quant.h"
#include "table.h"

using namespace rt;

struct Env {
    u8 *ram, *lc;                                 // the 256 MiB arena, the locked cache
    u8 *frames[2];                                // the VM region's two homes for each page
    u8 home[8192];                                // which one holds it
    u8 mapped[8192];
    jmp_buf out;
    u32 calls, polls, maxCalls, maxPolls;
    u64 io;                                       // hash of the IO writes and burst bytes, in order
    struct Call {
        u32 fn, r3, r4, r5;
        double f1, f2;
        u32 watch;
    }* trace;                                     // the functions entered; the arguments are a hint only (see main)
    u32 traceLen, traceCap;
    u32 watch;                                    // GEN_DIFF_WATCH=<hex>: which call wrote this word first differently
    u32 seed;
    u32 spLow, spHigh;                            // the guest stack: a run whose r1 leaves it is over
    const char* why;
    bool junk;                                    // see traceEnter
    bool quiet;                                   // no interrupt; stop is raised by a timer
    volatile u32* irq;
};
constexpr u32 kVmTest = 0x7E100000u, kVmTestPages = 64;  // the pages the pager moves

#if defined(GEN_DIFF_LIB)
namespace rt {
Env* E;
u8* g_ram;
u8* g_vmRead[kVmLen >> 12];
u8* g_vmWrite[kVmLen >> 12];
u8* g_lockedCache;
u8 *g_gpCur, *g_gpLimitP;
volatile u32 g_irqPending = 1;
bool g_trace = true;
const psq::QuantScales g_psqScales;
static u8 s_pipe[64];
static u32 s_spr[1024], s_tb;

static void mix(u64 v) { E->io = (E->io ^ v) * 0x9E3779B97F4A7C15ull, E->io ^= E->io >> 29; }
[[noreturn]] static void quit(const char* why) {
    E->why = why;
    _longjmp(E->out, 1);
}
static u32 hash(u32 a) {
    a = (a ^ E->seed) * 0x9E3779B1u;
    return (a ^ (a >> 15)) * 0x85EBCA77u;
}
static void setPage(u32 p) {
    g_vmRead[p] = g_vmWrite[p] = E->mapped[p] ? E->frames[E->home[p]] + size_t(p) * 4096 : nullptr;
}
u8* vmMiss(u32 a, bool) {
    const u32 p = (a - kVmStart) >> 12;
    // the pager: some of the moving pages leave their frames
    for (u32 i = 0; i < kVmTestPages; i++) {
        const u32 q = ((kVmTest - kVmStart) >> 12) + i;
        if (!E->mapped[q] || q == p || (hash(a + i * 77 + E->calls) & 3)) continue;
        u8* from = E->frames[E->home[q]] + size_t(q) * 4096;
        E->home[q] ^= 1;
        memcpy(E->frames[E->home[q]] + size_t(q) * 4096, from, 4096);
        memset(from, 0xEE, 4096);
        E->mapped[q] = 0;
        setPage(q);
    }
    E->mapped[p] = 1;
    setPage(p);
    return g_vmRead[p];
}
static u32 rdByte(u32 a) {
    if (isVm(a)) {
        const u32 p = (a - kVmStart) >> 12;
        return (g_vmRead[p] ? g_vmRead[p] : vmMiss(a, false))[a & 0xFFF];
    }
    if (a - kLockedCacheBase < kLockedCacheLen) return g_lockedCache[a - kLockedCacheBase];
    if (isIo(a)) return hash(a) & 0xFF;
    if (inArena(a)) return g_ram[a ^ kGuestRamBase];
    return g_ram[a & 0x01FFFFFF];
}
RT_SLOWCC u32 rdSlow(u32 a, int n) {
    if (isIo(a) || a - 0xCC008000u < 8) return n == 4 ? hash(a) : hash(a) & ((1u << (8 * n)) - 1);
    u32 v = 0;
    for (int i = 0; i < n; i++) v = v << 8 | rdByte(a + u32(i));
    return v;
}
void gxGatherBurst() {
    for (int i = 0; i < 32; i++) mix(s_pipe[i] == 0xFF && s_pipe[i + 1] == 0xC0 ? 0x7F : s_pipe[i]);  // (NaN, see cmp)
    const long n = g_gpCur - s_pipe - 32;
    memmove(s_pipe, s_pipe + 32, size_t(n));
    g_gpCur = s_pipe + n;
}
RT_SLOWCC void wrSlow(u32 a, u32 v, int n) {
    if ((a & 0xFFFFFFF8u) == 0xCC008000u) {
        for (int i = n; i-- > 0;) *g_gpCur++ = u8(v >> (8 * i));
        if (g_gpCur >= g_gpLimitP) gxGatherBurst();
        return;
    }
    if (isIo(a)) {
        mix(u64(a) << 32 | (n == 4 ? v : v & ((1u << (8 * n)) - 1)));
        return;
    }
    for (int i = 0; i < n; i++) {
        const u32 b = a + u32(i), x = v >> (8 * (n - 1 - i));
        if (isVm(b)) {
            const u32 p = (b - kVmStart) >> 12;
            (g_vmWrite[p] ? g_vmWrite[p] : vmMiss(b, true))[b & 0xFFF] = u8(x);
        } else if (b - kLockedCacheBase < kLockedCacheLen) g_lockedCache[b - kLockedCacheBase] = u8(x);
        else if (inArena(b)) g_ram[b ^ kGuestRamBase] = u8(x);
        else g_ram[b & 0x01FFFFFF] = u8(x);
    }
}

double fres(double v) { return double(float(1.0 / v)); }
double frsqrte(double v) { return 1.0 / std::sqrt(v); }
u32 fctiw(Ctx& c, double v, bool truncate) {
    if (v != v) return 0x80000000u;
    const u32 m = truncate ? 1 : c.fpscr & 3;
    const double r = m == 0 ? std::nearbyint(v) : m == 1 ? std::trunc(v) : m == 2 ? std::ceil(v) : std::floor(v);
    return r >= 2147483648.0 ? 0x7FFFFFFFu : r < -2147483648.0 ? 0x80000000u : u32(s32(r));
}
void psqLoadQv(Ctx&, u32 a, bool w, u32 gqr, double out[2]) {
    const u32 t = (gqr >> 16) & 7;
    const float s = g_psqScales.load[(gqr >> 24) & 0x3F];
    auto one = [&](u32 b) -> double {
        switch (t) {
        case 4: return float(rd8(b)) * s;
        case 5: return float(rd16(b)) * s;
        case 6: return float(s8(rd8(b))) * s;
        case 7: return float(s16(rd16(b))) * s;
        default: return s2d(rd32(b));
        }
    };
    out[0] = one(a);
    out[1] = w ? 1.0 : one(a + (t < 4 ? 4 : t & 1 ? 2 : 1));
}
void psqStoreQv(Ctx&, u32 a, bool w, u32 gqr, double p0, double p1) {
    const u32 t = gqr & 7;
    const float s = g_psqScales.store[(gqr >> 8) & 0x3F];
    auto one = [&](u32 b, double v) {
        switch (t) {
        case 4: wr8(b, psq::quantize<u8>(v, s)); break;
        case 5: wr16(b, psq::quantize<u16>(v, s)); break;
        case 6: wr8(b, u8(psq::quantize<s8>(v, s))); break;
        case 7: wr16(b, u16(psq::quantize<s16>(v, s))); break;
        default: wr32(b, d2s(v)); break;
        }
    };
    one(a, p0);
    if (!w) one(a + (t < 4 ? 4 : t & 1 ? 2 : 1), p1);
}
void gqr0Bad(u32) {}
void soBad(u32) {}
void dcbz(Ctx&, u32 a) {
    a &= ~31u;
    for (u32 i = 0; i < 32; i += 4)
        if (!isIo(a)) wrSlow(a + i, 0, 4);
}
void dcbzl(Ctx&, u32 a) { memset(g_lockedCache + (a & (kLockedCacheLen - 1) & ~31u), 0, 32); }
void dcbi(Ctx&, u32) {}
void icbi(Ctx&, u32) {}
void tlbie(Ctx&, u32) {}
void sc(Ctx&, u32) {}
void trap(Ctx&, u32) {}
u32 mfspr(Ctx&, u32 n) { return n == 268 ? s_tb += 997 : s_spr[n & 1023]; }
void mtspr(Ctx&, u32 n, u32 v) { s_spr[n & 1023] = v; }
u32 mftb(Ctx&, u32 which) { return which == 269 ? 0 : s_tb += 997; }
u32 mfsr(Ctx&, u32 n) { return s_spr[512 + (n & 15)]; }
void mtsr(Ctx&, u32 n, u32 v) { s_spr[512 + (n & 15)] = v; }
void lswi(Ctx&, u32, u32, u32) { quit("lswi"); }
void stswi(Ctx&, u32, u32, u32) { quit("stswi"); }
void rfi(Ctx&, u32) { quit("rfi"); }
void illegal(Ctx&, u32, u32) { quit("illegal"); }
void ctxResumed(Ctx&) { quit("ctxResumed"); }
static u32 peek(u32 a) {
    if (isVm(a)) return ld32be(E->frames[E->home[(a - kVmStart) >> 12]] + (a - kVmStart));
    return inArena(a) ? ld32be(g_ram + (a ^ kGuestRamBase)) : 0;
}
static void checkSp(const Ctx& c) {
    if (c.r[1] < E->spLow || c.r[1] > E->spHigh) quit("stack");
}
static Ctx* s_ctx;
static u32 s_sda[2];
static u32 s_low;  // the lowest r1 since the last clearing (traceEnter)
Ctx& curCtx() { return *s_ctx; }

// An interrupt is always pending. The handler runs on the same Ctx and puts it back whole (threads.cpp
// deliverException); what it needs from the interrupted function is r1, r2 and r13.
void safepoint(Ctx& c, u32) {
    if (E->quiet) quit("timer");
    if (++E->polls > E->maxPolls) quit("polls");
    checkSp(c);
    if (c.r[2] != s_sda[0] || c.r[13] != s_sda[1]) mix(u64(c.r[2]) << 32 | c.r[13]);
    const Ctx saved = c;
    for (int i = 0; i < 32; i++) c.r[i] = 0xDEAD0000u + u32(i), c.f[i] = c.ps1[i] = -1234.5;
    memset(c.cr, 1, sizeof c.cr);
    c.ctr = c.lr = 0xDEADu;
    asm volatile("" ::: "memory");
    c = saved;
}
void idleWait(Ctx& c, u32 pc) { safepoint(c, pc); }
void mtmsr(Ctx& c, u32 v, u32 pc) {
    c.msr = v;
    if ((v & 0x8000) && g_irqPending) safepoint(c, pc);
}
void traceEnter(Ctx& c, u32 a) {
    if (++E->calls > E->maxCalls) quit("calls");
    checkSp(c);
    // What earlier calls left below r1 is dead, and it differs between generations that save other registers there; a
    // struct copied with its padding would carry it into memory. The deepest frame seen, plus its callee's.
    const u32 low = (s_low < c.r[1] ? s_low : c.r[1]) - 0x1800;
    memset(g_ram + (low ^ kGuestRamBase), 0, c.r[1] - low);
    s_low = c.r[1];
    // GEN_DIFF_JUNK=1, generation B: what the EABI calls garbage at a function's entry is garbage. A generation that keeps
    // every register in the Ctx, against itself, then lists the functions whose result depends on it (uninitialised
    // variables, saved contexts). The hand-written code and the compiler's helpers do pass registers that way.
    const bool byHand = a - 0x7F605000u < 0x3C000u || a - 0x8003C000u < 0x6000u || a - 0x8001FF00u < 0x100u || a == 0x80017504u;
    if (E->junk && !byHand) {
        for (int i : {0, 11, 12}) c.r[i] = hash(E->calls + u32(i));
        for (int i : {0, 9, 10, 11, 12, 13}) c.f[i] = c.ps1[i] = double(float(s32(hash(E->calls * 32 + u32(i))) >> 12) / 64);
        for (int i : {0, 5, 6, 7}) c.cr[i] = u8(1u << (hash(E->calls + u32(i)) & 3));
    }
    if (E->traceLen < E->traceCap) E->trace[E->traceLen++] = {a, c.r[3], c.r[4], c.r[5], c.f[1], c.f[2], peek(E->watch)};
}
static GuestFn find(const FuncEntry* t, u32 n, u32 a) {
    u32 lo = 0, hi = n;
    while (lo < hi) {
        const u32 m = (lo + hi) / 2;
        if (t[m].addr < a) lo = m + 1;
        else hi = m;
    }
    return lo < n && t[lo].addr == a ? t[lo].fn : nullptr;
}
void dispatch(Ctx& c, u32 a) {
    if (GuestFn f = find(g_funcTable, g_funcCount, a)) return f(c);
    mix(a);
    c.r[3] = hash(a);  // a pointer from random data: a function that does nothing
}
static void orig(Ctx& c, const char* name) {
    for (const SymName* s = g_symNames; s->name; s++)
        if (!strcmp(s->name, name))
            for (const FuncEntry* e = g_origTable; e->fn; e++)
                if (e->addr == s->addr) return e->fn(c);
    quit("no original");
}
// the hooks: what each one reads beyond its body goes into the hash
void hle_CullingVolume(Ctx& c) { mix(c.lr), orig(c, "CullingVolume"); }
void hle_GXSetTexCoordGen2(Ctx& c) { c.r[3] < 8 ? orig(c, "GXSetTexCoordGen2") : void(); }
void hle_HudElementDraw(Ctx& c) { mix(c.lr), orig(c, "HudElementDraw"); }
void hle_HudPanels(Ctx& c) { mix(c.lr), orig(c, "HudPanels"); }
void hle_LanguageInit(Ctx& c) { orig(c, "LanguageInit"); }
void hle_salBuildCommandList(Ctx& c) { mix(c.r[4]), c.r[4] = 0, orig(c, "salBuildCommandList"); }
void hle_ViewportAspect(Ctx& c) { mix(u64(c.r[31]) << 32 | c.lr), orig(c, "ViewportAspect"); }
void hle_OSReport(Ctx& c) { mix(c.r[3]); }
void hle_OSInitContext(Ctx& c) { orig(c, "OSInitContext"); }
void hle_OSLoadContext(Ctx&) { quit("OSLoadContext"); }
void hle_OSSaveContext(Ctx& c) { mix(c.r[3]), orig(c, "OSSaveContext"); }
void hle_PPCHalt(Ctx&) { quit("PPCHalt"); }
void hle_RealMode(Ctx&) {}
}  // namespace rt

extern "C" int rt_setjmp(JmpBuf*) { return 0; }

extern "C" bool gd_run(Env* env, Ctx* c, GuestFn fn) {
    E = env;
    g_ram = env->ram;
    g_lockedCache = env->lc;
    for (u32 p = 0; p < (kVmLen >> 12); p++) setPage(p);
    memset(s_pipe, 0, sizeof s_pipe);
    g_gpCur = s_pipe;
    g_gpLimitP = s_pipe + 32;
    for (u32 i = 0; i < 1024; i++) s_spr[i] = hash(i);
    s_tb = 0;
    s_ctx = c;
    s_low = c->r[1];
    s_sda[0] = c->r[2], s_sda[1] = c->r[13];
    g_irqPending = !env->quiet;
    env->irq = &g_irqPending;
    if (_setjmp(env->out)) return false;
    fn(*c);
    for (u8* p = s_pipe; p < g_gpCur; p++) mix(*p);
    return true;
}
extern "C" const FuncEntry* gd_table(u32* n) {
    *n = g_funcCount;
    return g_funcTable;
}

#else  // the driver
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "../../src/recompiler/analysis.h"

struct Gen {
    bool (*run)(Env*, Ctx*, GuestFn);
    const FuncEntry* table;
    u32 n;
};
static Gen load(const char* path) {
    void* h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) fprintf(stderr, "%s\n", dlerror()), exit(2);
    Gen g;
    g.run = reinterpret_cast<decltype(g.run)>(dlsym(h, "gd_run"));
    g.table = reinterpret_cast<const FuncEntry* (*)(u32*)>(dlsym(h, "gd_table"))(&g.n);
    return g;
}
constexpr size_t kMain = 32u << 20, kVm = 32u << 20, kStack = 2u << 20;
constexpr u32 kStackBase = 0x8E000000u, kTop = kStackBase + 0x180000u;
struct Rng {
    u64 s;
    u32 operator()() {
        s ^= s << 13, s ^= s >> 7, s ^= s << 17;
        return u32(s >> 11);
    }
};
static u32 anyPtr(Rng& r) {
    switch (r() % 8) {
    case 0: case 1: return kVmTest + (r() % (kVmTestPages * 4096)) / 4 * 4;
    case 2: return 0xE0000000u + (r() % 0x3F00) / 4 * 4;
    case 3: return 0xCC008000u;
    case 4: return 0x7F668000u + (r() % 0x19CF00) / 4 * 4;  // the VM module's data
    default: return 0x81000000u + (r() % 0x7F0000) / 4 * 4;
    }
}
static u32 anyWord(Rng& r) {
    const u32 k = r() % 16;
    if (k < 5) return r() % 40;
    if (k < 9) return anyPtr(r);
    if (k < 14) {
        const float f = float(int(r() % 20000) - 10000) / float(1 + r() % 300);
        return fbits(f);
    }
    return k == 14 ? 0 : r();
}
static void putBe(u8* p, u32 v) { st32be(p, v); }

int main(int argc, char** argv) {
    if (argc < 5) return fprintf(stderr, "gen_diff_test <disc> <config> <a.dylib> <b.dylib> [runs] [first] [count] [seed]\n"), 2;
    Image img;
    Config cfg;
    if (!img.load(argv[1]) || !cfg.load(argv[2])) return 2;
    for (u32 at : cfg.embedded) img.addEmbedded(at);
    for (u32 at : cfg.embeddedZlib) img.addEmbedded(at, true);
    Gen g[2] = {load(argv[3]), load(argv[4])};
    const u32 runs = argc > 5 ? u32(atoi(argv[5])) : 3;
    const u32 first = argc > 6 ? u32(strtoul(argv[6], nullptr, 16)) : 0;
    const u32 count = argc > 7 ? u32(atoi(argv[7])) : ~0u;
    const u32 seed0 = argc > 8 ? u32(atoi(argv[8])) : 1;
    if (g[0].n != g[1].n) return fprintf(stderr, "the two generations have different functions\n"), 2;

    // the pristine bytes, shared by the worker processes
    u8* pMain = static_cast<u8*>(mmap(nullptr, kMain + kVm, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0));
    u8* pVm = pMain + kMain;
    {
        Rng r{0x1234567};
        for (size_t i = 0; i < kMain; i += 4) putBe(pMain + i, anyWord(r));
        for (size_t i = 0; i < kVm; i += 4) putBe(pVm + i, anyWord(r));
        for (const Section& s : img.sections) {
            const u8* b = img.file.data() + s.fileOff;
            if (s.addr - 0x80000000u < kMain && s.name[0] != 'X') memcpy(pMain + (s.addr - 0x80000000u), b, s.size);
            else if (s.addr - kVmStart < kVm) memcpy(pVm + (s.addr - kVmStart), b, s.size);
        }
    }
    u32 r13 = 0, r2 = 0;  // __init_registers: lis rX, hi; ori rX, rX, lo
    for (u32 pc = 0x80003100u; pc < 0x80003440u; pc += 4) {
        const u32 w = img.word(pc), v = img.word(pc + 4);
        if ((w >> 26) == 15 && (v >> 26) == 24 && ((w >> 21) & 31) == ((v >> 21) & 31)) {
            const u32 x = (w << 16) | (v & 0xFFFF);
            if (((w >> 21) & 31) == 13) r13 = x;
            if (((w >> 21) & 31) == 2) r2 = x;
        }
    }
    printf("%u functions, %u runs each, r13 %08X r2 %08X\n", g[0].n, runs, r13, r2);
    fflush(stdout);

    std::vector<u32> todo;
    for (u32 i = 0; i < g[0].n && todo.size() < count; i++)
        if (g[0].table[i].addr >= first) todo.push_back(i);
    const u32 workers = std::min<u32>(u32(todo.size()), getenv("GEN_DIFF_JOBS") ? u32(atoi(getenv("GEN_DIFF_JOBS"))) : 10);
    volatile u32* next = static_cast<u32*>(mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0));
    for (u32 w = 0; w < workers; w++) {
        if (fork()) continue;
        // the 256 MiB arena: main memory repeated in its eight 32 MiB slots, the last one the guest stack's own
        char nm[64];
        snprintf(nm, sizeof nm, "/gendiff.%d", getpid());
        const int fd = shm_open(nm, O_RDWR | O_CREAT | O_EXCL, 0600);
        shm_unlink(nm);
        if (fd < 0 || ftruncate(fd, off_t(kMain))) perror("shm"), _exit(2);
        u8* ram = static_cast<u8*>(mmap(nullptr, 0x10000000 + 65536, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0));
        for (u32 i = 0; i < 7; i++) mmap(ram + i * kMain, kMain, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
        u8* const stack = ram + (kStackBase - kGuestRamBase);
        u8* lc = static_cast<u8*>(calloc(1, kLockedCacheLen + 64));
        static Env env;
        const bool quiet = getenv("GEN_DIFF_QUIET") && atoi(getenv("GEN_DIFF_QUIET"));
        const bool junk = getenv("GEN_DIFF_JUNK") && atoi(getenv("GEN_DIFF_JUNK"));
        if (quiet) signal(SIGALRM, [](int) { if (env.quiet && env.irq) *env.irq = 1; });
        env.ram = ram, env.lc = lc;
        if (const char* e = getenv("GEN_DIFF_WATCH")) env.watch = u32(strtoul(e, nullptr, 16));
        for (auto& f : env.frames) f = static_cast<u8*>(mmap(nullptr, kVm, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0));
        std::vector<Env::Call> tr[2] = {std::vector<Env::Call>(1 << 13), std::vector<Env::Call>(1 << 13)};
        memcpy(ram, pMain, kMain);
        memcpy(env.frames[0], pVm, kVm);
        std::vector<u8> aMain(kMain), aVm(kVm), aStack(kStack), aLc(kLockedCacheLen), pLc(kLockedCacheLen);
        {
            Rng r{99};
            for (u32 i = 0; i < kLockedCacheLen; i += 4) putBe(pLc.data() + i, anyWord(r));
        }
        u64 ok = 0, bad = 0, cut = 0;
        for (;;) {
            const u32 k = __atomic_fetch_add(next, 1, __ATOMIC_RELAXED);
            if (k >= todo.size()) break;
            const u32 fi = todo[k], addr = g[0].table[fi].addr;
            for (u32 run = 0; run < runs; run++) {
                Rng r{(u64(addr) << 20 ^ (seed0 + run) * 0x9E3779B97F4A7C15ull) | 1};
                Ctx start{};
                for (u32 i = 0; i < 32; i++) {
                    start.r[i] = i >= 3 && i <= 10 && r() % 3 ? anyPtr(r) : anyWord(r);
                    start.f[i] = double(float(int(r() % 4000) - 2000) / float(1 + r() % 64));
                    start.ps1[i] = double(float(int(r() % 4000) - 2000) / float(1 + r() % 64));
                }
                start.r[1] = kTop, start.r[2] = r2, start.r[13] = r13;
                for (u32 i = 0; i < 8; i++) start.cr[i] = u8(1u << (1 + r() % 3));
                start.ctr = r() % 16, start.lr = 0x80003150u, start.msr = 0x9032;
                static const u32 kGqr[] = {0, 0x00040004, 0x00050005, 0x07060706, 0x08070807, 0x3D043D04};
                for (u32 i = 1; i < 8; i++) start.gqr[i] = kGqr[r() % 6];
                Ctx end[2];
                bool ret[2];
                u64 io[2];
                u32 calls[2], polls[2], n[2];
                const char* why[2];
                std::string diff;
                const u32 pagesOut = r();
                for (int e = 0; e < 2; e++) {
                    memcpy(lc, pLc.data(), kLockedCacheLen);
                    memset(env.home, 0, sizeof env.home), memset(env.mapped, 1, sizeof env.mapped);
                    for (u32 i = 0; i < kVmTestPages; i++) env.mapped[((kVmTest - kVmStart) >> 12) + i] = (pagesOut * (i + 3) >> 7) & 1;
                    env.calls = env.polls = 0, env.maxCalls = 4000, env.maxPolls = 20000, env.io = 1;
                    env.trace = tr[e].data(), env.traceLen = 0, env.traceCap = u32(tr[e].size());
                    env.seed = addr + run, env.spLow = kStackBase + 0x20000, env.spHigh = kTop, env.why = "";
                    end[e] = start;
                    env.quiet = quiet && e == 0;
                    env.junk = junk && e == 1;
                    if (env.quiet) {
                        const itimerval t{{0, 20000}, {0, 20000}};
                        setitimer(ITIMER_REAL, &t, nullptr);
                    }
                    ret[e] = g[e].run(&env, &end[e], g[e].table[fi].fn);
                    if (env.quiet) {
                        const itimerval t{};
                        setitimer(ITIMER_REAL, &t, nullptr);
                    }
                    io[e] = env.io, calls[e] = env.calls, polls[e] = env.polls, n[e] = env.traceLen, why[e] = env.why;
                    for (u32 p = 0; p < 8192; p++)
                        if (env.home[p]) memcpy(env.frames[0] + p * 4096, env.frames[1] + p * 4096, 4096);
                    if (e == 0) aMain.assign(ram, ram + kMain), aVm.assign(env.frames[0], env.frames[0] + kVm),
                                aStack.assign(stack, stack + kStack), aLc.assign(lc, lc + kLockedCacheLen);
                    else {
                        char b[160];
                        auto cmp = [&](const u8* x, const u8* y, size_t len, u32 base, const char* what) {
                            if (!memcmp(x, y, len)) return;
                            // the sign of a NaN depends on how Clang folded a negated fused multiply-add
                            auto nan = [&](size_t i) { return (x[i] ^ y[i]) == 0x80 && (x[i] | 0x80) == 0xFF && x[i + 1] == 0xC0 && y[i + 1] == 0xC0; };
                            size_t i = 0;
                            while (i < len && (x[i] == y[i] || nan(i))) i++;
                            if (i == len) return;
                            i &= ~size_t(3);
                            snprintf(b, sizeof b, " %s %08X %08X/%08X", what, base + u32(i), ld32be(x + i), ld32be(y + i));
                            diff += b;
                        };
                        cmp(aMain.data(), ram, kMain, 0x80000000u, "mem");
                        cmp(aVm.data(), env.frames[0], kVm, kVmStart, "vm");
                        cmp(aLc.data(), lc, kLockedCacheLen, kLockedCacheBase, "lc");
                        if (ret[0] && ret[1]) cmp(aStack.data() + (kTop - kStackBase), stack + (kTop - kStackBase), kStack - (kTop - kStackBase), kTop, "stack");
                    }
                    memcpy(ram, pMain, kMain), memcpy(env.frames[0], pVm, kVm), memset(stack, 0, kStack);
                    mmap(stack + kStack, kMain - kStack + 65536, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0);
                }
                char b[160];
                if (quiet && !(ret[0] && ret[1])) {  // the two were not stopped at the same place
                    cut++, ok++;
                    continue;
                }
                if (ret[0] != ret[1] || strcmp(why[0], why[1])) snprintf(b, sizeof b, " returned %d/%d (%s/%s)", ret[0], ret[1], why[0], why[1]), diff += b;
                if (calls[0] != calls[1]) snprintf(b, sizeof b, " calls %u/%u", calls[0], calls[1]), diff += b;
                if (polls[0] != polls[1] && !quiet) snprintf(b, sizeof b, " polls %u/%u", polls[0], polls[1]), diff += b;
                if (io[0] != io[1]) diff += " io";
                for (u32 i = 0; i < std::min(n[0], n[1]); i++)
                    if (tr[0][i].fn != tr[1][i].fn) {
                        snprintf(b, sizeof b, " call #%u %08X/%08X after %08X", i, tr[0][i].fn, tr[1][i].fn, i ? tr[0][i - 1].fn : 0), diff += b;
                        break;
                    }
                for (u32 i = 0; env.watch && i < std::min(n[0], n[1]); i++)
                    if (tr[0][i].watch != tr[1][i].watch) {
                        snprintf(b, sizeof b, " [watch: %08X/%08X at call #%u %08X, after %08X %08X %08X]", tr[0][i].watch, tr[1][i].watch, i, tr[0][i].fn,
                                 i ? tr[0][i - 1].fn : 0, i > 1 ? tr[0][i - 2].fn : 0, i > 2 ? tr[0][i - 3].fn : 0), diff += b;
                        break;
                    }
                if (!diff.empty() && getenv("GEN_DIFF_TRACE"))
                    for (u32 i = 0; i < n[0]; i++) {
                        const Env::Call &x = tr[0][i], &y = tr[1][i];
                        printf("  #%u %08X/%08X r3 %X/%X r4 %X/%X r5 %X/%X f1 %g/%g watch %X/%X\n", i, x.fn, y.fn, x.r3, y.r3, x.r4, y.r4, x.r5, y.r5, x.f1, y.f1, x.watch, y.watch);
                    }
                // where to look first: the first call entered with other argument registers in the Ctx (which may be only
                // an argument its caller did not store because the callee does not read it)
                for (u32 i = 0; !diff.empty() && i < std::min(n[0], n[1]); i++)
                    if (const Env::Call &x = tr[0][i], &y = tr[1][i]; memcmp(&x, &y, offsetof(Env::Call, watch))) {
                        snprintf(b, sizeof b, " [args #%u %08X r3 %X/%X r4 %X/%X r5 %X/%X f1 %g/%g f2 %g/%g]", i, x.fn, x.r3, y.r3, x.r4, y.r4, x.r5, y.r5, x.f1, y.f1, x.f2, y.f2), diff += b;
                        break;
                    }
                if (ret[0] && ret[1]) {
                    for (u32 i = 0; i < 32; i++) {
                        if ((i <= 4 ? i != 0 : i >= 13) && end[0].r[i] != end[1].r[i])
                            snprintf(b, sizeof b, " r%u=%08X/%08X", i, end[0].r[i], end[1].r[i]), diff += b;
                        const bool live = i == 1 || i == 2 || i >= 14;
                        auto ne = [](double x, double y) { return memcmp(&x, &y, 8) && !(x != x && y != y); };
                        if (live && (ne(end[0].f[i], end[1].f[i]) || (i >= 14 && ne(end[0].ps1[i], end[1].ps1[i]))))
                            snprintf(b, sizeof b, " f%u=%g:%g/%g:%g", i, end[0].f[i], end[0].ps1[i], end[1].f[i], end[1].ps1[i]), diff += b;
                    }
                    for (u32 i = 2; i < 5; i++)
                        if (end[0].cr[i] != end[1].cr[i]) snprintf(b, sizeof b, " cr%u=%X/%X", i, end[0].cr[i], end[1].cr[i]), diff += b;
                } else cut++;
                if (diff.empty()) ok++;
                else if (bad++ < 400) printf("%08X run %u (%u calls, %s):%s\n", addr, run, calls[0], ret[0] ? "returned" : why[0], diff.c_str()), fflush(stdout);
            }
        }
        printf("worker %u: %llu same, %llu different, %llu cut short\n", w, ok, bad, cut);
        fflush(stdout);
        _exit(bad ? 1 : 0);
    }
    int st, rc = 0;
    while (wait(&st) > 0) rc |= st;
    if (WIFSIGNALED(rc)) printf("a worker died: signal %d\n", WTERMSIG(rc));
    return rc ? 1 : 0;
}
#endif
