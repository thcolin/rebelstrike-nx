// shaderpack ROWS OUT [JOBS]: compiles Aurora pipeline rows to a DKSH cache file (switch/deko/dksh_file.h).
//
// ROWS is what switch/builder/make-shaderpack.py writes from a pipeline_cache.db: {u32 type, u32 size, config}.
// Every row goes through Aurora's own create_pipeline(), as on the console; the WebGPU device behind it is the
// one below, which does what switch/deko/backend_pipelines.cpp does with a pipeline (WGSL -> stage key -> GLSL ->
// uam) and keeps the records instead of drawing.
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <pthread.h>

#include "dawn/dawn_proc.h"
#include "dksh_file.h"
#include "gfx/clear.hpp"
#include "gfx/frame_packet.hpp"
#include "gx/pipeline.hpp"
#include "gx/uber.hpp"
#include "uam_api.h"
#include "webgpu/gpu.hpp"

// The parts of Aurora the shader generation reads, set as the console's log shows them
// ("Enabling features": DualSourceBlending, DepthClipControl; one RGBA8 target, no normal buffer).
namespace aurora {
AuroraConfig g_config{};
void log_internal(AuroraLogLevel, const char* module, const char* message, unsigned int len) noexcept {
    fprintf(stderr, "[%s] %.*s\n", module, int(len), message);
}
namespace webgpu {
wgpu::Device g_device;
bool g_hasCoreFeatures = true;
bool g_dualSourceBlendingSupported = true;
bool g_depthClipControlSupported = true;
}  // namespace webgpu
// Only sizes the uniform block (ShaderInfo::uniformSize), which no shader text carries.
namespace gfx {
uint32_t align_uniform(uint32_t value) { return (value + 255u) & ~255u; }
}  // namespace gfx
}  // namespace aurora

namespace {
struct Job {
    swdk::ShaderStage stage;
    std::string glsl;
};
std::map<std::string, swdk::DkshNamedRecord> g_stages;  // by stage key
std::map<std::pair<uint8_t, uint64_t>, Job> g_shaders;  // by (stage, GLSL hash)
size_t g_pipelines = 0, g_refused = 0;

struct Module {
    std::string wgsl;
    int refs = 1;
};

std::string text(WGPUStringView s) {
    return s.data == nullptr ? std::string() : s.length == WGPU_STRLEN ? std::string(s.data) : std::string(s.data, s.length);
}

void add_stage(WGPUShaderModule module, WGPUStringView entryPoint, swdk::ShaderStage stage) {
    const std::string& wgsl = reinterpret_cast<Module*>(module)->wgsl;
    const std::string entry = text(entryPoint), key = swdk::stage_key(wgsl, stage, entry);
    if (g_stages.count(key)) return;
    auto r = swdk::wgsl_to_glsl(wgsl, entry, stage, swdk::BindingScheme::Sequential);
    if (!r.ok) {
        fprintf(stderr, "%s: Tint: %s\n", key.c_str(), r.error.c_str());
        g_refused++;
        return;
    }
    const uint64_t hash = swdk::glsl_hash(r.glsl);
    g_stages[key] = {stage, key, hash, std::move(r.bindings)};
    g_shaders.try_emplace({uint8_t(stage), hash}, Job{stage, std::move(r.glsl)});
}

void set_procs() {
    static DawnProcTable procs{};
    memcpy(&procs.version, dawnProcGetVersion(), sizeof procs.version);
    procs.deviceAddRef = [](WGPUDevice) {};
    procs.deviceRelease = [](WGPUDevice) {};
    procs.deviceCreateShaderModule = [](WGPUDevice, const WGPUShaderModuleDescriptor* d) {
        for (auto* c = d->nextInChain; c; c = c->next)
            if (c->sType == WGPUSType_ShaderSourceWGSL)
                return reinterpret_cast<WGPUShaderModule>(
                    new Module{text(reinterpret_cast<const WGPUShaderSourceWGSL*>(c)->code)});
        abort();
    };
    procs.shaderModuleAddRef = [](WGPUShaderModule m) { reinterpret_cast<Module*>(m)->refs++; };
    procs.shaderModuleRelease = [](WGPUShaderModule m) {
        if (--reinterpret_cast<Module*>(m)->refs == 0) delete reinterpret_cast<Module*>(m);
    };
    procs.deviceCreatePipelineLayout = [](WGPUDevice, const WGPUPipelineLayoutDescriptor*) {
        return reinterpret_cast<WGPUPipelineLayout>(1);
    };
    procs.pipelineLayoutAddRef = [](WGPUPipelineLayout) {};
    procs.pipelineLayoutRelease = [](WGPUPipelineLayout) {};
    procs.deviceCreateRenderPipeline = [](WGPUDevice, const WGPURenderPipelineDescriptor* d) {
        add_stage(d->vertex.module, d->vertex.entryPoint, swdk::ShaderStage::Vertex);
        add_stage(d->fragment->module, d->fragment->entryPoint, swdk::ShaderStage::Fragment);
        g_pipelines++;
        return reinterpret_cast<WGPURenderPipeline>(1);
    };
    procs.renderPipelineAddRef = [](WGPURenderPipeline) {};
    procs.renderPipelineRelease = [](WGPURenderPipeline) {};
    dawnProcSetProcs(&procs);
    aurora::webgpu::g_device = wgpu::Device::Acquire(reinterpret_cast<WGPUDevice>(1));
}

bool read_file(const char* path, std::vector<uint8_t>* out) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    uint8_t block[1 << 16];
    for (size_t n; (n = fread(block, 1, sizeof block, f)) > 0;) out->insert(out->end(), block, block + n);
    fclose(f);
    return true;
}

