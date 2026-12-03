// RL-NX: checks disc_async.h, the hand-off of a DVD read between the game thread and the disc worker
// (host_switch.cpp): the bytes come only for the latest read, a missing read owes exactly one wake, a replaced
// read owes none, and under two real threads every read the game waits for is delivered with its own bytes.
//   c++ -std=c++20 -O2 -pthread -Iswitch/src switch/tools/disc_async_test.cpp -o /tmp/disc_async_test && /tmp/disc_async_test
#include "disc_async.h"

#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>

using namespace rt;

static int s_fail = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond) && s_fail++ < 20) std::printf("FAIL %d: %s\n", __LINE__, #cond); \
    } while (0)

static void sequences() {
    DiscRequests r;
    bool ok = false;
    const uint8_t* data = nullptr;
    uint64_t off = 0;
    uint32_t len = 0;

    // Finished before the game asks: no wake, the bytes are there.
    r.post(0x100, 4, 1);
    CHECK(r.pending() && r.outstanding());
    CHECK(r.take(off, len) == 1 && off == 0x100 && len == 4);
    CHECK(!r.pending());
    r.bufferFor(4)[0] = 0xAB;
    CHECK(!r.finish(1, true));
    CHECK(!r.outstanding());
    CHECK(r.result(1, ok, data) && ok && data[0] == 0xAB);

    // Asked before it is finished: missing, then exactly one wake.
    r.post(0x200, 8, 2);
    CHECK(!r.result(2, ok, data));
    CHECK(r.take(off, len) == 2);
    CHECK(r.finish(2, true));
    CHECK(r.result(2, ok, data) && ok);

    // Replaced while the worker reads it: the old read owes no wake and its bytes are not handed out.
    r.post(0x300, 4, 3);
    CHECK(r.take(off, len) == 3);
    CHECK(!r.result(3, ok, data));  // the game was waiting for 3...
    r.post(0x400, 4, 4);            // ...and the guest replaced it
    CHECK(!r.finish(3, true));      // 3 finishing wakes nobody
    CHECK(r.pending() && r.outstanding());
    CHECK(!r.result(4, ok, data));
    CHECK(r.take(off, len) == 4 && off == 0x400);
    CHECK(r.finish(4, false));
    CHECK(r.result(4, ok, data) && !ok);  // a failed read is reported, not hidden

    // A result for an older sequence is never handed out after a newer post.
    r.post(0x500, 4, 5);
    CHECK(!r.result(4, ok, data));
}

// Two threads, the worker's loop and onDi's re-run on a wake, as host_switch.cpp and hw.cpp do them.
static void threads() {
    std::mutex mx;
    std::condition_variable cv;
    DiscRequests r;
    bool stop = false;
    int wakes = 0;  // the DI event, scheduled again by the worker
    std::thread worker([&] {
        for (;;) {
            uint64_t off;
            uint32_t len, seq;
            {
                std::unique_lock lk(mx);
                cv.wait(lk, [&] { return stop || r.pending(); });
                if (stop) return;
                seq = r.take(off, len);
            }
            uint8_t* b = r.bufferFor(len);
            for (uint32_t i = 0; i < len; i++) b[i] = uint8_t(off + i);
            std::lock_guard lk(mx);
            if (r.finish(seq, true)) {
                wakes++;
                cv.notify_all();
            }
        }
    });
    constexpr uint32_t kReads = 20000;
    uint32_t delivered = 0, late = 0;
    for (uint32_t seq = 1; seq <= kReads; seq++) {
        const uint64_t off = seq * 7;
        const uint32_t len = 1 + seq % 300;
        {
            std::lock_guard lk(mx);
            r.post(off, len, seq);
            cv.notify_all();
        }
        if (seq % 5 == 0) continue;  // the guest replaces this command before its latency ends
        std::unique_lock lk(mx);
        bool ok = false;
        const uint8_t* data = nullptr;
        int seen = wakes;
        if (!r.result(seq, ok, data)) {  // onDi found nothing: wait for the wake, then run onDi again
            late++;
            cv.wait(lk, [&] { return wakes != seen; });
            CHECK(r.result(seq, ok, data));
        }
        bool same = ok;
        for (uint32_t i = 0; i < len; i++) same &= data[i] == uint8_t(off + i);
        CHECK(same);
        delivered++;
    }
    {
        std::lock_guard lk(mx);
        stop = true;
        cv.notify_all();
    }
    worker.join();
    CHECK(delivered == kReads - kReads / 5);
    CHECK(wakes == int(late));  // one wake per late read, none for replaced ones
    std::printf("disc_async_test: %u reads, %u late, %d wakes\n", delivered, late, wakes);
}

int main() {
    sequences();
    threads();
    if (s_fail) {
        std::printf("disc_async_test: %d failures\n", s_fail);
        return 1;
    }
    std::printf("disc_async_test: ok\n");
    return 0;
}
