#include "renderer/dx12_context.hpp"
#include "renderer/open_world_runner.hpp"
#include "renderer/vulkan_probe.hpp"
#include "runtime/capability_probe.hpp"
#include "runtime/rdna_profiles.hpp"
#include "runtime/scarlett_compat/sk_pso.h"
#include "runtime/scarlett_compat/sk_topology.h"
#include "shader/shader_cache.hpp"
#ifdef XBRIDGE_HAS_FFX
#include "upscaling/ffx_bridge.hpp"
#endif
#include "xbridge/types.hpp"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <string>

namespace {

void print_usage() {
    std::cout << "M4ST XBridge Benchmark & Telemetry Engine\n"
              << "Usage: xbridge_bench [options]\n"
              << "  --probe                 Enumerate GPUs, D3D12 feature tiers, and L15 RDNA profiles\n"
              << "  --verify-xbox-pso       Translate an Xbox PSO stream and compile it on GPU via ID3D12Device2\n"
              << "  --scene <name>          Scene workload: synthetic (Phase I) or openworld (Phase II) (default: synthetic)\n"
              << "  --instances <n>         Open-world urban/traffic/crowd instances (default: 8192)\n"
              << "  --working-set-mb <mb>   Open-world texture working set MB (default: 512; >3444 tests spillover)\n"
              << "  --camera-speed <f>      Open-world camera & traffic speed multiplier (default: 1.0)\n"
              << "  --predictive-ctrl       Enable Phase II predictive frame-time/VRAM/VRS controller\n"
              << "  --gpu-cull              Enable GPU frustum culling & ExecuteIndirect compaction\n"
              << "  --transient-alias       Enable D3D12MA transient resource memory aliasing\n"
              << "  --dxr-shadows           Enable DXR Tier 1.1 inline RayQuery sun shadows\n"
              << "  --mip-streaming <mode>  Working-set residency mode: naive, adaptive, sampler-feedback\n"
              << "  --decomp <mode>         DirectStorage decompression: none, gdeflate-gpu, gdeflate-cpu\n"
              << "  --width <px>            Output width (default: 1920)\n"
              << "  --height <px>           Output height (default: 1080)\n"
              << "  --scale <0.25..1.0>     Initial internal render scale (default: 1.0)\n"
              << "  --frames <n>            Measured frames (default: 180)\n"
              << "  --warmup <n>            Warmup frames (default: 20)\n"
              << "  --draws <n>             Draw calls per frame (default: 600)\n"
              << "  --alu <n>               Pixel shader ALU loop iterations (default: 24)\n"
              << "  --vram-alloc-mb <mb>    Extra DEFAULT-heap VRAM allocation MB (default: 0)\n"
              << "  --windowed              Present to real Win32 swapchain instead of headless offscreen\n"
              << "  --adaptive              Enable dynamic resolution scaling targeting 30 FPS\n"
              << "  --compute-mode <m>      Compute workload mode: none, serial, async (default: none)\n"
              << "  --compute-iters <n>     Compute shader loop iterations (default: 256)\n"
              << "  --directstorage-mb <m>  Benchmark DirectStorage 1.4.0 NVMe->VRAM transfer MB\n"
              << "  --upscaler <mode>       Upscaler: cas, fsr3, fsr4 (default: cas)\n"
              << "  --frame-gen             Enable FidelityFX FSR 3.1.x analytical Frame Generation (requires --windowed)\n"
              << "  --vrs <rate>            Variable Rate Shading Tier 1/2: 1x1, 1x2, 2x1, 2x2, adaptive-sri (default: 1x1)\n"
              << "  --indirect              Use D3D12 ExecuteIndirect multi-draw batching\n"
              << "  --no-pso-cache          Disable ID3D12PipelineLibrary disk cache\n"
              << "  --adapter <idx>         Override DXGI adapter index\n"
              << "  --shader-dir <path>     Directory containing compiled .cso shaders\n"
              << "  --output-json <path>    Write JSON benchmark summary\n"
              << "  --output-csv <path>     Write per-frame CSV samples\n";
}

void print_probe(const std::string& exe_dir) {
    const auto adapters = xbridge::runtime::enumerate_adapters(true);
    std::cout << "=== DXGI 1.6 Hardware Adapters & L15 RDNA Profiles ===\n";
    for (const auto& a : adapters) {
        std::cout << "[" << a.index << "] " << a.description
                  << " | Vendor=0x" << std::hex << a.vendor_id
                  << " Device=0x" << a.device_id << std::dec
                  << " | DedicatedVRAM=" << (a.dedicated_vram_bytes / (1024ULL * 1024ULL)) << " MB"
                  << " | Shared=" << (a.shared_system_bytes / (1024ULL * 1024ULL)) << " MB"
                  << " | Discrete=" << (a.is_discrete ? "yes" : "no")
                  << " | Software=" << (a.is_software ? "yes" : "no") << "\n";
        if (!a.is_software) {
            Microsoft::WRL::ComPtr<IDXGIFactory6> f;
            Microsoft::WRL::ComPtr<IDXGIAdapter4> ad;
            xbridge::AdapterInfo info{};
            if (xbridge::runtime::select_best_adapter(static_cast<int32_t>(a.index), f, ad, info)) {
                Microsoft::WRL::ComPtr<ID3D12Device> dev;
                if (SUCCEEDED(D3D12CreateDevice(ad.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&dev)))) {
                    const auto fs = xbridge::runtime::query_d3d12_features(f.Get(), dev.Get());
                    const auto prof = xbridge::runtime::classify_adapter_profile(info, fs);
                    std::cout << "    -> AutoProfile: " << prof.tier_name
                              << " | SafeVRAM=" << static_cast<int>(prof.safe_vram_ratio * 100) << "%"
                              << " | DSStaging=" << prof.directstorage_staging_mb << "MB"
                              << " | Upscaler=" << prof.recommended_upscaler
                              << " | FG=" << (prof.analytical_fg_supported ? "Analytical" : "None")
                              << (prof.ml_fg_supported ? "+ML" : "")
                              << " | AsyncCompute=" << (prof.async_compute_recommended ? "yes" : "no") << "\n";
                }
            }
        }
    }

