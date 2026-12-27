#pragma once
// How much of a vertex array goes to Aurora (gx_bridge.cpp sendArray). GX gives an array no size: the bridge grows it to the
// largest index drawn, and each growth sends it again from its start and ends the draw Aurora was merging into. A model
// draws the same indices every frame, so the size an array needed before is asked for at once.
// After RogueLeaderNX's sendArray (digdat0), stages 121, 137 and 167.
#include <algorithm>
#include <array>
#include <cstdint>

namespace rt::gfx {
class ArraySizes {
public:
    // Bytes to send for the array at `base` when a draw needs `need`; `sent`: what Aurora has of it, 0 for nothing.
    uint32_t next(uint32_t base, uint32_t sent, uint32_t need, uint32_t frame) {
        Seen& s = m_seen[((base >> 5) ^ (base >> 13)) % m_seen.size()];
        // another array, or memory that was not drawn from for a while: it may hold another model now
        if (s.base != base || frame - s.frame > kForget) s = {base, need, frame};
        s.need = std::max(s.need, need);  // what was drawn, never the room added below
        s.frame = frame;
        uint32_t size = s.need;
        if (sent) size = std::max(size, sent + sent / 2);
        return (size + 255u) & ~255u;
    }

private:
    static constexpr uint32_t kForget = 60;
    struct Seen {
        uint32_t base = 0, need = 0, frame = 0;
    };
    std::array<Seen, 1024> m_seen{};
};
}  // namespace rt::gfx
