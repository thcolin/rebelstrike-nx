// RL-NX: the host side of the runtime on the Switch.
//
// src/runtime/main.cpp holds the guest's boot, its disc, its logging and its frame hook, and the
// desktop-only files around it (settings, mods, save states, achievements, gyro, input, audio) hold
// the rest of what the guest core and Aurora call. This file is the Switch side of that surface:
// the boot path is real (disc, log, frame hook), and the parts whose Switch version is a later step
// are here as small, honest placeholders rather than silence at link time. Each placeholder names
// what replaces it.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <mutex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

#include <switch.h>

#include "../common/disc_image.h"
#include "disc_async.h"  // rt::DiscRequests
#include "achievements.h"  // rt::ra::*
#include "gfx/gx_bridge.h"  // rt::gfx::vblank
#include "gyro.h"          // rt::gyro::setFlight

// RL-NX: the profiler's on-demand report (switch/src/prof_switch.cpp), for the stall watchdog below.
extern "C" void rlProfDumpNow(const char* why);
// RL-NX: the menu's PERF page keeps the profiler's switch in settings.ini; applied once here.
extern "C" void rlProfSetEnabled(int on);
// RL-NX: perf_switch.cpp - a perf.cfg switch, and the core and priority of a background thread (the disc read-ahead).
extern "C" int melee_nx_opt(const char* key, int fallback);
extern "C" void melee_nx_perf_background_thread(const char* name);
#include "hotkeys.h"       // rt::hotkeys::tick
#include "hw/musyx_dsp.h"  // rt::audio::*
#include "log_switch.h"    // melee_nx_log_write_critical (fatal)
#include "mods.h"          // rt::mods::userDir
#include "perfmon.h"       // rl_pm, RlPmScope (discRead)
#include "runtime.h"
#include "savestate.h"     // rt::state::g_pending, service, scriptTick
#include "settings.h"      // rt::settings::Settings
#include "game.h"  // RL_NX_SD_ROOT

namespace rt {

// --- logging and termination ---------------------------------------------------------------
// logf, describeAddr and peekGuest32 live in runtime_switch.cpp (they need Clang for ctx.h).

extern bool g_oracleIo;              // RL-NX (9.55): oracle.cpp / ctx.h (this file is built without ctx.h)
[[noreturn]] void oracleAbandon();
void logf(const char* tag, const char* fmt, ...);
void fatal(const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    // RL-NX (9.55): a fatal inside an oracle probe pass (code from an unmapped VM page, which the probe may not
    // page in) ends that probe as skipped, not the game: the pass ran on a scratch copy.
    if (g_oracleIo) {
        logf("oracle", "fatal inside a probe pass, probe skipped: %s", buf);
        oracleAbandon();
    }
    char line[2100];
    const int n = snprintf(line, sizeof line, "[fatal] %s\n", buf);
    if (n > 0) melee_nx_log_write_critical(line, size_t(n < int(sizeof line) ? n : sizeof line - 1));
    consoleInit(NULL);  // the screen may already be the log's; a fatal message is worth a re-init
    printf("fatal: %s\n\npress + to exit\n", buf);
    PadState pad = {};
    padInitializeDefault(&pad);
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;
    }
    melee_nx_log_flush();
    consoleExit(NULL);
    quit(1);
}

void quit(int code) {
    melee_nx_log_flush();
    fflush(nullptr);
    svcExitProcess();
    __builtin_unreachable();
}

bool envFlag(const char* name) {
    const char* v = getenv(name);
    return v && *v && strcmp(v, "0") != 0;
}

