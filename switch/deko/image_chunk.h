// The size of the next image heap block (memory.cpp). deko3d ends the program when it cannot create a block, so the heap is
// asked first; it is fragmented long before it is full, and a block that just holds the image is as good as a whole one.
// After RogueLeaderNX's chunk_size_that_fits, stages 171 and 177.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace swdk {
constexpr uint32_t kImageChunkSmall = 4u << 20;
constexpr size_t kHeapKeep = 48u << 20;  // left for the small allocations: the program ends when one of them fails

// `size`: a whole block, at least `need`, what the image takes. fits(bytes, keep): the heap has `bytes` in one piece and
// `keep` more. `low` is set when a whole block does not fit with the reserve.
template <class Fits> uint32_t image_chunk_size(uint32_t size, uint32_t need, bool& low, Fits&& fits) {
    if (fits(size, kHeapKeep)) return size;
    low = true;
    const uint32_t small = std::min(size, std::max(need, kImageChunkSmall));
    return fits(small, 0) ? small : need;  // (deko3d reports the failure)
}
}  // namespace swdk
