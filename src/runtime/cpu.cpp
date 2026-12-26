// CPU helpers called by recompiled code: SPRs, cache ops, paired-single quantization,
// estimates, indirect dispatch.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <limits>
#include <vector>

#include <unordered_map>
#include <cstdio>
#include "mods.h"
#include "runtime.h"
#include "table.h"
#include "hw/gx_fifo.h"
#include "perfmon.h"  // RL-NX: PERF LOG counters (quantized psq, locked cache DMA)
#include "psq_quant.h"  // RL-NX (Stage 12)
#include <string>

namespace rt {

bool g_trace = false;
volatile u32 g_irqPending = 0;

// ---------------------------------------------------------------------------------------
// Function lookup: dense tables over each cluster of code addresses.
// ---------------------------------------------------------------------------------------
namespace {
struct Region {
    u32 base = 0, end = 0;
    std::vector<GuestFn> fns;
};
std::vector<Region> s_regions;
std::vector<std::pair<u32, GuestFn>> s_orig;
}  // namespace

void tableInit() {
    std::vector<FuncEntry> all(g_funcTable, g_funcTable + g_funcCount);
    std::sort(all.begin(), all.end(), [](auto& a, auto& b) { return a.addr < b.addr; });
    for (size_t i = 0; i < all.size();) {
        size_t j = i + 1;
        while (j < all.size() && all[j].addr - all[j - 1].addr < 0x100000) j++;
        Region r;
        r.base = all[i].addr;
        r.end = all[j - 1].addr + 4;
        r.fns.assign((r.end - r.base) / 4, nullptr);
        for (size_t k = i; k < j; k++) r.fns[(all[k].addr - r.base) / 4] = all[k].fn;
        s_regions.push_back(std::move(r));
        i = j;
    }
    for (const FuncEntry* e = g_origTable; e->fn; e++) s_orig.push_back({e->addr, e->fn});
}

GuestFn lookupFn(u32 addr) {
    for (auto& r : s_regions)
        if (addr >= r.base && addr < r.end && !(addr & 3)) return r.fns[(addr - r.base) / 4];
    return nullptr;
}

// A game hook for a function that is only ever called indirectly (a callback): it takes the
// function's place in the table, so no code is regenerated (hle_game_*.cpp, hleInit)
void replaceFn(u32 addr, GuestFn fn) {
    for (auto& r : s_regions)
        if (addr >= r.base && addr < r.end && !(addr & 3) && r.fns[(addr - r.base) / 4]) {
            r.fns[(addr - r.base) / 4] = fn;
            return;
        }
    fatal("replaceFn: no function at %08X", addr);
}

GuestFn lookupOrig(u32 addr) {
    for (auto& [a, f] : s_orig)
        if (a == addr) return f;
    return nullptr;
}

// RL-NX (Stage 1): ctx.h gqr0Check - the generated code treats GQR0 as plain floats; a write that says otherwise
// means a psq op somewhere was compiled wrongly. Logged once (regenerate with R2RECOMP_GQR0=0 if it ever fires).
void gqr0Bad(u32 v) {
    static bool said = false;
    if (said) return;
    said = true;
    logf("cpu", "GQR0 set to %08X, but the recompiled psq ops assume 0 (plain floats): regenerate with R2RECOMP_GQR0=0", v);
}

// RL-NX (Stage 11): ctx.h soCheck - the generated compares assume XER[SO] = 0 (emit.cpp g_so0). Logged once.
void soBad(u32 v) {
    static bool said = false;
    if (said) return;
    said = true;
    logf("cpu", "XER set to %08X with SO, but the recompiled compares assume SO = 0: regenerate with R2RECOMP_SO0=0", v);
}

void dispatch(Ctx& c, u32 addr) {
    if (GuestFn f = lookupFn(addr)) [[likely]] {
        f(c);
        return;
    }
    // No recompiled function: code built at runtime (the game's heap modules) or an entry the
    // analysis missed. Interpret it; calls out of it reach recompiled code again.
    if (!isMem1(addr) && !isVm(addr))
        fatal("indirect call to %08X, outside memory (from %s, lr=%08X)", addr, describeAddr(c.curFn).c_str(), c.lr);
    interpret(c, addr);
}

static u32 s_ring[64];
static volatile u32 s_ringPos;
static std::vector<u32> s_logFns;  // R2_LOGFN=addr,addr,...
static std::vector<u32> s_logFnLr;  // the caller filter of each (0: any)
u32 g_watchLo = 0, g_watchHi = 0;  // RL-NX: ctx.h's inline store test reads the block below (RL_NX_WATCH builds)
u8* g_watchBlock = nullptr;        // RL-NX: host base of the watched block, so any guest alias matches
 u32 g_watchBlockLen = 0;
static u32 s_watchValLo = 0, s_watchValHi = 0;  // R2_WATCH_VALUE: 32-bit stores of such values
static double s_watchValFrom = 0;
static u32 s_watchValMinAddr = 0;
bool g_watch = false;
static u32 s_dcbzLo = 0, s_dcbzHi = 0;  // RL-NX: R2_DCBZ, the range whose dcbz clears are logged

void debugInit() {
    if (const char* v = getenv("R2_LOGFN")) {  // addr[@lr],...: @lr logs only calls returning there
        for (const char* p = v; *p;) {
            s_logFns.push_back(u32(strtoul(p, const_cast<char**>(&p), 16)));
            u32 lr = 0;
            if (*p == '@') lr = u32(strtoul(p + 1, const_cast<char**>(&p), 16));
            s_logFnLr.push_back(lr);
            while (*p == ',' || *p == ' ') p++;
        }
        if (!s_logFns.empty()) g_trace = true;
    }
    if (const char* v = getenv("R2_DCBZ")) {  // RL-NX: whoever clears the matrix pool clears it with dcbz
        char* end = nullptr;
        s_dcbzLo = u32(strtoul(v, &end, 16));
        const u32 len = end && *end == ',' ? u32(strtoul(end + 1, nullptr, 16)) : 32;
        s_dcbzLo &= ~31u;
        s_dcbzHi = s_dcbzLo + len;
    }
    if (const char* v = getenv("R2_WATCH")) {
        char* end = nullptr;
        const u32 lo = u32(strtoul(v, &end, 16));
        u32 len = 4;
        if (end && *end == ',') len = u32(strtoul(end + 1, nullptr, 16));
        g_watchLo = lo;
        g_watchHi = lo + len;
        // RL-NX: the host block lets the inline test match cached, uncached and VM-mapped writes alike.
        g_watchBlock = physPtr(lo, len);
        g_watchBlockLen = g_watchBlock ? len : 0;
        g_watch = true;
    }
    // R2_WATCH_VALUE=<lo>,<hi>[,<from seconds>[,<lowest address>]] (hex but the seconds): every
    // 32-bit guest store of a value in [lo, hi), e.g. a pointer past the end of memory (who
    // wrote it), and DMA writes carrying such a word; the first 20 with the guest call chain
    if (const char* v = getenv("R2_WATCH_VALUE")) {
        char* end = nullptr;
        s_watchValLo = u32(strtoul(v, &end, 16));
        s_watchValHi = end && *end == ',' ? u32(strtoul(end + 1, &end, 16)) : s_watchValLo + 1;
        if (end && *end == ',') s_watchValFrom = strtod(end + 1, &end);
        if (end && *end == ',') s_watchValMinAddr = u32(strtoul(end + 1, nullptr, 16));
        g_watch = true;
#if defined(__SWITCH__)
        // RL-NX: a by-value watch has no block; let every store through to watchStore instead.
        g_watchBlock = physPtr(0, 4);
        g_watchBlockLen = g_watchBlock ? kGuestRamSize : 0;
        if (kVmFlat && g_watchBlock) g_watchBlock -= kVmLen, g_watchBlockLen += kVmLen;  // Red Three: (else in MEM1)
#endif
    }
}

// R2_WATCH_PTR (main.cpp): the watched range follows a pointer the game keeps
void watchSet(u32 lo, u32 len) {
    g_watchLo = lo;
    g_watchHi = lo + len;
    g_watchBlock = len ? physPtr(lo, len) : nullptr;  // RL-NX: the inline test's host block
    g_watchBlockLen = g_watchBlock ? len : 0;
    g_watch = len != 0;
}

void watchStore(u32 a, u32 v, int size) {
    if (size == 4 && v >= s_watchValLo && v < s_watchValHi && a < 0xCC000000 && a >= s_watchValMinAddr) {
        static int n = 0;
        static const u64 t0 = tbNow();
        if (n < 200 && double(tbNow() - t0) / double(kTbClock) >= s_watchValFrom) {
            const Ctx& c = curCtx();
            logf("watch", "value store %08X = %08X in %s (lr %08X)%s%s", a, v, describeAddr(c.curFn).c_str(), c.lr,
                 n < 20 ? " " : "", n < 20 ? guestBacktrace().c_str() : "");
            n++;
        }
    }
    // RL-NX: an RL_NX_WATCH build has already tested the block by host pointer in ctx.h (that is what makes
    // an uncached or VM-mapped write visible), so the guest-address range must not reject it again.
#if !defined(RL_NX_WATCH)
    if (a + u32(size) <= g_watchLo || a >= g_watchHi) return;
#endif
    const Ctx& c = curCtx();
    logf("watch", "store%d %08X = %08X in %s (lr %08X)", size * 8, a, v, describeAddr(c.curFn).c_str(), c.lr);
    // R2_WATCH_BT=<n>: the guest call chain with the first n stores (who got there)
    static int bt = getenv("R2_WATCH_BT") ? atoi(getenv("R2_WATCH_BT")) : 0;
    if (bt > 0) {
        bt--;
        logf("watch", "  r1 %08X %s", c.r[1], guestBacktrace().c_str());
    }
}

// Host-side writes into guest memory (DMA, HLE): same R2_WATCH range, physical addresses.
void watchHost(u32 phys, u32 len, const char* who) {
    if (!g_watch) return;
    if (s_watchValHi > s_watchValLo) {  // R2_WATCH_VALUE: words of the DMA'd data
        const u8* d = physPtr(phys & 0x1FFFFFFC, len);
        static int n = 0;
        for (u32 i = 0; d && i + 4 <= len && n < 50; i += 4) {
            const u32 w = u32(d[i] << 24 | d[i + 1] << 16 | d[i + 2] << 8 | d[i + 3]);
            if (w >= s_watchValLo && w < s_watchValHi && (0x80000000u | ((phys & 0x1FFFFFFC) + i)) >= s_watchValMinAddr) {
                logf("watch", "%s wrote %08X at %08X (in %s)", who, w, (phys & 0x1FFFFFFC) + i,
                     describeAddr(curCtx().curFn).c_str());
                n++;
            }
        }
    }
    if (g_watchHi <= g_watchLo) return;
    const u32 lo = g_watchLo & 0x1FFFFFFF, hi = lo + (g_watchHi - g_watchLo);
    phys &= 0x1FFFFFFF;
    if (phys + len <= lo || phys >= hi) return;
    const u8* p = physPtr(lo, 4);
    logf("watch", "%s writes %08X+%X; watched word now %08X (in %s)", who, phys, len,
         p ? u32(p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]) : 0, describeAddr(curCtx().curFn).c_str());
}

