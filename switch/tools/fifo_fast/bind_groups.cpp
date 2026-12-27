// The texture groups of draws against the ones a descriptor asked for in full gives (switch/tools/fifo_fast_test.sh)
#include "gx/gx.cpp"

#include <cstdio>
#include <random>
#include <set>

using namespace aurora;

static std::set<WGPUBindGroup> alive;
static uint64_t created = 0;
static uintptr_t nextHandle = 0x1000;
template <class T> T handle() { return reinterpret_cast<T>(nextHandle += 0x40); }
extern "C" {
WGPUBindGroup wgpuDeviceCreateBindGroup(WGPUDevice, const WGPUBindGroupDescriptor*) {
  ++created;
  const auto g = handle<WGPUBindGroup>();
  alive.insert(g);
  return g;
}
void wgpuBindGroupAddRef(WGPUBindGroup) {}
void wgpuBindGroupRelease(WGPUBindGroup) {}
WGPUSampler wgpuDeviceCreateSampler(WGPUDevice, const WGPUSamplerDescriptor*) { return handle<WGPUSampler>(); }
void wgpuSamplerAddRef(WGPUSampler) {}
void wgpuSamplerRelease(WGPUSampler) {}
void wgpuTextureViewAddRef(WGPUTextureView) {}
void wgpuTextureViewRelease(WGPUTextureView) {}
void wgpuTextureAddRef(WGPUTexture) {}
void wgpuTextureRelease(WGPUTexture) {}
void wgpuBindGroupLayoutAddRef(WGPUBindGroupLayout) {}
void wgpuBindGroupLayoutRelease(WGPUBindGroupLayout) {}
void wgpuPipelineLayoutRelease(WGPUPipelineLayout) {}
void wgpuDeviceAddRef(WGPUDevice) {}
void wgpuDeviceRelease(WGPUDevice) {}
}
namespace aurora {
AuroraConfig g_config{};
void log_internal(AuroraLogLevel, const char*, const char* m, unsigned n) noexcept { std::fprintf(stderr, "%.*s\n", int(n), m); }
namespace webgpu {
wgpu::Device g_device{};
}
namespace gfx {
uint32_t frame = 0;
uint32_t current_frame() noexcept { return frame; }
wgpu::SamplerDescriptor TextureBind::get_descriptor() const noexcept {
  wgpu::SamplerDescriptor d{};
  d.addressModeU = wgpu::AddressMode(1 + (texObj.mode0 & 1));
  d.lodMaxClamp = float(texObj.mode0 >> 1 & 63);
  return d;
}
} // namespace gfx
} // namespace aurora

// build_bind_groups as it was
static gfx::BindGroupRef in_full(const gx::ShaderInfo& info) {
  using namespace aurora::gx;
  std::array<WGPUBindGroupEntry, MaxTextures * 2> e{};
  for (u32 i = 0; i < MaxTextures; ++i) {
    const auto& tex = g_gxState.textures[i];
    e[i * 2].binding = i * 2, e[i * 2 + 1].binding = i * 2 + 1;
    const bool used = tex && (info.sampledTextures[i] || info.sampledIndTextures[i]);
    e[i * 2].textureView = used ? tex.ref->sampleTextureView.Get() : sEmptyTextureView.Get();
    e[i * 2 + 1].sampler = used ? gfx::sampler_ref(tex.get_descriptor()).Get() : sEmptySampler.Get();
  }
  const WGPUBindGroupDescriptor d{.label = {"GX Texture Bind Group", WGPU_STRLEN}, .layout = sTextureBindGroupLayout.Get(),
                                  .entryCount = e.size(), .entries = e.data()};
  return gfx::bind_group_ref(d);
}

int main() {
  using namespace aurora::gx;
  std::mt19937 rng(5);
  sEmptyTextureView = wgpu::TextureView::Acquire(handle<WGPUTextureView>());
  sEmptySampler = wgpu::Sampler::Acquire(handle<WGPUSampler>());
  sTextureBindGroupLayout = wgpu::BindGroupLayout::Acquire(handle<WGPUBindGroupLayout>());
  std::vector<gfx::TextureHandle> textures;
  const auto texture = [&] {
    return std::make_shared<gfx::TextureRef>(wgpu::Texture{}, wgpu::TextureView::Acquire(handle<WGPUTextureView>()), wgpu::TextureView{},
                                             wgpu::Extent3D{8, 8, 1}, wgpu::TextureFormat::RGBA8Unorm, 1u, 0u);
  };
  for (int i = 0; i < 60; ++i) textures.push_back(texture());
  ShaderInfo info{};
  uint64_t asked = 0;
  for (int i = 0; i < 400000; ++i) {
    if (rng() % 300 == 0) {
      gfx::detail::expire_cached_bind_groups();
      gfx::frame += rng() % 50 == 0 ? 60 : 1;
      if (rng() % 200 == 0) gfx::detail::clear_bind_group_cache();
    }
    if (rng() % 500 == 0) textures[rng() % textures.size()] = texture();
    auto& t = g_gxState.textures[rng() % MaxTextures];
    t.ref = rng() % 10 ? textures[rng() % textures.size()] : nullptr;
    t.texObj.mode0 = rng() % 6;
    if (rng() % 4 == 0) info.sampledTextures = rng() % 3 ? rng() & 7 : rng(), info.sampledIndTextures = rng() % 5 ? 0 : rng();
    if (info.sampledTextures.none() && info.sampledIndTextures.none()) continue;
    const auto group = build_bind_groups(info).textureBindGroup;
    gfx::find_bind_group(group); // ends the program when the cache does not have it
    ++asked;
    if (group != in_full(info)) return std::printf("FAILED at %d\n", i), 1;
  }
  std::printf("ok: %llu texture groups as asked for in full, %llu created\n", (unsigned long long)asked, (unsigned long long)created);
}
