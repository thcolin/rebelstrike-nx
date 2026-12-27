// The key of a render target against its hash (switch/tools/fifo_fast_test.sh)
#include "gfx/frame_packet.hpp"
#include <cstdio>
#include <random>
#include <set>
using namespace aurora; using namespace aurora::gfx;
int main() {
  std::mt19937 r(3); std::set<uint64_t> keys; long n = 0;
  RenderTargetLayout l{};
  for (int i = 0; i < 400000; ++i) {
    if (r() % 3 == 0) l = {};
    switch (r() % 6) {
    case 0: l.colorAttachmentCount = r() % (MaxColorAttachments + 1); break;
    case 1: l.colorAttachments[r() % MaxColorAttachments].format = wgpu::TextureFormat(1 + r() % 40); break;
    case 2: l.colorAttachments[r() % MaxColorAttachments].semantic = ColorAttachmentSemantic(r() % 3); break;
    case 3: l.depthStencilFormat = wgpu::TextureFormat(1 + r() % 60); break;
    case 4: l.sampleCount = 1 << r() % 3; break;
    default: l.colorAttachments[r() % MaxColorAttachments].width = r(); break;
    }
    RenderTargetLayout a = l; a.key = r(); detail::finalize_render_target_layout(a);
    if (a.key != detail::hash_render_target_layout(l)) { std::puts("FAILED"); return 1; }
    keys.insert(a.key); ++n;
  }
  std::printf("ok: %ld keys as hashed, %zu different\n", n, keys.size());
}