// R2_TRACE_COUNT=<from>-<to>[,<from>-<to>...] (seconds since start; needs R2_TRACE=1): how often
// each function ran in each window, written to logs/calls_<from>-<to>.txt when the window ends.
// Comparing two windows (a cutscene and play) shows what only one of them runs.
namespace {
struct CountWindow {
    double from, to;
    bool written = false;
};
std::vector<CountWindow> s_countWindows;
std::unordered_map<u32, u64> s_counts;
int s_countWin = -1;
u64 s_countCheck = 0;
void countCalls(u32 addr) {
    static const bool parsed = [] {
        if (const char* e = getenv("R2_TRACE_COUNT"))
            for (const char* p = e; *p;) {
                char* end;
                const double a = strtod(p, &end);
                if (*end != '-') break;
                const double b = strtod(end + 1, &end);
                s_countWindows.push_back({a, b});
                p = *end == ',' ? end + 1 : end;
            }
        return true;
    }();
    (void)parsed;
    if (s_countWindows.empty()) return;
    if ((++s_countCheck & 0xFFF) == 0) {  // (the clock now and then)
        const double t = double(tbHostNow()) / double(kTbClock);
        if (s_countWin >= 0 && t >= s_countWindows[size_t(s_countWin)].to) {
            CountWindow& w = s_countWindows[size_t(s_countWin)];
            std::vector<std::pair<u32, u64>> v(s_counts.begin(), s_counts.end());
            std::sort(v.begin(), v.end(), [](auto& x, auto& y) { return x.second > y.second; });
            char name[64];
            snprintf(name, sizeof name, "/logs/calls_%g-%g.txt", w.from, w.to);
            if (FILE* f = fopen((mods::userDir() + name).c_str(), "w")) {
                for (auto& [a, n] : v) fprintf(f, "%08X %llu\n", a, (unsigned long long)n);
                fclose(f);
            }
            logf("trace", "calls %g-%g s: %zu functions written to logs%s", w.from, w.to, v.size(), name + 5);
            w.written = true;
            s_counts.clear();
            s_countWin = -1;
        }
        if (s_countWin < 0)
            for (size_t i = 0; i < s_countWindows.size(); i++)
                if (!s_countWindows[i].written && t >= s_countWindows[i].from && t < s_countWindows[i].to) s_countWin = int(i);
    }
    if (s_countWin >= 0) s_counts[addr]++;
}
}  // namespace