// --- the disc ------------------------------------------------------------------------------
// The player's own image, opened with Red Two's reader (src/common/disc_image.cpp: ISO, GCM, and
// the compressed RVZ/WIA forms).
//
// RL-NX: on the SD card each read is one fsFileRead IPC: in flight, 2.9 ms of fsFileRead per frame on hardware
// when the game thread did them all (1.7 ms a frame, 22 ms frames while loading, profile prof2, 2026-12-03).
// A read that continues an earlier one (a recent read ended where this one starts: a stream) goes through a
// cache of 64 KiB blocks (4 MiB), and a worker thread loads the next blocks before the game asks for them.
// Any other read goes straight to the image. perf.cfg `disc_cache 0` turns the cache off.
//
// The DVD reads themselves (hw.cpp diStart) go to the same worker, which reads them into its own buffer
// while the guest runs (disc_async.h). onDi copies the bytes into guest memory when the command's emulated
// latency ends, or, if the worker has not finished, when it does: the interrupt comes at the later of the
// two. perf.cfg `disc_async 0` reads them on the game thread at onDi, as before.
namespace {
std::unique_ptr<disc::Image> s_image;

constexpr u32 kBlock = 64 * 1024;
constexpr int kSlots = 64;   // 4 MiB
constexpr int kAhead = 2;    // blocks loaded ahead of a stream's last read
constexpr int kStreams = 8;  // recent read ends remembered (streams read in turns: music, speech, textures)
enum : u8 { kEmpty, kLoading, kReady };
struct Slot {
    u64 block = ~0ull;
    u64 used = 0;
    u8 state = kEmpty;
    u8* data = nullptr;
};
Slot s_slots[kSlots];
std::mutex s_cacheMx;               // the slots, the request queue, the stream ends
std::condition_variable s_cacheCv;  // a request for the worker; a block finished loading
std::mutex s_ioMx;                  // disc::Image::read: the RVZ reader keeps state, so one reader at a time
u64 s_want[kAhead * kStreams];      // blocks for the worker, which takes the last one first
int s_wantN = 0;
u64 s_ends[kStreams];
int s_endNext = 0;
u64 s_clock = 0;
bool s_cacheOn = false, s_workerUp = false, s_workerStop = false;
bool s_asyncOn = false;  // DVD reads go to the worker (discReadBegin)
DiscRequests s_di;       // under s_cacheMx
u64 s_diPostTick = 0;    // when the latest DVD read was posted (system ticks, for the wait log)
u64 s_diWaitLogged = 0;  // the whole seconds of its wait already logged
Thread s_worker;

bool imageRead(u64 off, void* dst, u32 len) {
    std::lock_guard<std::mutex> io(s_ioMx);
    return s_image->read(off, dst, len);
}

// Under s_cacheMx.
int findSlot(u64 block) {
    for (int i = 0; i < kSlots; i++)
        if (s_slots[i].state != kEmpty && s_slots[i].block == block) return i;
    return -1;
}
int victim() {  // an empty slot, else the least recently used loaded one (never one being loaded)
    int best = -1;
    for (int i = 0; i < kSlots; i++) {
        if (s_slots[i].state == kEmpty) return i;
        if (s_slots[i].state == kReady && (best < 0 || s_slots[i].used < s_slots[best].used)) best = i;
    }
    return best;
}
void claim(int i, u64 block) {  // under s_cacheMx: the slot is now `block`, loading
    s_slots[i].block = block;
    s_slots[i].used = ++s_clock;
    s_slots[i].state = kLoading;
}

// Fills a slot claimed for `block`, without s_cacheMx: nobody else reads or evicts a loading slot.
void loadSlot(int i, u64 block) {
    const u64 start = block * kBlock;
    const u32 bytes = u32(std::min<u64>(kBlock, s_image->size() - start));  // (the last block is short)
    const bool ok = imageRead(start, s_slots[i].data, bytes);
    std::lock_guard<std::mutex> lk(s_cacheMx);
    s_slots[i].state = ok ? kReady : kEmpty;
    s_cacheCv.notify_all();
}

bool readAny(u64 off, u8* dst, u32 len);

void workerMain(void*) {
    melee_nx_perf_background_thread("disc read-ahead");  // perf_switch.cpp: the lowest core, never the game thread's
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2A);        // it mostly waits on the SD card, and the game may be waiting on it
    for (;;) {
        u64 block = 0, off = 0;
        u32 len = 0, seq = 0;
        int slot = -1;
        {
            std::unique_lock<std::mutex> lk(s_cacheMx);
            while (!s_workerStop && !s_wantN && !s_di.pending())
                s_cacheCv.wait_for(lk, std::chrono::milliseconds(100));  // (exit: 100 ms slices)
            if (s_workerStop) return;
            if (s_di.pending()) {  // a DVD read first: the guest's interrupt may be waiting for it, a block ahead is not
                seq = s_di.take(off, len);
            } else {
                block = s_want[--s_wantN];
                if (findSlot(block) >= 0 || (slot = victim()) < 0) continue;
                claim(slot, block);
            }
        }
        if (seq) {
            // R2_DISC_STALL=<seconds>:<n>: the first DVD read after so many seconds takes n more, as when the SD card stalls
            static const char* stall = getenv("R2_DISC_STALL");
            static const u64 up = svcGetSystemTick();
            if (double at = 0, n = 0; stall && std::sscanf(stall, "%lf:%lf", &at, &n) == 2 && double(svcGetSystemTick() - up) > at * 19.2e6) {
                stall = nullptr;
                logf("disc", "R2_DISC_STALL: %.0f s", n);
                svcSleepThread(s64(n * 1e9));
            }
            const bool ok = readAny(off, s_di.bufferFor(len), len);  // (the buffer is this thread's until finish)
            // Under s_cacheMx: a newer read's post comes before its own EV_DI, so this never moves that one earlier.
            std::lock_guard<std::mutex> lk(s_cacheMx);
            if (s_di.finish(seq, ok)) schedule(EV_DI, tbNow());  // onDi found it missing: run it again now
            continue;
        }
        loadSlot(slot, block);
        rl_pm.discAhead++;  // (this thread is its only writer)
    }
}