bool write_file(const std::string& path, const std::vector<uint8_t>& data) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
    return fclose(f) == 0 && ok;
}

// The rows, as load_pipeline_cache_entries() reads them: other versions and sizes are left out.
template <class Config>
bool read_config(const uint8_t* p, uint32_t size, uint32_t version, Config* out) {
    if (size != sizeof(Config)) return false;
    memcpy(out, p, size);
    return out->version == version;
}

// uam: every child's slice of the shaders, on a thread with the console worker's kind of stack.
struct Slice {
    const std::vector<Job*>* jobs;
    const std::vector<uint64_t>* hashes;
    size_t first, step, refused = 0;
    std::vector<uint8_t> out;
};
void* compile_slice(void* p) {
    auto* s = static_cast<Slice*>(p);
    uam::init(true);
    for (size_t i = s->first; i < s->jobs->size(); i += s->step) {
        const Job& job = *(*s->jobs)[i];
        auto r = uam::compile(job.stage == swdk::ShaderStage::Vertex ? uam::Stage::Vertex : uam::Stage::Fragment,
                              job.glsl.c_str());
        if (!r.ok || r.dksh.empty()) {
            fprintf(stderr, "%016llx: uam: %s\n", (unsigned long long)(*s->hashes)[i], r.log.c_str());
            s->refused++;
            continue;
        }
        swdk::DkshShaderRecord record{job.stage, (*s->hashes)[i], std::move(r.dksh)};
        append_record(&s->out, record);
    }
    return nullptr;
}
}  // namespace

int main(int argc, char** argv) {
    using namespace aurora;
    std::vector<uint8_t> rows;
    if (argc < 3 || !read_file(argv[1], &rows)) {
        fprintf(stderr, "usage: shaderpack ROWS OUT [JOBS]\n");
        return 2;
    }
    const size_t jobs = argc > 3 ? std::max(1, atoi(argv[3])) : std::max(1u, std::thread::hardware_concurrency());
    g_config.logLevel = LOG_WARNING;
    set_procs();
    swdk::translate_init();

    gfx::RenderTargetLayout layout{
        .colorAttachmentCount = 1,
        .colorAttachments = {{{
            .semantic = gfx::ColorAttachmentSemantic::SceneColor,
            .format = wgpu::TextureFormat::RGBA8Unorm,
        }}},
        .depthStencilFormat = wgpu::TextureFormat::Depth32Float,
        .sampleCount = 1,
    };
    gfx::detail::finalize_render_target_layout(layout);

    size_t used = 0, other = 0;
    for (size_t i = 0; i + 8 <= rows.size();) {
        uint32_t type, size;
        memcpy(&type, &rows[i], 4);
        memcpy(&size, &rows[i + 4], 4);
        const uint8_t* p = &rows[i + 8];
        i += 8 + size_t(size);
        if (i > rows.size()) break;
        gx::PipelineConfig gxConfig;
        gfx::clear::PipelineConfig clearConfig;
        if (type == uint32_t(gfx::ShaderType::GX) && read_config(p, size, gx::GXPipelineConfigVersion, &gxConfig)) {
            gx::normalize_pipeline_config(gxConfig);
            gx::create_pipeline(gxConfig, layout);
            if (!gx::is_uber_config(gxConfig)) gx::create_pipeline(gx::uber_pipeline_config(gxConfig), layout);
        } else if (type == uint32_t(gfx::ShaderType::Clear) &&
                   read_config(p, size, gfx::clear::ClearPipelineConfigVersion, &clearConfig)) {
            gfx::clear::create_pipeline(clearConfig, layout);
        } else {
            other++;
            continue;
        }
        used++;
    }
    fprintf(stderr, "%zu rows used, %zu of another version or size left out; %zu pipelines, %zu stages, %zu shaders\n",
            used, other, g_pipelines, g_stages.size(), g_shaders.size());

    std::vector<Job*> list;
    std::vector<uint64_t> hashes;
    for (auto& [key, job] : g_shaders) {
        list.push_back(&job);
        hashes.push_back(key.second);
    }
    // uam keeps global state, so one process per slice rather than one thread.
    const auto part = [&](size_t n) { return std::string(argv[2]) + ".part" + std::to_string(n); };
    std::vector<pid_t> children;
    for (size_t n = 0; n < jobs; ++n) {
        const pid_t pid = fork();
        if (pid < 0) return 1;
        if (pid == 0) {
            Slice s{&list, &hashes, n, jobs};
            pthread_attr_t attr;
            pthread_attr_init(&attr);
            pthread_attr_setstacksize(&attr, 64u << 20);
            pthread_t thread;
            if (pthread_create(&thread, &attr, compile_slice, &s) != 0) _exit(1);
            pthread_join(thread, nullptr);
            _exit(write_file(part(n), s.out) && s.refused == 0 ? 0 : 1);
        }
        children.push_back(pid);
    }
    bool ok = g_refused == 0;
    for (pid_t pid : children) {
        int status = 0;
        ok = waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0 && ok;
    }
    std::vector<uint8_t> out = swdk::dksh_file_header(swdk::dksh_compiler_id(gx::GXPipelineConfigVersion));
    for (size_t n = 0; n < jobs; ++n) {
        ok = read_file(part(n).c_str(), &out) && ok;
        std::remove(part(n).c_str());
    }
    for (auto& [key, record] : g_stages) append_stage_record(&out, record);
    if (!write_file(argv[2], out)) return 1;
    return ok ? 0 : 1;
}