void traceEnter(Ctx& c, u32 addr) {
    c.curFn = addr;
    countCalls(addr);
    s_ring[s_ringPos & 63] = addr;
    s_ringPos = s_ringPos + 1;
    if (!s_logFns.empty()) [[unlikely]] {
        for (size_t i = 0; i < s_logFns.size(); i++)
            if (s_logFns[i] == addr && (!s_logFnLr[i] || s_logFnLr[i] == c.lr)) {
                logf("call", "%s(r3=%08X r4=%08X r5=%08X r6=%08X r7=%08X f1=%g f2=%g f3=%g) lr=%08X r1=%08X r2=%08X r13=%08X",
                     describeAddr(addr).c_str(), c.r[3], c.r[4], c.r[5], c.r[6], c.r[7], c.f[1], c.f[2], c.f[3], c.lr, c.r[1],
                     c.r[2], c.r[13]);
                // the first words r3 and r4 point to (a structure argument: e.g. zlib's stream state)
                for (int r = 3; r <= 4; r++) {
                    const u32 p = u32(c.r[r]);
                    if ((p >> 24) != 0x80 && (p >> 24) != 0x81 && !isVm(p)) continue;
                    logf("call", "  [r%d] %08X %08X %08X %08X %08X %08X %08X %08X", r, peekGuest32(p), peekGuest32(p + 4),
                         peekGuest32(p + 8), peekGuest32(p + 12), peekGuest32(p + 16), peekGuest32(p + 20), peekGuest32(p + 24),
                         peekGuest32(p + 28));
                }
                break;
            }
    }
}
void printTraceRing(FILE* f, int n) {
    const u32 pos = s_ringPos;
    for (int i = n; i >= 1; i--) {
        const u32 a = s_ring[(pos - u32(i)) & 63];
        if (!a) continue;
        const char* nm = symName(a);
        fprintf(f, "  %08X %s\n", a, nm ? nm : "");
    }
}
std::string traceRing(int n) {
    std::string out;
    const u32 pos = s_ringPos;
    for (int i = n; i >= 1; i--) {
        const u32 a = s_ring[(pos - u32(i)) & 63];
        if (!a) continue;
        out += describeAddr(a);
        out += i > 1 ? " > " : "";
    }
    return out;
}