    Microsoft::WRL::ComPtr<IDXGIFactory6> factory;
    Microsoft::WRL::ComPtr<IDXGIAdapter4> adapter;
    xbridge::AdapterInfo selected{};
    if (!xbridge::runtime::select_best_adapter(-1, factory, adapter, selected)) {
        std::cerr << "No D3D12 adapter available.\n";
        return;
    }

    Microsoft::WRL::ComPtr<ID3D12Device> device;
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)))) {
        std::cerr << "Failed to create D3D12 device on selected adapter.\n";
        return;
    }

    const auto fs = xbridge::runtime::query_d3d12_features(factory.Get(), device.Get());
    const auto mem = xbridge::runtime::query_adapter_memory(adapter.Get());
    std::cout << "\n=== Selected Primary GPU ===\n"
              << "Adapter: " << selected.description << "\n"
              << "Max Shader Model: SM " << fs.max_shader_model << "\n"
              << "Wave Ops: " << (fs.wave_ops ? "yes" : "no")
              << " (lanes " << fs.wave_lane_count_min << "-" << fs.wave_lane_count_max << ")\n"
              << "Raytracing Tier: " << fs.raytracing_tier
              << " | Mesh Shader Tier: " << fs.mesh_shader_tier
              << " | Sampler Feedback Tier: " << fs.sampler_feedback_tier
              << " | VRS Tier: " << fs.variable_shading_rate_tier << "\n"
              << "UMA: " << (fs.uma ? "yes" : "no")
              << " | Allow Tearing: " << (fs.tearing_supported ? "yes" : "no") << "\n"
              << std::fixed << std::setprecision(1)
              << "DXGI Local VRAM Budget: " << mem.local_budget_mb << " MB"
              << " (Current Usage: " << mem.local_usage_mb << " MB)\n"
              << "DXGI Non-Local Budget: " << mem.non_local_budget_mb << " MB\n";
    std::cout << "\n=== Vulkan Runtime Probe (vulkan-1.dll) ===\n";
    const auto vk = xbridge::renderer::probe_vulkan_runtime();
    if (vk.loader_found) {
        std::cout << "Vulkan Instance: " << vk.instance_major << "." << vk.instance_minor << "." << vk.instance_patch << "\n";
        for (size_t i = 0; i < vk.devices.size(); ++i) {
            const auto& d = vk.devices[i];
            std::cout << "  [" << i << "] " << d.device_name
                      << " | API=" << d.api_major << "." << d.api_minor << "." << d.api_patch
                      << " | Type=" << (d.device_type == 2 ? "Discrete" : (d.device_type == 1 ? "Integrated" : "Other"))
                      << " | Vendor=0x" << std::hex << d.vendor_id << " Device=0x" << d.device_id << std::dec << "\n";
        }
    } else {
        std::cout << "Vulkan unavailable: " << vk.note << "\n";
    }
