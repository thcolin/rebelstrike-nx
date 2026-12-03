// RL-NX: the hand-off of one DVD read between the game thread and the disc worker (host_switch.cpp).
//
// The game thread posts a read when the guest starts a DI command (hw.cpp diStart) and takes the bytes when
// the command's emulated latency ends (onDi). The worker reads into its own buffer, never into guest memory:
// onDi copies the bytes in before it raises the interrupt. When the bytes are not there yet at onDi, take()
// remembers it, and the worker's finish() says the DI event has to run again. Only the latest post counts:
// a command the guest replaced before it finished is read and dropped.
//
// No locking here: every call is made under the caller's mutex, which the worker also uses for its wait.
// switch/tools/disc_async_test.cpp checks this protocol on the host.
#pragma once

#include <cstdint>
#include <vector>

namespace rt {

struct DiscRequests {
    // Under the mutex, game thread: the latest read. Sequence numbers start at 1 and never repeat.
    void post(uint64_t off, uint32_t len, uint32_t seq) {
        reqOff = off, reqLen = len, req = seq;
        late = 0;  // (a wake owed to a replaced read would cut this one's latency short)
    }
    // Under the mutex, worker: a read to do, and takes it.
    bool pending() const { return req != taken; }
    uint32_t take(uint64_t& off, uint32_t& len) {
        off = reqOff, len = reqLen;
        return taken = req;
    }
    // The worker's buffer for `take`n reads; it only writes it between take and finish, outside the mutex.
    uint8_t* bufferFor(uint32_t len) {
        if (buf.size() < len) buf.resize(len);
        return buf.data();
    }
    // Under the mutex, worker: the read `seq` is in the buffer. True when the game thread already asked for it
    // and found it missing: the caller schedules the DI event again, still under the mutex.
    bool finish(uint32_t seq, bool ok) {
        done = seq, doneOk = ok;
        const bool wake = late == seq;
        if (wake) late = 0;
        return wake;
    }
    // Under the mutex, game thread: whether read `seq` is finished, with its bytes (valid until the next post); when
    // it is not, finish() will ask for the wake.
    bool result(uint32_t seq, bool& ok, const uint8_t*& data) {
        if (done != seq || req != seq) {
            late = seq;
            return false;
        }
        ok = doneOk;
        data = buf.data();
        return true;
    }
    // Under the mutex, any thread: a read posted and not finished.
    bool outstanding() const { return req != done; }

    uint32_t req = 0, taken = 0, done = 0, late = 0;
    uint64_t reqOff = 0;
    uint32_t reqLen = 0;
    bool doneOk = false;
    std::vector<uint8_t> buf;
};

}  // namespace rt