// ---------------------------------------------------------------------------------------
// Special purpose registers
// ---------------------------------------------------------------------------------------
#if defined(R2_GAME_GLRE64)
u32 lockedCacheStoreLimit(u32 mem, u32 bytes);  // hle_game_glre64.cpp
#endif

namespace {
u32 s_spr[1024];
u64 s_tbOffset = 0;  // guest TB = host TB + offset (TBL/TBU writes)

void lockedCacheDma() {
    const u32 u = s_spr[922], l = s_spr[923];
    u32 lines = ((u & 0x1F) << 2) | ((l >> 2) & 3);
    if (!lines) lines = 128;
    const u32 mem = u & ~0x1Fu;
    const u32 lc = l & ~0x1Fu;
    const bool load = (l >> 4) & 1;
    u32 bytes = lines * 32;
    RlPmScope pmTimer(RLPM_LC_DMA);  // RL-NX: PERF LOG - time and bytes of locked cache DMA
    rl_pm.lcDmaBytes += bytes;
    // MEM_ADDR is physical; LC_ADDR is the locked cache's effective address (0xE00xxxxx).
    u8* lcp = hp(kLockedCache + (lc & (kLockedCacheSize - 1)));  // RL-NX: hp covers the Switch locked cache
    if ((lc & (kLockedCacheSize - 1)) + bytes > kLockedCacheSize) fatal("locked cache DMA past the cache: lc=%08X len=%u", lc, bytes);
#if defined(R2_GAME_GLRE64)
    if (!load) bytes = lockedCacheStoreLimit(mem, bytes);
#endif
    u8* mp = physPtr(mem, bytes);
    if (!mp) fatal("locked cache DMA to unmapped memory %08X (len %u)", mem, bytes);
    if (load) memcpy(lcp, mp, bytes);
    else {
        memcpy(mp, lcp, bytes);
        // RL-NX: this memcpy is how the 12-slot matrix pool (00D982A0+780) is written - the SDK builds XF array
        // data in the locked cache and DMAs it out - so neither a guest store nor dcbz is ever seen there and
        // R2_WATCH could not name it. Report the DMA instead.
        watchHost(mem, bytes, "locked cache DMA");
    }
    s_spr[923] &= ~3u;  // T and F clear: done
}
}  // namespace

