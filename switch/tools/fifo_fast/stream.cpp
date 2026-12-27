// Random GX commands through Aurora's command processor. Prints a digest of everything the draws hold: run with and without
// R2_FIFO_FAST=0, the output is the same (switch/tools/fifo_fast_test.sh).
#include "gfx/recording.hpp"
#include "gx/pipeline.hpp"
namespace aurora::gfx { // specialized below
template <> PipelineRef pipeline_ref(const gx::PipelineConfig&);
template <> void push_draw_command(gx::DrawData);
template <> gx::DrawData* get_last_draw_command();
}

#include "gx/command_processor.cpp"

#include "gfx/frame.hpp"
#include "gfx/resources.hpp"
#include "gx/shader_info.hpp"
#include "webgpu/gpu.hpp"

#include <cstdio>
#include <random>

namespace aurora {
AuroraConfig g_config{};
void log_internal(AuroraLogLevel, const char*, const char* m, unsigned n) noexcept { std::fprintf(stderr, "%.*s\n", int(n), m); }
namespace webgpu {
GraphicsConfig g_graphicsConfig{};
}
namespace gx {
GXState g_gxState{};
UberMode g_uberMode = UberMode::Off;
const gfx::TextureBind& get_texture(GXTexMapID id) noexcept { return g_gxState.textures[id]; }
const std::array<Mat3x4<float>, MaxTexMtx>& draw_tex_mtxs(const ShaderInfo&) noexcept { return g_gxState.texMtxs; }
bool rtt_strip_viewport(const gfx::Viewport&) noexcept { return false; }
void populate_pipeline_config(PipelineConfig& config, GXPrimitive, GXVtxFmt) noexcept {
  config.shaderConfig = {};
  config.shaderConfig.zFreeze = g_gxState.zFreeze;
}
GXBindGroups build_bind_groups(const ShaderInfo&) noexcept { return {}; }
void resolve_sampled_textures(const ShaderInfo&) noexcept {}
void set_logical_viewport(const gfx::Viewport& v) noexcept {
  auto& g = g_gxState;
  if (v.left != g.logicalViewport.left || v.width != g.logicalViewport.width || v.height != g.logicalViewport.height ||
      v.znear != g.logicalViewport.znear || v.zfar != g.logicalViewport.zfar) {
    g.dirty |= DirtyUniform; // as gx.cpp: not for its top
  }
  g.logicalViewport = g.renderViewport = v;
  gfx::set_viewport(v);
}
void set_render_viewport(const gfx::Viewport& v) noexcept { g_gxState.renderViewport = v; }
Vec2<uint32_t> logical_fb_size() noexcept { return {640, 480}; }
namespace texture {
uint64_t current_bind_generation() noexcept { return 1; }
}
} // namespace gx
namespace gfx {
std::vector<uint8_t> verts, indices, uniforms, storage;
std::vector<gx::DrawData> draws;
bool lastIsDraw = false;
uint32_t frame = 0, merged = 0;
Range put(std::vector<uint8_t>& to, const uint8_t* p, size_t n, size_t align) {
  while (align && to.size() % align) to.push_back(0);
  const uint32_t at = to.size();
  if (n) to.insert(to.end(), p, p + n);
  return {at, uint32_t(n)};
}
uint32_t current_frame() noexcept { return frame; }
uint32_t align_uniform(uint32_t v) { return (v + 255) & ~255u; }
Range push_verts(const uint8_t* p, size_t n, size_t a) { return put(verts, p, n, a); }
Range push_indices(const uint8_t* p, size_t n, size_t a) { return put(indices, p, n, a); }
Range push_uniform(const uint8_t* p, size_t n) { return put(uniforms, p, n, 256); }
Range push_storage(const uint8_t* p, size_t n) { return put(storage, p, n, 4); }
bool frame_has_room(size_t, size_t, size_t, size_t) noexcept { return true; }
RenderTargetLayout get_render_target_layout() noexcept {
  RenderTargetLayout l{};
  l.colorAttachmentCount = 1;
  detail::finalize_render_target_layout(l);
  return l;
}
Vec2<uint32_t> get_render_target_size() noexcept { return {640, 480}; }
void set_viewport(const Viewport&) noexcept { lastIsDraw = false; }
template <> PipelineRef pipeline_ref(const gx::PipelineConfig&) { return 1; }
template <> void push_draw_command(gx::DrawData d) { draws.push_back(d); lastIsDraw = true; }
template <> gx::DrawData* get_last_draw_command() { return lastIsDraw ? &draws.back() : nullptr; }
PipelineRef find_uber_pipeline(PipelineRef, const gx::PipelineConfig&, const RenderTargetLayout&) { return 2; }
bool pipeline_ready(PipelineRef) { return true; }
namespace detail {
void increment_merged_draw_count() noexcept { ++merged; }
}
} // namespace gfx
} // namespace aurora

