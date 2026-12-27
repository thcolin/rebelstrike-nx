// When a GPU submission that timed out is made again (switch/deko/host/submit_retry.h).
//   clang++ -std=c++20 -Wall -Wextra switch/tools/submit_retry_test.cpp -o /tmp/submit_retry_test && /tmp/submit_retry_test
#include "../deko/host/submit_retry.h"

#include <cstdio>
#include <cstdlib>

using namespace rlnx::submit;

static void check(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "ok" : "FAILED", what);
    if (!ok) std::exit(1);
}

int main() {
    uint64_t clock = 0;
    unsigned tries = 0, calls = 0, takenAfter = 0;
    uint32_t refusal = kTimeout;
    bool broken = false;
    const auto run = [&](uint32_t first) {
        clock = 0;
        calls = 0;
        return retry(
            first, [&] { return ++calls >= takenAfter ? 0u : refusal; }, [&] { return broken; }, [&] { return clock; },
            [&](uint64_t ns) { clock += ns; }, tries);
    };
    takenAfter = 9;
    check(run(kTimeout) == 0 && tries == 9 && calls == 9, "a kickoff taken at the ninth try succeeds");
    check(run(0) == 0 && calls == 0, "a kickoff that was taken is not made again");
    check(run(0x1234) == 0x1234 && calls == 0, "another error is returned as it is");
    takenAfter = ~0u;
    check(run(kTimeout) == kTimeout && clock >= kGiveUpNs && clock < kGiveUpNs + 2 * kPauseNs, "a hung GPU is given up after ten seconds");
    refusal = 0x1234;
    check(run(kTimeout) == 0x1234 && calls == 1, "an error met on the way ends the wait");
    refusal = kTimeout;
    broken = true;
    check(run(kTimeout) == kTimeout && calls == 0, "a channel that reports an error is not tried again");
}