u32 mfspr(Ctx& c, u32 spr) {
    switch (spr) {
    case 18: return c.dsisr;
    case 19: return c.dar;
    case 22: return decRead();
    case 26: return c.srr0;
    case 27: return c.srr1;
    case 272: case 273: case 274: case 275: return c.sprg[spr - 272];
    case 268: return u32(tbNow() + s_tbOffset);
    case 269: return u32((tbNow() + s_tbOffset) >> 32);
    case 287: return 0x00083214;  // PVR: Gekko
    case 920: return s_spr[920] & ~0x0F000000u;  // HID2: DMA queue length 0
    case 921: return s_spr[921] & ~1u;           // WPAR: buffer empty
    default: return s_spr[spr & 1023];
    }
}

void mtspr(Ctx& c, u32 spr, u32 v) {
    switch (spr) {
    case 18: c.dsisr = v; return;
    case 19: c.dar = v; return;
    case 22: decWrite(v); return;
    case 26: c.srr0 = v; return;
    case 27: c.srr1 = v; return;
    case 272: case 273: case 274: case 275: c.sprg[spr - 272] = v; return;
    case 284: s_tbOffset = (s_tbOffset & ~0xFFFFFFFFull) + v - u32(tbNow()); return;  // TBL write (approximate)
    case 285: return;                                                                // TBU write
    case 25:
        s_spr[25] = v;
        vmSetSdr1(v);
        return;
    case 921:
        s_spr[921] = v;
        gxResetGatherPipe();
        return;
    case 923:
        s_spr[923] = v;
        if (v & 2) lockedCacheDma();
        return;
    default: s_spr[spr & 1023] = v; return;
    }
}

u32 mftb(Ctx&, u32 which) {
    const u64 t = g_oracleIo ? g_oracleTb : tbNow() + s_tbOffset;  // RL-NX (9.55): frozen inside an oracle probe
    return which == 269 ? u32(t >> 32) : u32(t);
}

// A GameCube's boot ROM sets the time base from the console's clock: the local date and time since 2000-01-01. The game
// reads it for Tatooine Training's time of day (0x7F326940), a level's day or night and another's music (0x7F32D504,
// 0x7F334490) and the memory card's file times. From 0, every session began at midnight. Only the guest's view moves:
// events, retraces and the decrementer go by tbNow(). A scripted run still starts at 0, so that two runs are alike;
// R2_CLOCK=HH:MM sets a time of day, R2_CLOCK=local the clock.
void timeBaseInit() {
    const char* env = getenv("R2_CLOCK");
    int hh = 0, mm = 0;
    s64 secs = 0;
    if (env && sscanf(env, "%d:%d", &hh, &mm) == 2 && hh >= 0 && hh < 24 && mm >= 0 && mm < 60) {
        secs = hh * 3600 + mm * 60;
    } else {
        const bool scripted = getenv("R2_INPUT") || envFlag("R2_DETERMINISTIC") || envFlag("R2_HEADLESS") || envFlag("R2_BACKGROUND");
        if (scripted && !(env && !strcmp(env, "local"))) return;
        const time_t now = time(nullptr);
        tm lt{};
#ifdef _WIN32
        localtime_s(&lt, &now);
#else
        localtime_r(&now, &lt);
#endif
        using namespace std::chrono;
        const auto day = sys_days{year{lt.tm_year + 1900} / (lt.tm_mon + 1) / lt.tm_mday} - sys_days{year{2000} / 1 / 1};
        secs = std::max<s64>(0, s64(day.count()) * 86400 + lt.tm_hour * 3600 + lt.tm_min * 60 + lt.tm_sec);
    }
    s_tbOffset = u64(secs) * kTbClock - tbNow();
    logf("clock", "the game's clock starts %lld days after 2000-01-01, at %02lld:%02lld", (long long)(secs / 86400),
         (long long)(secs / 3600 % 24), (long long)(secs / 60 % 60));
}

