// The order and grouping of the shader journals' card writes (switch/deko/cache_journal.h).
//   clang++ -std=c++20 -Wall -Wextra switch/tools/shader_journal_test.cpp -o /tmp/shader_journal_test && /tmp/shader_journal_test
#include "../deko/cache_journal.h"

#include <cstdio>
#include <cstdlib>

using swdk::journal::PendingWrite;

static void check(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "ok" : "FAILED", what);
    if (!ok) std::exit(1);
}

int main() {
    std::deque<PendingWrite> q;
    const auto add = [&](PendingWrite::Kind kind, const char* path, uint8_t byte) {
        swdk::journal::queue(q, {kind, path, {byte}});
    };
    // A first visit: per shader a record for each journal, per stage the same and a source capture.
    for (uint8_t i = 0; i < 100; ++i) {
        add(PendingWrite::Local, "dksh_local.bin", i);
        add(PendingWrite::Session, "stages.bin", i);
        add(PendingWrite::Source, ("sources/" + std::to_string(i)).c_str(), i);
    }
    add(PendingWrite::Usage, "usage.csv", 1);
    check(q.size() == 103, "100 records of each journal make one write each, the sources one per file");
    check(q[0].kind == PendingWrite::Local && q[1].kind == PendingWrite::Session && q[2].kind == PendingWrite::Usage,
          "the journals come before the sources, in the order they were first queued");
    bool ordered = q[0].bytes.size() == 100;
    for (uint8_t i = 0; ordered && i < 100; ++i) ordered = q[0].bytes[i] == i && q[1].bytes[i] == i;
    check(ordered, "records keep their order within a file");
    q.pop_front();  // written: the next record starts a new write, still ahead of the sources
    add(PendingWrite::Local, "dksh_local.bin", 7);
    check(q[2].kind == PendingWrite::Local && q[2].bytes.size() == 1 && q[3].kind == PendingWrite::Source,
          "a record queued after its file was written goes ahead of the sources again");
}
