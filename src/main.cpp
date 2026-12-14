#include "renderer/dx12_context.hpp"
#include "runtime/capability_probe.hpp"
#ifdef XBRIDGE_HAS_FFX
#include "upscaling/ffx_bridge.hpp"
#endif
#include "xbridge/types.hpp"

#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <string>

namespace {

void print_usage() {
    std::cout << "M4ST XBridge Benchmark & Telemetry Engine\n"
              << "Usage: xbridge_bench [options]\n"
              << "  --probe                 Enumerate GPUs and D3D12 feature tiers only\n"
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
              << "  --no-pso-cache          Disable ID3D12PipelineLibrary disk cache\n"
              << "  --adapter <idx>         Override DXGI adapter index\n"
              << "  --shader-dir <path>     Directory containing compiled .cso shaders\n"
              << "  --output-json <path>    Write JSON benchmark summary\n"
              << "  --output-csv <path>     Write per-frame CSV samples\n";
}

void print_probe(const std::string& exe_dir) {
    const auto adapters = xbridge::runtime::enumerate_adapters(true);
    std::cout << "=== DXGI 1.6 Hardware Adapters ===\n";
    for (const auto& a : adapters) {
        std::cout << "[" << a.index << "] " << a.description
                  << " | Vendor=0x" << std::hex << a.vendor_id
                  << " Device=0x" << a.device_id << std::dec
                  << " | DedicatedVRAM=" << (a.dedicated_vram_bytes / (1024ULL * 1024ULL)) << " MB"
                  << " | Shared=" << (a.shared_system_bytes / (1024ULL * 1024ULL)) << " MB"
                  << " | Discrete=" << (a.is_discrete ? "yes" : "no")
                  << " | Software=" << (a.is_software ? "yes" : "no") << "\n";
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

} // namespace

int main(int argc, char** argv) {
    bool probe_only = false;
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

    xbridge::renderer::Dx12BenchmarkRunner runner;
    xbridge::BenchmarkSummary summary{};
    std::string error;
    if (!runner.run(cfg, shader_dir, summary, error)) {
        std::cerr << "Benchmark failed: " << error << "\n";
        return 1;
    }

    std::cout << std::fixed << std::setprecision(2)
              << "=== M4ST XBridge DX12 Benchmark ===\n"
              << "Adapter:          " << summary.adapter.description << "\n"
              << "Output:           " << summary.config.output_width << "x" << summary.config.output_height
              << " (" << (summary.config.windowed ? "Windowed Swapchain" : "Headless Offscreen") << ")\n"
              << "Internal Render:  " << summary.render_width << "x" << summary.render_height
              << " (final scale=" << summary.final_render_scale << ", adaptive=" << (summary.config.adaptive_drs ? "on" : "off") << ")\n"
              << "Workload:         " << summary.config.draw_calls << " draws/frame, " << summary.config.alu_iterations << " ALU iters\n"
              << "Frames Measured:  " << summary.measured_frames << " (" << summary.total_elapsed_sec << " s)\n"
              << "Avg Rendered FPS: " << summary.avg_rendered_fps << " FPS\n"
              << "1% Low FPS:       " << summary.one_percent_low_fps << " FPS\n"
              << "Frame Time (ms):  avg=" << summary.avg_frame_ms
              << " min=" << summary.min_frame_ms
              << " p95=" << summary.p95_frame_ms
              << " p99=" << summary.p99_frame_ms
              << " max=" << summary.max_frame_ms << "\n"
              << "Shader/PSO (ms):  load=" << summary.shader_load_ms
              << " pso=" << summary.pso_create_ms
              << " (cache_hit=" << (summary.pso_cache_hit ? "yes" : "no") << ")\n"
              << "Peak Local VRAM:  " << summary.peak_local_vram_mb << " MB / "
              << summary.local_vram_budget_mb << " MB budget\n"
              << "Peak Process RAM: " << summary.peak_process_ram_mb << " MB\n"
              << "Upscaler:         " << summary.upscaler_version << "\n"
              << "Frame Gen Active: " << (summary.frame_generation_active ? "yes" : "no")
              << " (" << summary.framegen_version << ", Note: use PresentMon for true Displayed FPS)\n";
    if (cfg.directstorage_bench_mb > 0) {
        std::cout << "DirectStorage:    " << cfg.directstorage_bench_mb << " MB in "
                  << summary.directstorage_ms << " ms (" << summary.directstorage_gbps << " GB/s)\n";
    }

    return 0;
}