extern volatile u32 g_irqLine;
void mtmsr(Ctx& c, u32 v, u32 pc) {
    c.msr = v;
    if ((v & 0x8000) && (g_irqPending || g_irqLine)) safepoint(c, pc);
}

// RL-NX: R2_DCBZ=<phys>,<len>: a dcbz whose 32-byte block overlaps that range is logged with the guest call
// chain. The 12-slot matrix pool (00D982A0+780) is cleared at frame 226 by dcbz, which memsets the host bytes
// directly and never reaches watchStore, so R2_WATCH cannot see the clear or anything that follows it.
void dcbz(Ctx& c, u32 a) {
    a &= ~31u;
    if (isIo(a)) return;
    if (s_dcbzHi && a + 32u > s_dcbzLo && a < s_dcbzHi) {
        static int n = 0;
        if (n++ < 12) {
            logf("gfx", "dcbz %08X (%08X..%08X) in %s (lr %08X)", a, s_dcbzLo, s_dcbzHi,
                 describeAddr(c.curFn).c_str(), c.lr);
            if (const int bt = getenv("R2_DCBZ_BT") ? atoi(getenv("R2_DCBZ_BT")) : 0; bt > 0)
                logf("gfx", "  r1 %08X %s", c.r[1], guestBacktrace().c_str());
        }
    }
    memset(hpw(a), 0, 32);
}
void dcbzl(Ctx&, u32 a) {
    a &= ~31u;
    memset(hp(kLockedCache + (a & (kLockedCacheSize - 1))), 0, 32);  // RL-NX: hp covers the Switch locked cache
}
void dcbi(Ctx&, u32) {}
void icbi(Ctx&, u32) {}

// System call (PPCSync): nothing to do. Draining a partly filled gather buffer here was tried
// for the post-menu stall and did not help; the SDK pads with NOPs (GXFlush) before syncing.
void sc(Ctx&, u32) {}

void trap(Ctx& c, u32 pc) { logf("cpu", "trap at %08X (lr=%08X)", pc, c.lr); }

void illegal(Ctx& c, u32 pc, u32 word) {
    fatal("illegal instruction %08X at %08X (fn %s)", word, pc, describeAddr(c.curFn).c_str());
}

void rfi(Ctx& c, u32 pc) {
    fatal("rfi at %08X outside the HLE'd context switch (srr0=%08X)", pc, c.srr0);
}

void lswi(Ctx& c, u32 rd, u32 ea, u32 n) {
    u32 r = rd - 1, sh = 0;
    for (u32 i = 0; i < n; i++) {
        if (sh == 0) {
            r = (r + 1) & 31;
            c.r[r] = 0;
            sh = 32;
        }
        sh -= 8;
        c.r[r] |= rd8(ea + i) << sh;
    }
}
void stswi(Ctx& c, u32 rs, u32 ea, u32 n) {
    u32 r = rs - 1, sh = 0;
    for (u32 i = 0; i < n; i++) {
        if (sh == 0) {
            r = (r + 1) & 31;
            sh = 32;
        }
        sh -= 8;
        wr8(ea + i, (c.r[r] >> sh) & 0xFF);
    }
}

// ---------------------------------------------------------------------------------------
// Floating point
// ---------------------------------------------------------------------------------------
double fres(double v) { return double(float(1.0 / v)); }
double frsqrte(double v) { return 1.0 / std::sqrt(v); }

u32 fctiw(Ctx& c, double v, bool truncate) {
    if (v != v) return 0x80000000u;
    double r;
    if (truncate) r = std::trunc(v);
    else {
        switch (c.fpscr & 3) {
        case 0: r = std::nearbyint(v); break;  // host default: round to nearest even
        case 1: r = std::trunc(v); break;
        case 2: r = std::ceil(v); break;
        default: r = std::floor(v); break;
        }
    }
    if (r >= 2147483648.0) return 0x7FFFFFFFu;
    if (r < -2147483648.0) return 0x80000000u;
    return u32(s32(r));
}

using psq::quantize;  // RL-NX (Stage 12): the conversions live in psq_quant.h (switch/tools/psq_quant_test.cpp)
const psq::QuantScales g_psqScales;  // Red Three: ctx.h reads it too (psqLdQi, psqStQi)

