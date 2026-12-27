// What the bridge sends of a vertex array (src/runtime/gfx/array_sizes.h), against the doubling sizes it had before.
//   clang++ -std=c++20 -O2 -Wall -Wextra switch/tools/array_sizes_test.cpp -o /tmp/array_sizes_test && /tmp/array_sizes_test
#include "../../src/runtime/gfx/array_sizes.h"

#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

static void check(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "ok" : "FAILED", what);
    if (!ok) std::exit(1);
}

struct Model {
    uint32_t base;
    std::vector<uint32_t> needs;  // of its draws, in order
};

int main() {
    std::mt19937 rng(1);
    const auto in = [&](uint32_t lo, uint32_t hi) { return lo + rng() % (hi - lo + 1); };
    // models drawn piece by piece: each piece reaches a little further into the array, or back
    std::vector<Model> models(300);
    for (auto& m : models) {
        m.base = in(0, 0x01000000) & ~31u;
        const uint32_t whole = in(200, 20000);
        for (uint32_t i = in(1, 8); i; --i) m.needs.push_back(in(whole / 8, whole));
    }
    rt::gfx::ArraySizes sizes;
    uint64_t oldBytes = 0, newBytes = 0, oldSends = 0, newSends = 0;
    bool covered = true, exact = true;
    for (uint32_t frame = 0; frame < 200; ++frame) {
        if (frame % 50 == 49) for (auto& m : models) if (in(0, 9) == 0) m.needs.back() = in(200, 30000);  // memory reused
        for (const auto& m : models) {
            if (in(0, 3) == 0) continue;  // not in view
            uint32_t sentOld = 0, sentNew = 0;
            for (uint32_t need : m.needs) {
                if (!sentOld || need > sentOld) {
                    sentOld = sentOld ? sentOld : 256;
                    while (sentOld < need) sentOld *= 2;
                    oldBytes += sentOld, ++oldSends;
                }
                if (!sentNew || need > sentNew) {
                    const uint32_t size = sizes.next(m.base, sentNew, need, frame);
                    exact &= size % 256 == 0 && size > sentNew;
                    sentNew = size;
                    newBytes += sentNew, ++newSends;
                }
                covered &= sentNew >= need;
            }
        }
    }
    check(covered, "what is sent always covers the draw");
    check(exact, "a growth sends more, in steps of 256 bytes");
    std::printf("    %.2f sends a model instead of %.2f, %.0f %% of the bytes (made-up models)\n", double(newSends) / (300 * 150),
                double(oldSends) / (300 * 150), 100.0 * double(newBytes) / double(oldBytes));
    check(newSends < oldSends && newBytes < oldBytes, "fewer sends and fewer bytes");

    rt::gfx::ArraySizes s;
    check(s.next(0x1000, 0, 5000, 1) == 5120 && s.next(0x1000, 0, 300, 2) == 5120, "the next frame asks for what the last one needed");
    check(s.next(0x1000, 0, 300, 63) == 512, "memory not drawn from for a second starts over");
    check(s.next(0x1000, 512, 600, 63) == 768 && s.next(0x1000, 0, 300, 64) == 768, "the room added to a growth is not remembered as a need");
}