// Under s_cacheMx: queues the blocks after `last` that are neither loaded nor queued.
void wantAfter(u64 last) {
    const u64 blocks = (s_image->size() + kBlock - 1) / kBlock;
    for (int k = kAhead; k >= 1; k--) {  // the nearest block is queued last: the worker takes it first
        const u64 b = last + u64(k);
        if (b >= blocks || findSlot(b) >= 0) continue;
        bool queued = false;
        for (int j = 0; j < s_wantN; j++) queued |= s_want[j] == b;
        if (queued) continue;
        if (s_wantN == kAhead * kStreams) {  // full: the oldest request goes
            std::memmove(s_want, s_want + 1, sizeof s_want - sizeof s_want[0]);
            s_wantN--;
        }
        s_want[s_wantN++] = b;
    }
    s_cacheCv.notify_all();
}

// Under s_cacheMx: whether a recent read ended at `off`; remembers where this one ends.
bool continuesStream(u64 off, u64 end) {
    for (u64& e : s_ends)
        if (e == off) {
            e = end;
            return true;
        }
    s_ends[s_endNext++ % kStreams] = end;
    return false;
}

// A read through the cache. False when a block could not be read: the caller then reads the image
// directly, which answers exactly as before the cache did (the fatal for a bad read included).
bool cachedRead(u64 off, u8* dst, u32 len) {
    std::unique_lock<std::mutex> lk(s_cacheMx);
    u64 block = off / kBlock;
    for (;;) {
        int i = findSlot(block);
        if (i >= 0 && s_slots[i].state == kLoading) {  // the worker is on it
            rl_pm.discWait++;
            // (a wait over a second says so: the one hang seen with the cache, 2026-12-02, left no trace)
            const auto loaded = [&] { return s_slots[i].block != block || s_slots[i].state != kLoading; };
            for (int sec = 1; !loaded(); sec++)
                if (s_cacheCv.wait_for(lk, std::chrono::seconds(1)) == std::cv_status::timeout && !loaded())
                    logf("disc", "waiting %d s for block %llu (slot %d, %d queued, worker up %d)", sec,
                         (unsigned long long)block, i, s_wantN, int(s_workerUp));
            i = findSlot(block);
        }
        if (i < 0) {  // not loaded: load it here, on the game thread
            rl_pm.discMiss++;
            if ((i = victim()) < 0) return false;
            claim(i, block);
            lk.unlock();
            loadSlot(i, block);
            lk.lock();
            if (s_slots[i].block != block || s_slots[i].state != kReady) return false;
        } else {
            rl_pm.discHit++;
        }
        const u32 within = u32(off - block * kBlock);
        const u32 take = std::min(len, kBlock - within);
        std::memcpy(dst, s_slots[i].data + within, take);  // (under the lock: the slot cannot be evicted meanwhile)
        s_slots[i].used = ++s_clock;
        off += take, dst += take, len -= take;
        if (!len) break;
        block++;
    }
    wantAfter(block);
    return true;
}

