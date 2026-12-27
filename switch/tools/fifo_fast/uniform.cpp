// Uniform blocks: build_uniform against fill_uniform as it was (switch/tools/fifo_fast_test.sh)
#include "gx/shader_info.cpp"
#include <cstdio>
#include <random>
namespace aurora {
AuroraConfig g_config{};
void log_internal(AuroraLogLevel, const char*, const char* m, unsigned n) noexcept { std::fprintf(stderr, "%.*s\n", int(n), m); }
namespace gx {
GXState g_gxState{};
const gfx::TextureBind& get_texture(GXTexMapID id) noexcept { return g_gxState.textures[id]; }
const std::array<Mat3x4<float>, MaxTexMtx>& draw_tex_mtxs(const ShaderInfo&) noexcept { return g_gxState.texMtxs; }
}
namespace gfx {
std::vector<uint8_t> buffer; uint32_t frame = 0; long pushes = 0;
uint32_t current_frame() noexcept { return frame; }
Range push_uniform(const uint8_t* p, size_t n) { ++pushes; uint32_t at = buffer.size(); buffer.insert(buffer.end(), p, p + n); return {at, uint32_t(n)}; }
}
}
using namespace aurora; using namespace aurora::gx;
std::mt19937 r(7);
float rf() { switch (r() % 24) { case 0: return 0.f; case 1: return -0.f; case 2: return INFINITY; case 3: return NAN; case 4: return 1e-30f; default: return (int(r() % 20001) - 10000) / 777.f; } }
template <class T> void rnd(T& t) { float* f = reinterpret_cast<float*>(&t); for (size_t i = 0; i < sizeof(T) / 4; ++i) f[i] = rf(); }
int main() {
  auto& g = g_gxState; ShaderInfo info{}; info.uniformSize = MaxUniformSize;
  long n = 0, bytes = 0;
  for (int i = 0; i < 300000; ++i) {
    if (r() % 200 == 0) { ++gfx::frame; gfx::buffer.clear(); }
    for (int k = r() % 3; k; --k) switch (r() % 20) {
    case 0: rnd(g.pnMtx[r() % MaxPnMtx]); break;
    case 1: rnd(g.texMtxs[r() % MaxTexMtx]); break;
    case 2: rnd(g.lights[r() % GX::MaxLights]); break;
    case 3: rnd(g.lights[r() % GX::MaxLights].dir); break;
    case 4: rnd(g.proj); break;
    case 5: g.logicalViewport.width = rf(); g.renderViewport.left = rf(); break;
    case 6: rnd(g.colorRegs[r() % MaxTevRegs]); break;
    case 7: rnd(g.kcolors[r() % GX_MAX_KCOLOR]); break;
    case 8: rnd(g.colorChannelState[r() % MaxColorChannels].matColor); break;
    case 9: g.colorChannelState[r() % MaxColorChannels].lightMask = r() & 255; break;
    case 10: g.fog.rangeK[r() % 10] = r(); g.fog.a = rf(); break;
    case 11: rnd(g.ptTexMtxs[r() % MaxPTTexMtx]); break;
    case 12: g.texCoordScales[r() % MaxTexCoord].scaleS = r(); break;
    case 13: rnd(g.zFreezePlane); rnd(g.nbtCache); break;
    case 14: g.indTexMtxs[r() % MaxIndTexMtxs].scaleExp = int(r() % 40) - 20; rnd(g.indTexMtxs[r() % MaxIndTexMtxs].mtx); break;
    case 15: g.colorChannelConfig[r() % MaxColorChannels].lightingEnabled = r() & 1; g.colorChannelConfig[r() % MaxColorChannels].matSrc = GXColorSrc(r() & 1); break;
    case 16: info.lightingEnabled = r() & 1; info.usesFog = r() & 1; info.lineMode = r() % 4; break;
    case 17: info.loadsTevReg = r(); info.sampledColorChannels = r(); info.sampledKColors = r(); break;
    case 18: info.sampledTextures = r(); info.usesPTTexMtx = r() % 3 ? 0 : r(); info.usedIndTexMtxs = r() % 3 ? 0 : r(); break;
    case 19: info.zFreeze = r() & 1; info.nbtCache = r() & 1; g.projXScale = rf(); break;
    }
    ByteBuffer old; fill_uniform(old, info);
    if (old.size() > MaxUniformSize) continue;
    const auto range = build_uniform(info);
    if (range.size != old.size() || std::memcmp(gfx::buffer.data() + range.offset, old.data(), old.size()) != 0) { std::printf("FAILED at %d: %u %zu\n", i, range.size, old.size()); return 1; }
    ++n; bytes += old.size();
  }
  std::printf("ok: %ld uniform blocks, %ld MiB, the same bytes; %ld written, the others used again\n", n, bytes >> 20, gfx::pushes);
}