#ifdef XBRIDGE_HAS_FFX
    xbridge::upscaling::FfxBridge ffx;
    std::string ffx_err;
    if (ffx.load_dll(exe_dir, ffx_err)) {
        std::cout << "\n=== AMD FidelityFX SDK v2.4.0 Providers on GPU ===\n";
        std::cout << "Upscalers:";
        for (const auto& v : ffx.query_upscale_versions(device.Get())) {
            std::cout << " [" << v.name << "]";
        }
        std::cout << "\nFrameGen :";
        for (const auto& v : ffx.query_framegen_versions(device.Get())) {
            std::cout << " [" << v.name << "]";
        }
        std::cout << "\n";
    }
#else
    (void)exe_dir;
#endif
}

int verify_xbox_pso_on_gpu(const std::string& shader_dir, int32_t adapter_override) {
    Microsoft::WRL::ComPtr<IDXGIFactory6> factory;
    Microsoft::WRL::ComPtr<IDXGIAdapter4> adapter;
    xbridge::AdapterInfo info{};
    if (!xbridge::runtime::select_best_adapter(adapter_override, factory, adapter, info)) {
        std::cerr << "No D3D12 adapter available.\n";
        return 1;
    }
    Microsoft::WRL::ComPtr<ID3D12Device2> device2;
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device2)))) {
        std::cerr << "ID3D12Device2 creation failed.\n";
        return 1;
    }

    xbridge::shader::ShaderBlob vs, ps;
    const std::filesystem::path sdir(shader_dir);
    if (!xbridge::shader::load_cso_file((sdir / "stress_scene.vs.cso").string(), vs) ||
        !xbridge::shader::load_cso_file((sdir / "stress_scene.ps.cso").string(), ps)) {
        std::cerr << "Failed to load .cso shaders from " << shader_dir << "\n";
        return 1;
    }

    D3D12_ROOT_PARAMETER param{};
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    param.Constants.ShaderRegister = 0;
    param.Constants.Num32BitValues = 8;
    D3D12_ROOT_SIGNATURE_DESC rs_desc{};
    rs_desc.NumParameters = 1;
    rs_desc.pParameters = &param;
    Microsoft::WRL::ComPtr<ID3DBlob> sig, err;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_sig;
    if (FAILED(D3D12SerializeRootSignature(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err)) ||
        FAILED(device2->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&root_sig)))) {
        std::cerr << "Root signature creation failed.\n";
        return 1;
    }

    // Build an Xbox-shaped PSO stream: root_sig(0), VS(1), PS(2), PRIMITIVE_TOPOLOGY(14=QUAD), RTV_FORMATS(15), CACHED_PSO(19), AS(23=empty).
    uint8_t console_stream[256]{};
    uint32_t off = 0;
    auto append_subobj = [&](uint32_t type, uint32_t payload_at, uint32_t payload_bytes, const void* payload) {
        std::memcpy(console_stream + off, &type, 4);
        if (payload && payload_bytes > 0) {
            std::memcpy(console_stream + off + payload_at, payload, payload_bytes);
        }
        off = (off + payload_at + payload_bytes + 7u) & ~7u;
    };

    const uint64_t dummy_ptr[2] = { 0xDEADBEEF1111ULL, 64ULL };
    const uint64_t empty_ptr[2] = { 0, 0 };
    const uint32_t xs_quad_topology = SK_XS_TOPOLOGY_TYPE_QUAD;
    D3D12_RT_FORMAT_ARRAY rtvs{};
    rtvs.NumRenderTargets = 1;
    rtvs.RTFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;

    append_subobj(0, 8, 8, dummy_ptr);
    append_subobj(1, 8, 16, dummy_ptr);
    append_subobj(2, 8, 16, dummy_ptr);
    append_subobj(14, 4, 4, &xs_quad_topology);
    append_subobj(15, 4, 36, &rtvs);
    append_subobj(19, 8, 16, dummy_ptr);
    append_subobj(23, 8, 16, empty_ptr);

    sk_pso_resolvers res{};
    res.root_signature = root_sig.Get();
    res.vs = vs.bytecode.data();
    res.vs_bytes = static_cast<uint32_t>(vs.bytecode.size());
    res.ps = ps.bytecode.data();
    res.ps_bytes = static_cast<uint32_t>(ps.bytecode.size());

    alignas(8) uint8_t pc_stream[SK_PSO_OUT_CAPACITY]{};
    size_t out_len = 0;
    sk_pso_report rep{};
    if (!sk_pso_translate(console_stream, off, &res, pc_stream, sizeof(pc_stream), &out_len, &rep)) {
        std::cerr << "sk_pso_translate failed: " << rep.first_block << "\n";
        return 1;
    }

    D3D12_PIPELINE_STATE_STREAM_DESC stream_desc{};
    stream_desc.pPipelineStateSubobjectStream = pc_stream;
    stream_desc.SizeInBytes = out_len;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pso;
    const HRESULT hr = device2->CreatePipelineState(&stream_desc, IID_PPV_ARGS(&pso));
    if (FAILED(hr)) {
        std::cerr << "ID3D12Device2::CreatePipelineState failed: 0x" << std::hex << static_cast<uint32_t>(hr) << "\n";
        return 1;
    }

    std::cout << "=== Xbox-to-PC PSO Hardware Verification ===\n"
              << "GPU:        " << info.description << "\n"
              << "In/Out:     " << rep.in_bytes << " B -> " << rep.out_bytes << " B\n"
              << "Actions:    replaced=" << rep.replaced
              << " kept=" << rep.kept
              << " renumbered=" << rep.renumbered
              << " dropped=" << rep.dropped
              << " blocked=" << rep.blocked << "\n"
              << "PSO Status: ID3D12Device2::CreatePipelineState SUCCEEDED on hardware\n";
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    bool probe_only = false;
    bool verify_xbox_pso = false;
    xbridge::BenchmarkConfig cfg{};

    std::string shader_dir = (std::filesystem::path(argv[0]).parent_path() / "shaders").string();

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next_val = [&](const char* name) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "Missing value for " << name << "\n";
                std::exit(2);
            }
            return argv[++i];
        };

        if (arg == "--help" || arg == "-h") {
            print_usage();
            return 0;
        } else if (arg == "--probe") {
            probe_only = true;
        } else if (arg == "--verify-xbox-pso") {
            verify_xbox_pso = true;
        } else if (arg == "--width") {
            cfg.output_width = static_cast<uint32_t>(std::stoul(next_val("--width")));
        } else if (arg == "--height") {
            cfg.output_height = static_cast<uint32_t>(std::stoul(next_val("--height")));
        } else if (arg == "--scale") {
            cfg.render_scale = std::stod(next_val("--scale"));
        } else if (arg == "--frames") {
            cfg.frames = static_cast<uint32_t>(std::stoul(next_val("--frames")));
        } else if (arg == "--warmup") {
            cfg.warmup_frames = static_cast<uint32_t>(std::stoul(next_val("--warmup")));
        } else if (arg == "--draws") {
            cfg.draw_calls = static_cast<uint32_t>(std::stoul(next_val("--draws")));
        } else if (arg == "--alu") {
            cfg.alu_iterations = static_cast<uint32_t>(std::stoul(next_val("--alu")));
        } else if (arg == "--vram-alloc-mb") {
            cfg.extra_vram_mb = static_cast<uint32_t>(std::stoul(next_val("--vram-alloc-mb")));
        } else if (arg == "--windowed") {
            cfg.windowed = true;
        } else if (arg == "--adaptive") {
            cfg.adaptive_drs = true;
        } else if (arg == "--compute-mode") {
            cfg.compute_mode = next_val("--compute-mode");
        } else if (arg == "--compute-iters") {
            cfg.compute_iterations = static_cast<uint32_t>(std::stoul(next_val("--compute-iters")));
        } else if (arg == "--directstorage-mb") {
            cfg.directstorage_bench_mb = static_cast<uint32_t>(std::stoul(next_val("--directstorage-mb")));
        } else if (arg == "--upscaler") {
            cfg.upscaler_mode = next_val("--upscaler");
        } else if (arg == "--frame-gen") {
            cfg.frame_gen = true;
        } else if (arg == "--vrs") {
            cfg.vrs_rate = next_val("--vrs");
        } else if (arg == "--indirect") {
            cfg.use_indirect_draws = true;
        } else if (arg == "--scene") {
            cfg.scene = next_val("--scene");
        } else if (arg == "--instances") {
            cfg.openworld_instances = static_cast<uint32_t>(std::stoul(next_val("--instances")));
        } else if (arg == "--working-set-mb") {
            cfg.working_set_mb = static_cast<uint32_t>(std::stoul(next_val("--working-set-mb")));
        } else if (arg == "--camera-speed") {
            cfg.camera_speed = std::stod(next_val("--camera-speed"));
        } else if (arg == "--predictive-ctrl") {
            cfg.predictive_ctrl = true;
        } else if (arg == "--gpu-cull") {
            cfg.gpu_cull = true;
        } else if (arg == "--transient-alias") {
            cfg.transient_alias = true;
        } else if (arg == "--dxr-shadows") {
            cfg.dxr_shadows = true;
        } else if (arg == "--mip-streaming") {
            cfg.mip_streaming = next_val("--mip-streaming");
        } else if (arg == "--decomp") {
            cfg.decomp_mode = next_val("--decomp");
        } else if (arg == "--no-pso-cache") {
            cfg.use_pso_cache = false;
        } else if (arg == "--adapter") {
            cfg.adapter_override = static_cast<int32_t>(std::stoi(next_val("--adapter")));
        } else if (arg == "--shader-dir") {
            shader_dir = next_val("--shader-dir");
        } else if (arg == "--output-json") {
            cfg.output_json_path = next_val("--output-json");
        } else if (arg == "--output-csv") {
            cfg.output_csv_path = next_val("--output-csv");
        } else {
            std::cerr << "Unknown argument: " << arg << "\n";
            print_usage();
            return 2;
        }
    }

    if (probe_only) {
        print_probe(std::filesystem::path(argv[0]).parent_path().string());
        return 0;
    }
    if (verify_xbox_pso) {
        return verify_xbox_pso_on_gpu(shader_dir, cfg.adapter_override);
    }

    xbridge::BenchmarkSummary summary{};
    std::string error;
    bool ok = false;
    if (cfg.scene == "openworld") {
        xbridge::renderer::OpenWorldRunner ow_runner;
        ok = ow_runner.run(cfg, shader_dir, summary, error);
    } else {
        xbridge::renderer::Dx12BenchmarkRunner runner;
        ok = runner.run(cfg, shader_dir, summary, error);
    }
    if (!ok) {
        std::cerr << "Benchmark failed: " << error << "\n";
        return 1;
    }

    std::cout << std::fixed << std::setprecision(2)
              << "=== M4ST XBridge DX12 Benchmark (" << summary.config.scene << ") ===\n"
              << "Adapter:          " << summary.adapter.description << "\n"
              << "Output:           " << summary.config.output_width << "x" << summary.config.output_height
              << " (" << (summary.config.windowed ? "Windowed Swapchain" : "Headless Offscreen") << ")\n"
              << "Internal Render:  " << summary.render_width << "x" << summary.render_height
              << " (final scale=" << summary.final_render_scale << ", adaptive=" << (summary.config.adaptive_drs ? "on" : "off")
              << ", pred=" << (summary.config.predictive_ctrl ? "on" : "off") << ")\n"
              << "Workload:         " << (summary.config.scene == "openworld" ? summary.config.openworld_instances : summary.config.draw_calls)
              << " instances/draws (active_avg=" << summary.active_draws_avg << "), " << summary.config.alu_iterations << " ALU iters\n"
              << "Frames Measured:  " << summary.measured_frames << " (" << summary.total_elapsed_sec << " s)\n"
              << "Avg Rendered FPS: " << summary.avg_rendered_fps << " FPS\n"
              << "1% Low FPS:       " << summary.one_percent_low_fps << " FPS\n"
              << "Frame Time (ms):  avg=" << summary.avg_frame_ms
              << " min=" << summary.min_frame_ms
              << " p95=" << summary.p95_frame_ms
              << " p99=" << summary.p99_frame_ms
              << " max=" << summary.max_frame_ms
              << " cpu=" << summary.avg_cpu_record_ms
              << " gpu_wait=" << summary.avg_gpu_wait_ms << "\n"
              << "Shader/PSO (ms):  load=" << summary.shader_load_ms
              << " pso=" << summary.pso_create_ms
              << " (cache_hit=" << (summary.pso_cache_hit ? "yes" : "no")
              << ", dedup_psos=" << summary.deduplicated_psos << ")\n"
              << "Peak Local VRAM:  " << summary.peak_local_vram_mb << " MB / "
              << summary.local_vram_budget_mb << " MB budget (NonLocal=" << summary.peak_non_local_vram_mb
              << " MB, AliasSaved=" << summary.transient_vram_saved_mb << " MB)\n"
              << "Peak Process RAM: " << summary.peak_process_ram_mb << " MB\n"
              << "Upscaler:         " << summary.upscaler_version << "\n"
              << "Frame Gen Active: " << (summary.frame_generation_active ? "yes" : "no")
              << " (" << summary.framegen_version
              << ", DisplayedFPS=" << summary.avg_displayed_fps << " via DXGI PresentCount)\n";
    if (summary.avg_gpu_clock_mhz > 0.0 || summary.avg_gpu_edge_temp_c > 0.0) {
        std::cout << "AMD ADL Telemetry: Edge=" << summary.avg_gpu_edge_temp_c
                  << "C HotspotPeak=" << summary.peak_gpu_hotspot_temp_c
                  << "C GFX=" << summary.avg_gpu_clock_mhz
                  << "MHz MEM=" << summary.avg_mem_clock_mhz
                  << "MHz Power=" << summary.avg_gpu_power_w << "W\n";
    }
    if (cfg.directstorage_bench_mb > 0 || summary.directstorage_gbps > 0.0) {
        std::cout << "DirectStorage:    " << summary.directstorage_ms << " ms (" << summary.directstorage_gbps << " GB/s)\n";
    }

    return 0;
}
