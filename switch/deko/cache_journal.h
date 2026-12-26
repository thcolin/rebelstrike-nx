#pragma once
#include <cstdint>
#include <cstdio>
#include <deque>
#include <string>
#include <utility>
#include <vector>

// Append-only cache files (the local shader cache dksh_local.bin): each session appends whole records.
namespace swdk::journal {
// Close every committed record. This flushes libc buffering during the session;
// a hard process crash needs no graceful-exit callback to preserve earlier records.
inline bool write(const std::string& path, const std::vector<uint8_t>& data, const char* mode) {
    FILE* f=std::fopen(path.c_str(),mode);
    if (!f) return false;
    bool ok=std::fwrite(data.data(),1,data.size(),f)==data.size();
    if (std::fflush(f)!=0) ok=false;
    if (std::fclose(f)!=0) ok=false;
    return ok;
}
// One write waiting for the card. Appends to a file that already waits join its write, and the source captures
// go last: the card takes 45 ms per operation while the game reads its disc image, and a mission's first visit
// queues hundreds of records.
struct PendingWrite {
    enum Kind { Local, Session, Usage, Source } kind;
    std::string path;
    std::vector<uint8_t> bytes;
};
inline void queue(std::deque<PendingWrite>& pending, PendingWrite write) {
    auto at = pending.end();
    if (write.kind != PendingWrite::Source)
        for (at = pending.begin(); at != pending.end() && at->kind != PendingWrite::Source; ++at)
            if (at->kind == write.kind && at->path == write.path) {
                at->bytes.insert(at->bytes.end(), write.bytes.begin(), write.bytes.end());
                return;
            }
    pending.insert(at, std::move(write));
}
// Keep the damaged input for inspection. Never append behind a torn record:
// readers would stop there and could never see subsequent sessions' shaders.
inline bool recover(const std::string& path, const std::vector<uint8_t>& valid,
                    const std::string& suffix) {
    const std::string temp=path+".recover.tmp", backup=path+".damaged-"+suffix;
    if (!write(temp,valid,"wb")) return false;
    if (std::rename(path.c_str(),backup.c_str())!=0) return false;
    if (std::rename(temp.c_str(),path.c_str())==0) return true;
    std::rename(backup.c_str(),path.c_str());
    return false;
}
}