// Through the cache when the read continues a stream, else straight from the image. Any thread.
bool readAny(u64 off, u8* dst, u32 len) {
    if (s_cacheOn && len && len < 2 * kBlock && off + len <= s_image->size()) {  // (a large read is one IPC anyway)
        bool stream;
        {
            std::lock_guard<std::mutex> lk(s_cacheMx);
            stream = continuesStream(off, off + len);
        }
        if (stream && cachedRead(off, dst, len)) return true;
    }
    rl_pm.discDirect++;
    return imageRead(off, dst, len);
}

// Under s_cacheMx: the worker's DVD read in one line, for the wait log and the freeze capture.
std::string asyncLine() {
    char b[240];
    snprintf(b, sizeof b,
             "DVD read %u (%09llX len %X) posted %.1f ms ago; worker took %u, finished %u; guest waiting %d; "
             "%d blocks queued ahead; worker up %d",
             s_di.req, (unsigned long long)s_di.reqOff, s_di.reqLen, double(svcGetSystemTick() - s_diPostTick) / 19200.0,
             s_di.taken, s_di.done, int(s_di.req && s_di.late == s_di.req), s_wantN, int(s_workerUp));
    return b;
}
}  // namespace

bool discOpen(const std::string& path) {
    std::string err;
    s_image = disc::open(path, err);
    if (!s_image) {
        logf("disc", "%s", err.c_str());
        return false;
    }
    logf("disc", "%s image %s (%llu MiB)", s_image->kind(), path.c_str(), (unsigned long long)(s_image->size() >> 20));
    // RL-NX: the read-ahead cache (discOpen runs once, before the game)
    const bool wantCache = melee_nx_opt("disc_cache", 1), wantAsync = melee_nx_opt("disc_async", 1);
    if (!s_workerUp && (wantCache || wantAsync)) {
        static u8* const pool = wantCache ? static_cast<u8*>(std::malloc(size_t(kSlots) * kBlock)) : nullptr;
        for (int i = 0; pool && i < kSlots; i++) s_slots[i].data = pool + size_t(i) * kBlock;
        for (u64& e : s_ends) e = ~0ull;
        s_workerUp = (pool || !wantCache) &&
                     R_SUCCEEDED(threadCreate(&s_worker, workerMain, nullptr, nullptr, 0x8000, 0x2C, -2)) &&
                     R_SUCCEEDED(threadStart(&s_worker));
        s_cacheOn = s_workerUp && wantCache;
        s_asyncOn = s_workerUp && wantAsync;
        logf("disc", "read-ahead cache: %s; DVD reads: %s",
             s_cacheOn ? "4 MiB in 64 KiB blocks" : wantCache ? "could not start, direct reads" : "off",
             s_asyncOn ? "on the worker" : "on the game thread");
    }
    return s_image->size() > 0x440;
}