using namespace aurora;
using namespace aurora::gx;

std::mt19937 rng(11);
uint32_t in(uint32_t lo, uint32_t hi) { return lo + rng() % (hi - lo + 1); }
float number() { return (int(rng() % 20001) - 10000) / 1000.f; }
struct Stream {
  std::vector<uint8_t> bytes;
  void u8_(uint32_t v) { bytes.push_back(uint8_t(v)); }
  void u16_(uint32_t v) { u8_(v >> 8); u8_(v); }
  void u32_(uint32_t v) { u16_(v >> 16); u16_(v); }
  void f32_(float v) { u32_(std::bit_cast<uint32_t>(v)); }
  void cp(uint32_t r, uint32_t v) { u8_(0x08); u8_(r); u32_(v); }
  void bp(uint32_t r, uint32_t v) { u8_(0x61); u32_(r << 24 | (v & 0xFFFFFF)); }
  void xf(uint32_t addr, uint32_t n) { u8_(0x10); u32_((n - 1) << 16 | addr); }
};

int main(int argc, char** argv) {
  const int rounds = argc > 1 ? std::atoi(argv[1]) : 60000;
  static std::array<uint8_t, 4096> positions;
  for (auto& b : positions) b = rng();
  uint64_t digest = 0;
  const auto add = [&](const void* p, size_t n) { digest = XXH3_64bits_withSeed(p, n, digest); };
  uint32_t vcd = 1u << 9, vatA = 1 | 4u << 1; // positions direct, 3 floats
  uint32_t planes = 0, planeGen = 0;
  size_t seen = 0;
  bool freezeNext = false;
  Stream s;
  s.cp(0x50, vcd), s.cp(0x60, 0), s.cp(0x70, vatA), s.cp(0xB0, 12);
  s.u8_(GX_AURORA), s.u16_(GX_AURORA_LOAD_ARRAYBASE);
  const auto host = reinterpret_cast<uint64_t>(positions.data());
  s.u32_(host >> 32), s.u32_(uint32_t(host)), s.u32_(positions.size()), s.u8_(0);
  for (int i = 0; i < rounds; ++i) {
    if (freezeNext) s.bp(0x00, 1u << 19), freezeNext = false;
    else if (in(0, 3) == 0) switch (in(0, 13)) {
    case 0: case 1: s.xf(in(0, 9) * 12, 12); for (int k = 0; k < 12; ++k) s.f32_(number()); break;
    case 2: s.xf(0x78 + in(0, 9) * 12, 12); for (int k = 0; k < 12; ++k) s.f32_(number()); break;
    case 3: s.xf(0x1020, 7); for (int k = 0; k < 6; ++k) s.f32_(number()); s.u32_(in(0, 1)); break;
    case 4: s.xf(0x101A, 6), s.f32_(in(1, 320)), s.f32_(-float(in(1, 240))), s.f32_(float(0xFFFFFF)),
            s.f32_(340 + in(1, 320)), s.f32_(340 + in(1, 240)), s.f32_(float(0xFFFFFF)); break;
    case 5: { // the top alone moves: not a change of the uniforms
      const auto& v = g_gxState.logicalViewport;
      s.xf(0x101A, 6), s.f32_(v.width / 2), s.f32_(-v.height / 2), s.f32_(float(0xFFFFFF)),
          s.f32_(340 + v.left + v.width / 2), s.f32_(340 + in(0, 200) + v.height / 2), s.f32_(float(0xFFFFFF));
      freezeNext = !g_gxState.zFreeze;
      break;
    }
    case 6: vcd = in(0, 1) | in(1, 3) << 9, s.cp(0x50, vcd); break;
    case 7: vatA = in(0, 1) | in(0, 4) << 1 | in(0, 7) << 4, s.cp(0x70, vatA); break;
    case 8: s.cp(0xB0, in(6, 24)); break;
    case 9: s.cp(0x30, in(0, 9) * 3); break;
    case 10: case 11: s.bp(0x00, in(0, 1) << 19 | in(0, 3) << 14); break; // z-freeze, culling
    case 12: s.xf(0x600 + in(0, 7) * 16 + in(4, 15), 1), s.f32_(number()); break;
    default: s.xf(0x100A + in(0, 3), 1), s.u32_(rng()); break;
    }
    static const uint8_t prims[] = {0x80, 0x90, 0x90, 0x98, 0x98, 0x98, 0xA0, 0xA8, 0xB0, 0xB8};
    const uint8_t prim = prims[in(0, 99) < 94 ? in(0, 6) : in(7, 9)];
    const uint32_t count = in(0, 60) == 0 ? in(0, 9000) : in(0, 12);
    static const uint32_t sizes[] = {1, 1, 2, 2, 4};
    const uint32_t type = vcd >> 9 & 3, components = vatA & 1 ? 3 : 2;
    s.u8_(prim), s.u16_(count);
    for (uint32_t v = 0; v < count; ++v) {
      if (vcd & 1) s.u8_(in(0, 20) * 3);
      if (type == 2) s.u8_(rng());
      else if (type == 3) s.u16_(in(0, 200));
      else if (sizes[vatA >> 1 & 7] == 4) for (uint32_t c = 0; c < components; ++c) s.f32_(number());
      else for (uint32_t c = 0; c < components * sizes[vatA >> 1 & 7]; ++c) s.u8_(rng());
    }
    gx::fifo::process(s.bytes.data(), s.bytes.size());
    s.bytes.clear();
    add(&g_gxState.zFreezePlane, sizeof g_gxState.zFreezePlane);
    planes += g_gxState.zFreezePlaneGen != planeGen;
    planeGen = g_gxState.zFreezePlaneGen;
    if (i % 500 == 499) {
      for (const auto& d : gfx::draws) {
        const uint32_t v[] = {d.vertRange.offset, d.vertRange.size, d.idxRange.offset, d.idxRange.size, d.vtxCount, d.indexCount,
                              d.instanceCount, d.immediateData.currentPnMtx, d.uniformRange.size};
        add(v, sizeof v);
        add(gfx::uniforms.data() + d.uniformRange.offset, d.uniformRange.size);
      }
      add(gfx::verts.data(), gfx::verts.size()), add(gfx::indices.data(), gfx::indices.size());
      seen += gfx::draws.size();
      gfx::draws.clear(), gfx::verts.clear(), gfx::indices.clear(), gfx::uniforms.clear();
      gfx::lastIsDraw = false, ++gfx::frame;
      gx::fifo::clear_draw_cache();
      if (i % 5000 == 4999) std::printf("%d %016llx\n", i + 1, (unsigned long long)digest);
    }
  }
  std::printf("%zu draws, %u merged, %u planes\n", seen, gfx::merged, planes);
}