void psqLoadQ(Ctx& c, u32 fd, u32 a, bool w, u32 gqr) {
    rl_pm.psqLdQ++;  // RL-NX: PERF LOG - quantized loads leave the inline float path
    const u32 type = (gqr >> 16) & 7;
    double p0, p1 = 1.0;
    const float scale = g_psqScales.load[(gqr >> 24) & 0x3F];
    switch (type) {
    case 4:
        p0 = float(rd8(a)) * scale;
        if (!w) p1 = float(rd8(a + 1)) * scale;
        break;
    case 5:
        p0 = float(rd16(a)) * scale;
        if (!w) p1 = float(rd16(a + 2)) * scale;
        break;
    case 6:
        p0 = float(s8(rd8(a))) * scale;
        if (!w) p1 = float(s8(rd8(a + 1))) * scale;
        break;
    case 7:
        p0 = float(s16(rd16(a))) * scale;
        if (!w) p1 = float(s16(rd16(a + 2))) * scale;
        break;
    default:
        p0 = s2d(rd32(a));
        if (!w) p1 = s2d(rd32(a + 4));
        break;
    }
    c.f[fd] = p0;
    c.ps1[fd] = p1;
}

void psqStoreQ(Ctx& c, u32 fs, u32 a, bool w, u32 gqr) {
    rl_pm.psqStQ++;  // RL-NX: PERF LOG - quantized stores leave the inline float path
    const u32 type = gqr & 7;
    const float scale = g_psqScales.store[(gqr >> 8) & 0x3F];
    const double p0 = c.f[fs], p1 = c.ps1[fs];
    switch (type) {
    case 4:
        wr8(a, quantize<u8>(p0, scale));
        if (!w) wr8(a + 1, quantize<u8>(p1, scale));
        break;
    case 5:
        wr16(a, quantize<u16>(p0, scale));
        if (!w) wr16(a + 2, quantize<u16>(p1, scale));
        break;
    case 6:
        wr8(a, u8(quantize<s8>(p0, scale)));
        if (!w) wr8(a + 1, u8(quantize<s8>(p1, scale)));
        break;
    case 7:
        wr16(a, u16(quantize<s16>(p0, scale)));
        if (!w) wr16(a + 2, u16(quantize<s16>(p1, scale)));
        break;
    default:
        wr32(a, d2s(p0));
        if (!w) wr32(a + 4, d2s(p1));
        break;
    }
}

// RL-NX (9.55, locals v2): the quantized paths for psqLd/psqSt (ctx.h), whose FPRs are function locals. They go
// through the existing code with FPR 0 as the carrier and put FPR 0 back, so the two paths cannot drift apart.
// Cold: the PERF LOG counts these (psq_ld_q / psq_st_q) at a few hundred a frame.
// RL-NX (9.57): the direct path. The movie decoder behind the intro and the level-select screen (f_80057970) moves
// its pixels through quantized psq_st into the locked cache, and each one went psqStoreQv -> psqStoreQ -> wrSlow
// once per element (00:56 menu profile: ~15 ms of a 67 ms frame in those three plus psqLoadQ/Qv). For an access
// that lies inside one arena view, the locked cache or one VM page, the host pointer is found once and the pair is
// converted and stored right there, with the same conversions as psqLoadQ/psqStoreQ (quantize, g_psqScales, s2d/d2s);
// anything else (IO, a page split, a watched address) takes the old path below.
namespace {
inline u8* psqHostPtr(u32 a, u32 n, bool write) {
#if defined(__SWITCH__)
    if (inArenaN(a, n)) return arenaPtr(a);
    if (a - kLockedCacheBase < kLockedCacheLen && (a & (kLockedCacheLen - 1)) + n <= kLockedCacheLen)
        return lockedCachePtr() + (a & (kLockedCacheLen - 1));
#endif
    if (isVm(a) && !crossesPage(a, n)) return write ? vmw(a) : vmr(a);
    return nullptr;
}
// RL-NX (Stage 12): one direct path per quantized type (psq_quant.h), chosen by one switch on the GQR type: the size, the
// host pointer and the conversion no longer branch on the type again for each element.
template <u32 T>
bool psqLdDirect(u32 a, bool w, u32 gqr, double out[2]) {
    constexpr u32 one = psq::size<T>();
    const u8* p = psqHostPtr(a, w ? one : 2 * one, false);
    if (!p) return false;
    rl_pm.psqLdQ++;
    const float scale = g_psqScales.load[(gqr >> 24) & 0x3F];
    out[0] = psq::load<T>(p, scale);
    out[1] = w ? 1.0 : psq::load<T>(p + one, scale);
    return true;
}
// RL-NX (Stage 12): the gather pipe is tested first: the vertex routines (f_8003FA74 ...) store their quantized pairs
// there, and the arena, the locked cache and the VM region (psqHostPtr) never contain 0xCC008000, so the order does not
// change which path an address takes.
template <u32 T>
bool psqStDirect(u32 a, bool w, u32 gqr, double p0, double p1) {
    constexpr u32 one = psq::size<T>();
    const u32 n = w ? one : 2 * one;
    // RL-NX (Stage 4): a quantized pair into the gather pipe (the explosions' particle vertices, ~180,000 a frame at
    // 13:28) is converted straight into the gather buffer, as the elements' wr8/wr16 would put them
    u8* const gp = g_gpCur;
    const bool pipe = (a & 0xFFFFFFF8u) == 0xCC008000u && gp < g_gpLimitP;
    u8* p = pipe ? gp : RT_WATCH_HIT(a, n) ? nullptr : psqHostPtr(a, n, true);
    if (!p) return false;
    rl_pm.psqStQ++;
    const float scale = g_psqScales.store[(gqr >> 8) & 0x3F];
    psq::store<T>(p, p0, scale);
    if (!w) psq::store<T>(p + one, p1, scale);
    if (pipe) {  // RL-NX (Stage 4): n <= 4 from below 32: inside the 64-byte buffer
        g_gpCur = gp + n;
        if (gp + n >= g_gpLimitP) gxGatherBurst();
    }
    return true;
}
}  // namespace