// RL-NX: timed and counted for the PERF LOG like main.cpp's discRead, which this replaces on the Switch
// (main.cpp is not built here: disc= in [pm] read 0.00 until this).
bool discRead(u64 off, void* dst, u32 len) {
    RlPmScope pmTimer(RLPM_DISC);
    rl_pm.discBytes += len;
    if (!s_image) return false;
    return readAny(off, static_cast<u8*>(dst), len);
}

// RL-NX: the DVD reads on the worker (disc_async.h), from hw.cpp diStart and onDi on the game thread.
bool discReadBegin(u64 off, u32 len, u32 seq) {
    if (!s_asyncOn) return false;
    rl_pm.discBytes += len;
    rl_pm.discAsync++;
    std::lock_guard<std::mutex> lk(s_cacheMx);
    s_di.post(off, len, seq);
    s_diPostTick = svcGetSystemTick();
    s_diWaitLogged = 0;
    s_cacheCv.notify_all();
    return true;
}

bool discReadTake(u32 seq, bool& ok, const u8*& data) {
    std::lock_guard<std::mutex> lk(s_cacheMx);
    if (s_di.result(seq, ok, data)) return true;
    rl_pm.discLate++;
    return false;
}

std::string discAsyncState() {
    if (!s_asyncOn) return {};
    std::lock_guard<std::mutex> lk(s_cacheMx);
    return "  " + asyncLine() + (s_di.outstanding() ? "\n" : " (finished)\n");
}

// Once a frame (viFrameHook): a DVD read the worker has not finished after a second says so, once a second.
// (The first try of the read-ahead cache froze a start around 10.8 s and left no trace, 2026-12-02.)
void discAsyncWatch() {
    if (!s_asyncOn) return;
    std::string line;
    u64 sec = 0;
    {
        std::lock_guard<std::mutex> lk(s_cacheMx);
        if (!s_di.outstanding()) return;
        sec = (svcGetSystemTick() - s_diPostTick) / 19200000;
        if (sec <= s_diWaitLogged) return;
        s_diWaitLogged = sec;
        line = asyncLine();
    }
    logf("disc", "waiting %llu s: %s", (unsigned long long)sec, line.c_str());
    if (sec < 8) return;
    // The game takes a drive that has not answered after ten seconds for a broken one, and asks for the console to be
    // turned off. An SD card can stall for longer (16 s, 28 December): the game stands still here until the bytes come. The
    // drive's interrupt then goes first, and its handler cancels the timeout.
    std::unique_lock<std::mutex> lk(s_cacheMx);
    while (s_di.outstanding() && !s_workerStop) s_cacheCv.wait_for(lk, std::chrono::milliseconds(20));
    const double waited = double(svcGetSystemTick() - s_diPostTick) / 19.2e6;
    lk.unlock();
    logf("disc", "the read came after %.1f s, the game goes on", waited);
}

// RL-NX: the relaunch teardown (relaunch_switch.cpp) ends the read-ahead worker.
void discShutdown() {
    if (!s_workerUp) return;
    {
        std::lock_guard<std::mutex> lk(s_cacheMx);
        s_workerStop = true;
        s_cacheCv.notify_all();
    }
    threadWaitForExit(&s_worker);
    threadClose(&s_worker);
    s_workerUp = s_cacheOn = false;
}

