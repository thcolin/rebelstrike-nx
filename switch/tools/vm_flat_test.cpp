// Red Three: checks the flat VM (RL_NX_VM_FLAT, src/runtime/ctx.h kVmFlat) against the paged one. A random sequence of guest
// loads, stores, tlbie, page table flushes, ageing passes, disc reads into virtual memory, page stores and frees, and MEM1
// taken from the pager and given back runs through the runtime's own vm.cpp and memory_switch.cpp and the game's own
// recompiled pager (gen/). Every byte read must be the last one written, and both builds must print the same digest. Bytes the
// game never wrote (new or freed pages) are not compared: a paged frame holds whatever its last page left there.
//   for F in "" -DRL_NX_VM_FLAT; do c++ -std=c++20 -O1 -w -fwrapv -fno-strict-aliasing -D__SWITCH__ -DR2_GAME_GLRE64=1 $F \
//     -Isrc/runtime -Isrc/common -Ibuild-switch/gen switch/tools/vm_flat_test.cpp src/runtime/vm.cpp src/runtime/memory_switch.cpp \
//     $(grep -l -E '^void f_(800069E0|7F201280)\(' build-switch/gen/code_*.cpp) -Wl,-dead_strip -o /tmp/vm_flat_test && /tmp/vm_flat_test; done
// macOS on Apple silicon: Linux traps the counter perfmon.h reads around a page fault. An argument is another seed.
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "funcs.h"
#include "game.h"
#include "perfmon.h"
#include "runtime.h"

using namespace rt;

RlPmCounters rl_pm;
extern "C" void rl_nx_prof_anchor(void) {}

