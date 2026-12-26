// Which image block is taken when the heap runs short (switch/deko/image_chunk.h).
//   clang++ -std=c++20 -Wall -Wextra switch/tools/image_chunk_test.cpp -o /tmp/image_chunk_test && /tmp/image_chunk_test
#include "../deko/image_chunk.h"

#include <cstdio>
#include <cstdlib>

static void check(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "ok" : "FAILED", what);
    if (!ok) std::exit(1);
}

int main() {
    constexpr uint32_t MiB = 1u << 20, whole = 32 * MiB;
    bool low = false;
    // the largest free piece, and all that is free
    const auto ask = [&](size_t piece, size_t total, uint32_t need) {
        low = false;
        return swdk::image_chunk_size(std::max(whole, need), need, low,
                                      [&](size_t bytes, size_t keep) { return bytes <= piece && bytes + keep <= total; });
    };
    check(ask(300 * MiB, 300 * MiB, MiB) == whole && !low, "a whole block while there is room");
    check(ask(40 * MiB, 60 * MiB, MiB) == 4 * MiB && low, "a small one when a whole block would take the reserve");
    check(ask(8 * MiB, 200 * MiB, MiB) == 4 * MiB && low, "a small one when the heap is in pieces");
    check(ask(8 * MiB, 200 * MiB, 7 * MiB) == 7 * MiB && low, "never less than the image");
    check(ask(100 * MiB, 200 * MiB, 64 * MiB) == 64 * MiB && !low, "an image larger than a block gets its own");
    check(ask(MiB, MiB, 2 * MiB) == 2 * MiB && low, "nothing fits: the image's own size, and deko3d reports it");
}