// --- the frame hook (main.cpp's viFrameHook) -----------------------------------------------
// Called by the VI when it finishes a frame. On the PC this polls input and hands the frame to
// Aurora; here it counts frames and says so every two seconds, which is the cheapest way to tell a
// guest that is running from one that is stuck (the perf line comes with the renderer, §E 5).
void viFrameHook() {
    static u32 s_frames = 0;
    static u64 s_last = 0;
    // RL-NX: the profiler switched on from the menu's PERF page stays on for the next start (settings.ini
    // profiler=1), so the state has to be applied once the settings are loaded.
    static const bool s_profApplied = []() {
        if (settings::get().profiler) rlProfSetEnabled(1);
        return true;
    }();
    (void)s_profApplied;
    gfx::vblank();  // the per-frame tick: input poll, window events (gx_bridge.cpp)
    hleFrame();     // Red Three: the game hooks' per-frame work (main.cpp viFrameHook)
    discAsyncWatch();  // RL-NX: a DVD read the worker has not finished after a second
    ++s_frames;
    meterFrame(s_frames);  // RL-NX: R2_STATE_HASH=<frame>[,...] - the differential harness's probe
    if (s_frames % 120 == 0) {
        const u64 now = svcGetSystemTick();
        const double fps = s_last ? 120.0 / (double(now - s_last) / 19200000.0) : 0.0;
        s_last = now;
        // The renderer's own counters: what the guest asked Aurora to draw this second. A guest that
        // boots but draws nothing looks identical to a working one in the frame line alone.
        const std::string st = gfx::stats();
        // Headroom: how much of each frame the guest's host thread spent waiting for its next event
        // (g_idleTb, 40.5 MHz ticks) rather than running. At a locked 60 fps this is the only signal
        // that says whether the port has room to spare or is right at the edge - fps cannot, because
        // the guest paces itself on the emulated retrace.
        static u64 s_lastIdle = 0;
        const u64 idle = g_idleTb;
        const double idleMs = double(idle - s_lastIdle) / 40500.0;
        const double busyMs = 2000.0 - idleMs;  // 120 frames at 59.94 Hz
        s_lastIdle = idle;
        logf("frame", "%u frames, %.1f fps; idle %.0f ms / busy %.0f ms per 120 frames; %s", s_frames, fps, idleMs, busyMs,
             st.c_str());
        // RL-NX: R2_ICOUNT=1 - the codegen metric. fps moves with the scene; ns per guest instruction
        // does not, so this is the number that compares two builds of the recompiler. The guest thread
        // is busy throughout these runs, so the interval is guest work and almost nothing else.
        if (g_icount) {
            static u64 s_insns = 0, s_tick = 0;
            const u64 ins = g_guestInsns;
            if (s_tick) {
                const double secs = double(now - s_tick) / 19200000.0;
                const double di = double(ins - s_insns);
                logf("meter", "%.2f M guest insn/frame, %.2f ns/insn, %.0f M insn/s", di / 120.0 / 1e6,
                     di > 0.0 ? secs * 1e9 / di : 0.0, secs > 0.0 ? di / secs / 1e6 : 0.0);
            }
            s_insns = ins;
            s_tick = now;
        }
        // RL-NX: stall watchdog. On a black screen the present loop keeps ticking at 60 fps and only the
        // guest goes quiet, so this is the one place the stop is visible. Four seconds with no new draw
        // call is not a slow frame or a level load: it is the guest not submitting. Say so, and ask the
        // profiler for a report right then, which names the guest function it is sitting in - the two
        // minute cadence would otherwise have to be lucky to cover it.
        static u64 s_lastDraws = 0;
        static u32 s_quietChecks = 0;
        static u32 s_stallDumps = 0;
        const u64 draws = gfx::drawCalls();
        if (draws != s_lastDraws) {
            if (s_quietChecks >= 2) {
                logf("stall", "guest drawing again after %u s quiet (frame %u)", s_quietChecks * 2, s_frames);
            }
            s_lastDraws = draws;
            s_quietChecks = s_stallDumps = 0;
        } else if (++s_quietChecks == 2) {
            logf("stall", "guest quiet: no Aurora draws for %u s at frame %u (last frame's picture: %s)", s_quietChecks * 2,
                 s_frames, st.c_str());
            rlProfDumpNow("stalled");
            ++s_stallDumps;
        } else if (s_quietChecks > 2 && s_stallDumps < 6 && (s_quietChecks - 2) % 15 == 0) {
            logf("stall", "guest still quiet: %u s, no Aurora draws (frame %u)", s_quietChecks * 2, s_frames);
            rlProfDumpNow("still stalled");
            if (s_stallDumps == 1) diagFreezeCapture("guest quiet");  // once: what the guest waits for
            ++s_stallDumps;
        }
    }
}