namespace {
Ctx s_c;
u8 s_aram[16 << 20], s_file[1 << 20];
std::vector<u8> s_val(kVmLen), s_def(kVmLen);
u64 s_rng = 0x9E3779B97F4A7C15ull, s_digest = 0xCBF29CE484222325ull, s_checked = 0, s_pagerRuns = 0, s_discReads = 0;

u32 rnd(u32 n) {
    s_rng ^= s_rng << 13, s_rng ^= s_rng >> 7, s_rng ^= s_rng << 17;
    return u32((s_rng >> 20) % n);
}
[[noreturn]] void die(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::printf("FAIL: ");
    std::vprintf(fmt, ap);
    std::printf("\n");
    std::exit(1);
}

constexpr u32 kR13 = 0x800A88A0u, kStack = 0x80300000u;
u32 call(GuestFn fn, u32 r3 = 0, u32 r4 = 0, u32 r5 = 0) {
    s_c.r[1] = kStack, s_c.r[13] = kR13, s_c.r[3] = r3, s_c.r[4] = r4, s_c.r[5] = r5;
    fn(s_c);
    return s_c.r[3];
}

// the access forms of the generated code: at a listed VM site, a locked-cache site, any other
u64 load(u32 a, u32 n, u32 form) {
    u8* const M = memBase();
    if (n == 8) return form == 0 ? rd64V(M, a) : form == 1 ? rd64L(M, a) : form == 2 ? rd64(M, a) : rd64(a);
    if (n == 4) return form == 0 ? rd32V(M, a) : form == 1 ? rd32L(M, a) : form == 2 ? rd32(M, a) : rd32(a);
    if (n == 2) return form == 0 ? rd16V(M, a) : form == 1 ? rd16L(M, a) : form == 2 ? rd16(M, a) : rd16(a);
    return form == 0 ? rd8V(M, a) : form == 1 ? rd8L(M, a) : form == 2 ? rd8(M, a) : rd8(a);
}
void store(u32 a, u64 v, u32 n, u32 form) {
    u8* const M = memBase();
    if (n == 8) form == 0 ? wr64V(M, a, v) : form == 1 ? wr64L(M, a, v) : form == 2 ? wr64(M, a, v) : wr64(a, v);
    else if (n == 4) form == 0 ? wr32V(M, a, u32(v)) : form == 1 ? wr32L(M, a, u32(v)) : form == 2 ? wr32(M, a, u32(v)) : wr32(a, u32(v));
    else if (n == 2) form == 0 ? wr16V(M, a, u32(v)) : form == 1 ? wr16L(M, a, u32(v)) : form == 2 ? wr16(M, a, u32(v)) : wr16(a, u32(v));
    else form == 0 ? wr8V(M, a, u32(v)) : form == 1 ? wr8L(M, a, u32(v)) : form == 2 ? wr8(M, a, u32(v)) : wr8(a, u32(v));
}
void checkedLoad(u32 a, u32 n, u32 form) {
    const u64 v = load(a, n, form);
    for (u32 i = 0; i < n; i++) {
        const u32 o = a + i - kVmStart;
        if (!s_def[o]) continue;
        const u8 b = u8(v >> (8 * (n - 1 - i)));
        if (b != s_val[o]) die("%u-byte load at %08X, form %u: byte %u is %02X, last written %02X", n, a, form, i, b, s_val[o]);
        s_digest = (s_digest ^ b) * 0x100000001B3ull;
        s_checked++;
    }
}
void checkedStore(u32 a, u64 v, u32 n, u32 form) {
    store(a, v, n, form);
    for (u32 i = 0; i < n; i++) s_val[a + i - kVmStart] = u8(v >> (8 * (n - 1 - i))), s_def[a + i - kVmStart] = 1;
}

// What VMInit (0x80007EA8-0x800081F4) sets up, with fewer pages: the ARAM slots, the page table, one pool of frames.
constexpr u32 kPages = 700, kSlots = 800;
constexpr u32 kSlotTab = 0x80200000u, kSlotMap = 0x80204000u, kAges = 0x80208000u, kPageTab = 0x80100000u;
constexpr u32 kPool0 = 0x80400000u, kPool1 = 0x80600000u, kPool1Len = 60u << 12;
void init() {
    if (!memInit()) die("memInit");
    wr32(kR13 - 0x6CB4, 0x00500000u);  // the VM's part of ARAM
    wr32(kR13 - 0x6CB0, kSlots << 12);
    wr32(kR13 - 0x6CA4, kSlotTab);
    for (u32 i = 0; i < kSlots; i++) {
        wr16(kSlotTab + i * 12, i + 1 < kSlots ? i + 1 : 0xFFFF);
        wr16(kSlotTab + i * 12 + 2, i ? i - 1 : 0xFFFF);
    }
    for (u32 o : {0x6C9Eu, 0x6C9Cu, 0x6C9Au}) wr16(kR13 - o, 0xFFFF);
    wr16(kR13 - 0x6C94, kSlots);
    wr32(kR13 - 0x6C90, kSlotMap);
    wr32(kR13 - 0x6C80, kAges);
    for (u32 i = 0; i < kVmLen >> 12; i++) wr16(kSlotMap + i * 2, 0xFFFF), wr8(kAges + i, 0xFF);
    wr32(kR13 - 0x6CB8, kPageTab);
    wr32(game::kGame.pagerPtr, 0x80006F90u);
    mtsr(s_c, 7, 0);
    vmSetSdr1(kPageTab & 0x3FFFFFFFu);
    if (!call(f_80007754, kPool0, 270 << 12) || !call(f_80007754, kPool1, kPool1Len)) die("no pool added");
}

u32 randomPage() {  // a third of the pages take most of the accesses, some at the end of the region
    const u32 p = rnd(4) ? rnd(kPages / 3) : rnd(kPages);
    return p < kPages - 100 ? p : (kVmLen >> 12) - kPages + p;
}
u32 randomAddr(u32 n) {
    const u32 a = kVmStart + (randomPage() << 12) + (rnd(20) ? rnd(0x1000) : 0x1000 - rnd(8));
    return a > kVmStart + kVmLen - n ? kVmStart + kVmLen - n : a;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc > 1) s_rng ^= strtoull(argv[1], nullptr, 0) * 0xD1B54A32D192ED03ull;
    init();
    bool pool1 = true;
    for (u32 s = 0; s < 6000000; s++) {
        const u32 op = rnd(100000), n = 1u << rnd(4), form = rnd(4), a = randomAddr(n), b = rnd(0x3000) + 1;
        const u64 v = (u64(rnd(1u << 31)) << 33) ^ (u64(rnd(1u << 31)) << 11) ^ rnd(1u << 31);
        const u32 len = b > kVmStart + kVmLen - a ? kVmStart + kVmLen - a : b;
        if (op < 58000) checkedLoad(a, n, form);
        else if (op < 98000) checkedStore(a, n == 8 ? v : v & ((1ull << (8 * n)) - 1), n, form);
        else if (op < 98900) tlbie(s_c, a);
        else if (op < 99300) call(f_800065CC);
        else if (op < 99500) {  // the game's disc read into virtual memory: 0x7F201280 locks page after page
            constexpr u32 kFile = 0x80310000u, kState = 0x7F811E04u;
            wr32(kFile + 0x3C, kFile), wr32(kFile + 0x40, u32(v) & 0x7FFFCu);
            checkedStore(kState + 0xD84, kFile + 0x100, 4, 0);  // what it waits on
            checkedStore(kState + 0xD8C, 0, 4, 0);              // the read's result: no error
            const u32 to = a & ~31u, bytes = (len + 31) & ~31u;  // (the drive's alignment)
            if (call(f_7F201280, to, bytes, kFile) != bytes) die("disc read of %X bytes at %08X came back short", bytes, to);
            for (u32 i = 0; i < bytes; i++) s_val[to + i - kVmStart] = s_file[(u32(v) & 0x7FFFCu) + i], s_def[to + i - kVmStart] = 1;
        } else if (op < 99700) call(f_800085E0, a, len);
        else if (op < 99800) {
            call(f_80008628, a, len);
            const u32 lo = (a + 0xFFF) & ~0xFFFu, hi = (a + len) & ~0xFFFu;
            if (lo < hi) memset(&s_def[lo - kVmStart], 0, hi - lo);
        } else if (op < 99900) call(f_800084A4, a, len, u32(v) & 0x80);
        else if (op < 99950) mtsr(s_c, 7, 0);
        else if (pool1) {
            if (call(f_800078E8, kPool1)) {
                pool1 = false;
                for (u32 i = 0; i < kPool1Len; i += 4) wr32(kPool1 + i, 0xDEADBEEFu);  // the game's again
            }
        } else pool1 = call(f_80007754, kPool1, kPool1Len) != 0;
    }
    std::printf("%s: %llu bytes checked, digest %016llX; %llu fills, %llu faults, %llu tlbie, %llu disc reads\n",
                kVmFlat ? "flat " : "paged", (unsigned long long)s_checked, (unsigned long long)s_digest,
                (unsigned long long)rl_pm.vmFill, (unsigned long long)s_pagerRuns, (unsigned long long)rl_pm.vmTlbie,
                (unsigned long long)s_discReads);
    if (kVmFlat ? s_pagerRuns != 0 : s_pagerRuns < 10000) die("the pager ran %llu times", (unsigned long long)s_pagerRuns);
    return 0;
}

