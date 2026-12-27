// Random pipeline states, asked for as draws do while a worker builds them. Prints a digest of the references given and of
// everything the pipeline cache holds: the same with and without R2_FIFO_FAST=0 (switch/tools/fifo_fast_test.sh).
#include "gfx/pipeline_cache.cpp"

#include <cstdio>
#include <random>

using namespace aurora;

static uintptr_t nextHandle = 0x1000;
extern "C" {
void wgpuRenderPipelineAddRef(WGPURenderPipeline) {}
void wgpuRenderPipelineRelease(WGPURenderPipeline) {}
}
namespace aurora {
AuroraConfig g_config{};
void log_internal(AuroraLogLevel, const char*, const char* m, unsigned n) noexcept { std::fprintf(stderr, "%.*s\n", int(n), m); }
namespace gx {
UberMode g_uberMode = UberMode::Hybrid;
PipelineConfig uber_pipeline_config(const PipelineConfig& c) noexcept {
  PipelineConfig uber = c;
  uber.msaaSamples = 0xFFFF;
  uber.shaderConfig = {};
  return uber;
}
static bool refused(const PipelineConfig& c) { return c.dstAlpha == 7; } // a shader that does not compile
gfx::CompiledPipeline create_pipeline(const PipelineConfig& c, const gfx::RenderTargetLayout&) {
  gfx::CompiledPipeline p{};
  if (!refused(c)) p.main = wgpu::RenderPipeline::Acquire(reinterpret_cast<WGPURenderPipeline>(nextHandle += 0x40));
  return p;
}
} // namespace gx
namespace gfx {
uint32_t frame = 0;
uint32_t current_frame() noexcept { return frame; }
namespace detail {
Resources& resources() noexcept {
  static Resources r;
  return r;
}
}
// what pipeline_worker does with one pipeline
static void build_one() {
  PendingPipeline pending;
  {
    std::lock_guard lock{g_pipelineMutex};
    if (g_pipelineQueue.empty()) return;
    pending = std::move(g_pipelineQueue.front());
    g_pipelineQueue.pop_front();
  }
  auto result = pending.create();
  std::lock_guard lock{g_pipelineMutex};
  g_pipelines.try_emplace(pending.hash, std::move(result));
  g_pendingPipelines.erase(pending.hash);
}
} // namespace gfx
} // namespace aurora

int main() {
  using namespace aurora::gfx;
  std::mt19937 rng(9);
  uint64_t digest = 0, asked = 0, ready = 0;
  const auto add = [&](uint64_t v) { digest = XXH3_64bits_withSeed(&v, sizeof v, digest); };
  g_hasPipelineThread = true;
  std::vector<gx::PipelineConfig> states(1500);
  for (auto& c : states) {
    std::memset(static_cast<void*>(&c), 0, sizeof c);
    c.version = gx::GXPipelineConfigVersion;
    c.msaaSamples = 1;
    c.shaderConfig.tevStageCount = rng() % 16;
    c.dstAlpha = rng() % 60;
    c.depthFunc = GXCompare(rng() % 8);
  }
  for (int i = 0; i < 400000; ++i) {
    if (rng() % 100 == 0) ++frame;
    if (rng() % 60 == 0) build_one();
    if (rng() % 100000 == 0) shutdown_pipeline_cache(), g_hasPipelineThread = true, g_pipelineThreadEnd = false;
    const auto& c = states[rng() % (rng() % 4 ? 200 : states.size())];
    RenderTargetLayout layout{};
    layout.key = 1 + (rng() % 10 == 0);
    const auto ref = find_pipeline(c, layout);
    const auto uber = find_uber_pipeline(ref, c, layout);
    const bool main = pipeline_ready(ref), other = pipeline_ready(uber);
    add(ref), add(uber), add(main), add(other);
    ++asked, ready += main;
    if (i % 1000 == 999) {
      std::vector<std::pair<uint64_t, uint32_t>> known;
      for (const auto& [key, k] : g_knownPipelines) known.push_back({key, k.firstFrameUsed});
      std::ranges::sort(known);
      for (const auto& [key, first] : known) add(key), add(first);
      for (const auto& p : g_pipelineQueue) add(p.hash);
      for (const auto& w : g_pipelineCacheWriteQueue) add(w.hash), add(w.firstFrameUsed);
      add(g_pipelines.size()), add(g_pendingPipelines.size()), add(queuedPipelines);
    }
    if (i % 50000 == 49999) std::printf("%d %016llx\n", i + 1, (unsigned long long)digest);
  }
  std::printf("%llu states, %llu built\n", (unsigned long long)asked, (unsigned long long)ready);
}