// --- guest memory card: not on the Switch yet ---------------------------------------------
// The runtime owns EXI/CARD through hw.cpp; the image files are a later step (§E 6). Until then the
// game runs without a memory card, which is exactly what a console with no card inserted does.
namespace {
void cardUnsupported(const char* what) { logf("card", "%s: memory cards are not wired up on Switch yet", what); }
}  // namespace

// --- settings -------------------------------------------------------------------------------
// Defaults, in memory only: the Switch uses the console's own menus for its settings, so there is
// no settings.ini to read. The fields the game's behaviour depends on keep their desktop defaults.
settings::Settings& settings::get() {
    static Settings s;
    return s;
}

// --- files ---------------------------------------------------------------------------------
// Everything the port writes lives in its folder on the SD card (logs/, saves/, textures/).
std::string mods::userDir() { return RL_NX_SD_ROOT "/"; }

// --- save states ----------------------------------------------------------------------------
// No save states on the Switch yet (docs/SWITCH_PORT.md §B: not required for the first version).
// The safepoint must still answer, or every guest frame would branch into nothing.
volatile bool state::g_pending = false;
void state::service(Ctx&) {}
void state::scriptTick() {}
void state::request(Op, int) {}   // (save states/hotkeys ask here; nothing to serve yet)
std::string state::slotInfo(int) { return {}; }

// --- achievements ---------------------------------------------------------------------------
// RetroAchievements needs rcheevos (not fetched) and the HTTP stack; off for now, and silent.
namespace ra {
void frame() {}
}  // namespace ra

// --- widescreen helpers (gfx/menu.cpp) ------------------------------------------------------
// (the setting: gx_bridge.cpp pictureApply)
namespace gfx {
// Red Three: the aspects the game's cameras were widened to (gfx/menu.cpp on the PC). The GX bridge
// sends the list to Aurora in order with the draws whenever its generation changes.
static std::mutex s_widenedMutex;
static float s_widenedList[8] = {};
static u32 s_widenedCount = 0, s_widenedNext = 0;
static std::atomic<u32> s_widenedGen{0};
u32 widenedAspects(float* out, u32& count) {
    std::lock_guard lock(s_widenedMutex);
    count = s_widenedCount;
    for (u32 i = 0; i < s_widenedCount; i++) out[i] = s_widenedList[i];
    return s_widenedGen.load(std::memory_order_relaxed);
}
u32 widenedAspectsGen() { return s_widenedGen.load(std::memory_order_relaxed); }
void noteWidenedAspect(float aspect, bool) {
    {
        std::lock_guard lock(s_widenedMutex);
        for (u32 i = 0; i < s_widenedCount; i++)
            if (std::abs(s_widenedList[i] - aspect) < 0.0005f) return;
        s_widenedList[s_widenedNext] = aspect;
        s_widenedNext = (s_widenedNext + 1) % 8;
        s_widenedCount = std::min<u32>(s_widenedCount + 1, 8);
        s_widenedGen.fetch_add(1, std::memory_order_relaxed);
    }
    logf("wide", "widened camera aspect %.4f", aspect);
}
// The desktop F1 menu and the Android touch controls have no Switch counterpart yet (§E 6).
void menuEvent(const void*) {}
void touchDraw() {}
void touchEvent(const void*) {}
bool touchApply(void*) { return false; }
// A short message on screen (the desktop draws it over the frame, menu.cpp). Nowhere to draw yet: log it.
void toast(const std::string& text) { logf("toast", "%s", text.c_str()); }
// Aurora's ubershader mode, from menu.cpp: R2_UBER overrides, else the setting (on by default).
int uberShaderMode() {
    if (const char* uberEnv = getenv("R2_UBER")) return atoi(uberEnv);
    return settings::get().ubershaders ? 1 : 0;
}
}  // namespace gfx