// --- what the runtime, the SDK and the hardware do around the pager ---------------------------------------------------------
namespace rt {
volatile u32 g_irqPending = 0;
bool g_trace = false, g_watch = false, g_oracleIo = false, g_oracleTaint = false, g_icount = false;
u64 g_guestInsns = 0;
u8 *g_gpCur = nullptr, *g_gpLimit = nullptr, *g_gpLimitP = nullptr;
Ctx& curCtx() { return s_c; }
void logf(const char*, const char*, ...) {}
void fatal(const char* fmt, ...) {
    char m[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(m, sizeof m, fmt, ap);
    die("fatal: %s", m);
}
bool envFlag(const char*) { return false; }
std::string describeAddr(u32) { return {}; }
std::string guestBacktrace() { return {}; }
u64 tbNow() { return 0; }
void traceEnter(Ctx&, u32) {}
void safepoint(Ctx&, u32) {}
void watchStore(u32, u32, int) {}
void gxGatherBurst() {}
u32 mfspr(Ctx& c, u32 spr) { return spr == 18 ? c.dsisr : c.dar; }
void deliverException(Ctx&, u32, u32) { die("exception before the pager is there"); }
void dispatch(Ctx& c, u32 addr) {
    if (addr != 0x80006F90u) die("call to %08X", addr);
    s_pagerRuns++;
    f_80006F90(c);
}
u32 ioRead(u32, int) { return 0; }
void ioWrite(u32, u32, int) {}

void f_80022F20(Ctx& c) { c.r[3] = 1; }  // OSDisableInterrupts
void f_80022F48(Ctx&) {}                 // OSRestoreInterrupts
void f_8001FFE8(Ctx&) {}                 // PPCSync
void f_800218C4(Ctx&) {}                 // DCInvalidateRange, DCFlushRange, ICInvalidateRange
void f_800218F0(Ctx&) {}
void f_800219D4(Ctx&) {}
void f_800238CC(Ctx&) {}                 // OSReceiveMessage: the disc read is done
void f_80022874(Ctx& c) { die("OSReport %08X", c.r[3]); }  // (only its fatal messages are reached here)
void f_800228F4(Ctx& c) { die("OSPanic, line %u", c.r[4]); }
void f_8001FFF0(Ctx&) { die("PPCHalt"); }
void f_80022500(Ctx&) { die("a fault outside virtual memory"); }  // OSDumpContext
void f_7F3EF994(Ctx&) { die("waits for a locked page"); }
void f_8002FFB4(Ctx& c) { c.r[3] = 0; }  // ARGetDMAStatus
void f_8002FFF0(Ctx& c) {                // ARStartDMA(1: from ARAM, MEM1, ARAM, bytes)
    u8* m = physPtr(c.r[4], c.r[6]);
    if (!m || c.r[5] + c.r[6] > sizeof s_aram) die("ARAM DMA %08X %08X", c.r[4], c.r[5]);
    c.r[3] ? memcpy(m, s_aram + c.r[5], c.r[6]) : memcpy(s_aram + c.r[5], m, c.r[6]);
}
void f_80027A14(Ctx& c) {  // DVDReadAsyncPrio(file, address, bytes, offset): as hw.cpp's onDi
    if (!s_file[0]) for (u32 i = 0; i < sizeof s_file; i++) s_file[i] = u8((i * 2654435761u) >> 23) | (i == 0);
    u8* dst = physPtr(c.r[4], c.r[5]);
    if (!dst) die("disc read to %08X", c.r[4]);
    memcpy(dst, s_file + c.r[6], c.r[5]);
    s_discReads++;
    c.r[3] = 1;
}
}  // namespace rt