// psqLd/psqSt (ctx.h) call these for the quantized types only (4-7); any other type takes the generic path below.
void psqLoadQv(Ctx& c, u32 a, bool w, u32 gqr, double out[2]) {
    bool done = false;  // RL-NX (9.57, Stage 12): the direct path (see above)
    switch ((gqr >> 16) & 7) {
    case 4: done = psqLdDirect<4>(a, w, gqr, out); break;
    case 5: done = psqLdDirect<5>(a, w, gqr, out); break;
    case 6: done = psqLdDirect<6>(a, w, gqr, out); break;
    case 7: done = psqLdDirect<7>(a, w, gqr, out); break;
    default: break;
    }
    if (done) return;
    const double s0 = c.f[0], s1 = c.ps1[0];
    psqLoadQ(c, 0, a, w, gqr);
    out[0] = c.f[0];
    out[1] = c.ps1[0];
    c.f[0] = s0;
    c.ps1[0] = s1;
}
void psqStoreQv(Ctx& c, u32 a, bool w, u32 gqr, double p0, double p1) {
    bool done = false;  // RL-NX (9.57, Stage 12): the direct path (see psqLoadQv)
    switch (gqr & 7) {
    case 4: done = psqStDirect<4>(a, w, gqr, p0, p1); break;
    case 5: done = psqStDirect<5>(a, w, gqr, p0, p1); break;
    case 6: done = psqStDirect<6>(a, w, gqr, p0, p1); break;
    case 7: done = psqStDirect<7>(a, w, gqr, p0, p1); break;
    default: break;
    }
    if (done) return;
    const double s0 = c.f[0], s1 = c.ps1[0];
    c.f[0] = p0;
    c.ps1[0] = p1;
    psqStoreQ(c, 0, a, w, gqr);
    c.f[0] = s0;
    c.ps1[0] = s1;
}

}  // namespace rt

// --- save states ----------------------------------------------------------------------------
#include "savestate.h"
namespace rt {
void vmSaveState(state::Writer& w);
void vmLoadState(state::Reader& r);

void cpuSaveState(state::Writer& w) {
    w.section("CPU ");
    w.pod(s_spr);
    w.pod(s_tbOffset);
    vmSaveState(w);
}

void cpuLoadState(state::Reader& r) {
    r.section("CPU ");
    r.pod(s_spr);
    r.pod(s_tbOffset);
    // the guest's time base goes on from where it was saved (host time moved on by tbDelta)
    s_tbOffset = u64(s64(s_tbOffset) - r.tbDelta);
    vmLoadState(r);
}
}  // namespace rt