// --- texture packs (mods.cpp) ----------------------------------------------------------------
// Dolphin texture packs and cheat codes are a later step; the game runs with the disc's own assets.
namespace mods {
std::string findPackFile(const std::string&) { return {}; }
std::string toggleTexturesShown() { return "texture packs are not available on this build"; }
std::size_t loadedTextureCount() { return 0; }
std::string textureStats() { return {}; }
void textureFrame(bool) {}
}  // namespace mods

// --- settings helpers -----------------------------------------------------------------------
namespace settings {
float aspectValue(Aspect a) { return a == Aspect::R16_9 ? 16.0f / 9.0f : 4.0f / 3.0f; }
float resolutionScale(Resolution r) { return r == Resolution::X720 ? 1.5f : 1.0f; }
const char* stickCurveName(StickCurve c) {
    switch (c) {
    case StickCurve::Smooth: return "smooth";
    case StickCurve::Linear: return "linear";
    case StickCurve::GameCube: return "gamecube";
    default: return "smooth";
    }
}
void save() {}  // nothing to write: the settings are the defaults above
}  // namespace settings

// --- quit -----------------------------------------------------------------------------------
// The desktop quit path flushes the save state and the memory card; there are neither here yet.
[[noreturn]] void quitToDesktop() { quit(0); }

// --- audio ----------------------------------------------------------------------------------
// The output itself is switch/src/audio_switch.cpp (audout + the 32 kHz -> 48 kHz resample).

}  // namespace rt

#if !defined(R2_GAME_GSWE64)
// Red Three: the matrix and .movie natives hook Rogue Leader's functions (hle_mtx.cpp, hle_movie.cpp);
// the - menu's NATIVE MTX and NATIVE MOVIE rows do nothing for another game.
namespace rt {
void setNativeMtx(bool) {}
bool nativeMtxOn() { return false; }
void setNativeMovie(bool) {}
bool nativeMovieOn() { return false; }
}  // namespace rt
#endif

// R2_PAD_LOG=1 (input.cpp): each of Horizon's controller slots as the system gives it, before SDL and Aurora
extern "C" void switchPadLog(void) {
    static const HidNpadIdType ids[] = {HidNpadIdType_Handheld, HidNpadIdType_No1, HidNpadIdType_No2, HidNpadIdType_No3, HidNpadIdType_No4};
    static PadState pads[5];
    static bool ready = false;
    for (int i = 0; i < 5; i++) {
        if (!ready) padInitialize(&pads[i], ids[i]);
        padUpdate(&pads[i]);
        const HidAnalogStickState l = padGetStickPos(&pads[i], 0), r = padGetStickPos(&pads[i], 1);
        if (const u32 style = padGetStyleSet(&pads[i]))
            rt::logf("pad", "slot %s: style %X attributes %X buttons %llX sticks %d,%d %d,%d", i ? std::to_string(i).c_str() : "handheld",
                     style, padGetAttributes(&pads[i]), (unsigned long long)padGetButtons(&pads[i]), l.x, l.y, r.x, r.y);
    }
    ready = true;
}

// Red Three: the deko3d renderer's entry points, for the headless build (RL_NX_DEKO=0); the deko
// build's own definitions (switch/deko/device.cpp) replace these.
extern "C" __attribute__((weak)) void aurora_switch_dk_boot_screen(const char*, float, const char*, const char*) {}
extern "C" __attribute__((weak)) void aurora_switch_dk_release_all(void) {}
namespace swdk {
__attribute__((weak)) void overlay_fps_set(bool) {}
__attribute__((weak)) bool overlay_fps_enabled() { return false; }
}  // namespace swdk
