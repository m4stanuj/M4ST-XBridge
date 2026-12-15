#include "renderer/dx12_context.hpp"

#include "adaptive/controller.hpp"
#include "memory/direct_storage_streamer.hpp"
#include "memory/upload_ring.hpp"
#include "memory/vram_budget.hpp"
#include "profiler/telemetry.hpp"
#include "runtime/capability_probe.hpp"
#include "shader/shader_cache.hpp"
#ifdef XBRIDGE_HAS_FFX
#include "upscaling/ffx_bridge.hpp"
#endif

#include <D3D12MemAlloc.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

namespace xbridge::renderer {

namespace {

constexpr uint32_t kFrameCount = 3;

struct DrawConstants {
    float time_sec;
    uint32_t draw_index;
    uint32_t total_draws;
    uint32_t alu_iterations;
    float render_width;
    float render_height;
    float sharpness;
    float reserved;
};

static_assert(sizeof(DrawConstants) == 32, "Expected 8x 32-bit root constants");

std::string hr_msg(const char* what, HRESULT hr) {
    std::ostringstream oss;
    oss << what << " failed with HRESULT 0x" << std::hex << static_cast<uint32_t>(hr);
    return oss.str();
}

void transition_resource(
    ID3D12GraphicsCommandList* cmd,
    ID3D12Resource* res,
    D3D12_RESOURCE_STATES before,
    D3D12_RESOURCE_STATES after) {
    if (before == after) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b.Transition.pResource = res;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cmd->ResourceBarrier(1, &b);
}

LRESULT CALLBACK hidden_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

HWND create_render_window(uint32_t width, uint32_t height) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = hidden_wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"M4ST_XBridge_DX12_Window";
    RegisterClassExW(&wc);

    RECT rect{ 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);

    HWND hwnd = CreateWindowExW(
        0,
        wc.lpszClassName,
        L"M4ST XBridge DX12 Benchmark",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT,
        rect.right - rect.left,
        rect.bottom - rect.top,
        nullptr, nullptr, wc.hInstance, nullptr);
    if (hwnd) {
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    }
    return hwnd;
}

bool create_render_target_texture(
    D3D12MA::Allocator* allocator,
    uint32_t width,
    uint32_t height,
    DXGI_FORMAT format,
    D3D12_RESOURCE_STATES initial_state,
    Microsoft::WRL::ComPtr<D3D12MA::Allocation>& out_alloc,
    Microsoft::WRL::ComPtr<ID3D12Resource>& out_res,
    D3D12_RESOURCE_FLAGS extra_flags = D3D12_RESOURCE_FLAG_NONE) {
    D3D12MA::ALLOCATION_DESC alloc_desc{};
    alloc_desc.HeapType = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | extra_flags;

    D3D12_CLEAR_VALUE clear{};
    clear.Format = format;
    clear.Color[0] = 0.0f;
    clear.Color[1] = 0.0f;
    clear.Color[2] = 0.0f;
    clear.Color[3] = 1.0f;

    return SUCCEEDED(allocator->CreateResource(
        &alloc_desc, &desc, initial_state, &clear, &out_alloc, IID_PPV_ARGS(&out_res)));
}

bool create_depth_texture(
    D3D12MA::Allocator* allocator,
    uint32_t width,
    uint32_t height,
    D3D12_RESOURCE_STATES initial_state,
    Microsoft::WRL::ComPtr<D3D12MA::Allocation>& out_alloc,
    Microsoft::WRL::ComPtr<ID3D12Resource>& out_res) {
    D3D12MA::ALLOCATION_DESC alloc_desc{};
    alloc_desc.HeapType = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_D32_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

    D3D12_CLEAR_VALUE clear{};
    clear.Format = DXGI_FORMAT_D32_FLOAT;
    clear.DepthStencil.Depth = 1.0f;

    return SUCCEEDED(allocator->CreateResource(
        &alloc_desc, &desc, initial_state, &clear, &out_alloc, IID_PPV_ARGS(&out_res)));
}

} // namespace

bool Dx12BenchmarkRunner::run(
    const BenchmarkConfig& config,
    const std::string& shader_dir,
    BenchmarkSummary& out_summary,
    std::string& out_error) {

    out_summary = BenchmarkSummary{};
    out_summary.config = config;

    Microsoft::WRL::ComPtr<IDXGIFactory6> factory;
    Microsoft::WRL::ComPtr<IDXGIAdapter4> adapter;
    if (!runtime::select_best_adapter(config.adapter_override, factory, adapter, out_summary.adapter)) {
        out_error = "Failed to select a D3D12 hardware adapter.";
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D12Device> device;
    HRESULT hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device));
    if (FAILED(hr)) {
        out_error = hr_msg("D3D12CreateDevice", hr);
        return false;
    }

    D3D12MA::ALLOCATOR_DESC ma_desc{};
    ma_desc.pDevice = device.Get();
    ma_desc.pAdapter = adapter.Get();
    Microsoft::WRL::ComPtr<D3D12MA::Allocator> allocator;
    hr = D3D12MA::CreateAllocator(&ma_desc, &allocator);
    if (FAILED(hr)) {
        out_error = hr_msg("D3D12MA::CreateAllocator", hr);
        return false;
    }

    out_summary.features = runtime::query_d3d12_features(factory.Get(), device.Get());

    D3D12_COMMAND_QUEUE_DESC qdesc{};
    qdesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    hr = device->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&queue));
    if (FAILED(hr)) {
        out_error = hr_msg("CreateCommandQueue", hr);
        return false;
    }

    // Load precompiled SM 6.0 DXIL shaders.
    const double t_shader_start = profiler::qpc_now_ms();
    shader::ShaderBlob scene_vs, scene_ps, up_vs, up_ps;
    const std::filesystem::path sdir(shader_dir);
    if (!shader::load_cso_file((sdir / "stress_scene.vs.cso").string(), scene_vs) ||
        !shader::load_cso_file((sdir / "stress_scene.ps.cso").string(), scene_ps) ||
        !shader::load_cso_file((sdir / "upscale_blit.vs.cso").string(), up_vs) ||
        !shader::load_cso_file((sdir / "upscale_blit.ps.cso").string(), up_ps)) {
        out_error = "Failed to load compiled HLSL .cso shaders from: " + shader_dir;
        return false;
    }
    out_summary.shader_load_ms = profiler::qpc_now_ms() - t_shader_start;

    // Root signature: [0] 8x 32-bit constants at b0, [1] SRV descriptor table (1x t0), plus static linear sampler s0.
    D3D12_DESCRIPTOR_RANGE srv_range{};
    srv_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srv_range.NumDescriptors = 1;
    srv_range.BaseShaderRegister = 0;

    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.ShaderRegister = 0;
    params[0].Constants.RegisterSpace = 0;
    params[0].Constants.Num32BitValues = 8;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable.NumDescriptorRanges = 1;
    params[1].DescriptorTable.pDescriptorRanges = &srv_range;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.ShaderRegister = 0;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_ROOT_SIGNATURE_DESC rs_desc{};
    rs_desc.NumParameters = 2;
    rs_desc.pParameters = params;
    rs_desc.NumStaticSamplers = 1;
    rs_desc.pStaticSamplers = &sampler;
    rs_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

    Microsoft::WRL::ComPtr<ID3DBlob> sig_blob, err_blob;
    hr = D3D12SerializeRootSignature(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &sig_blob, &err_blob);
    if (FAILED(hr)) {
        out_error = hr_msg("D3D12SerializeRootSignature", hr);
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_sig;
    hr = device->CreateRootSignature(0, sig_blob->GetBufferPointer(), sig_blob->GetBufferSize(), IID_PPV_ARGS(&root_sig));
    if (FAILED(hr)) {
        out_error = hr_msg("CreateRootSignature", hr);
        return false;
    }

    // Optional PSO PipelineLibrary cache to verify cold vs warm PSO timing.
    const std::string pso_cache_path = (sdir / "xbridge_pso.cache").string();
    std::vector<uint8_t> cached_lib_bytes;
    Microsoft::WRL::ComPtr<ID3D12Device1> device1;
    Microsoft::WRL::ComPtr<ID3D12PipelineLibrary> pipeline_lib;
    bool loaded_cache = false;
    if (config.use_pso_cache && SUCCEEDED(device.As(&device1))) {
        if (shader::load_binary_file(pso_cache_path, cached_lib_bytes)) {
            if (SUCCEEDED(device1->CreatePipelineLibrary(cached_lib_bytes.data(), cached_lib_bytes.size(), IID_PPV_ARGS(&pipeline_lib)))) {
                loaded_cache = true;
            }
        }
        if (!pipeline_lib) {
            device1->CreatePipelineLibrary(nullptr, 0, IID_PPV_ARGS(&pipeline_lib));
        }
    }

    const double t_pso_start = profiler::qpc_now_ms();
    auto make_pso_desc = [&](const shader::ShaderBlob& vs, const shader::ShaderBlob& ps) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
        pso.pRootSignature = root_sig.Get();
        pso.VS = { vs.bytecode.data(), vs.bytecode.size() };
        pso.PS = { ps.bytecode.data(), ps.bytecode.size() };
        pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pso.SampleMask = UINT_MAX;
        pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pso.NumRenderTargets = 1;
        pso.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        pso.SampleDesc.Count = 1;
        return pso;
    };

    const D3D12_GRAPHICS_PIPELINE_STATE_DESC scene_pso_desc = make_pso_desc(scene_vs, scene_ps);
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC up_pso_desc = make_pso_desc(up_vs, up_ps);

    Microsoft::WRL::ComPtr<ID3D12PipelineState> scene_pso, up_pso;
    bool cache_hit = false;
    if (pipeline_lib && loaded_cache) {
        HRESULT hr1 = pipeline_lib->LoadGraphicsPipeline(L"XBridge_Scene_PSO", &scene_pso_desc, IID_PPV_ARGS(&scene_pso));
        HRESULT hr2 = pipeline_lib->LoadGraphicsPipeline(L"XBridge_Upscale_PSO", &up_pso_desc, IID_PPV_ARGS(&up_pso));
        cache_hit = SUCCEEDED(hr1) && SUCCEEDED(hr2);
    }
    if (!scene_pso) {
        hr = device->CreateGraphicsPipelineState(&scene_pso_desc, IID_PPV_ARGS(&scene_pso));
        if (FAILED(hr)) { out_error = hr_msg("CreateGraphicsPipelineState(scene)", hr); return false; }
        if (pipeline_lib) pipeline_lib->StorePipeline(L"XBridge_Scene_PSO", scene_pso.Get());
    }
    if (!up_pso) {
        hr = device->CreateGraphicsPipelineState(&up_pso_desc, IID_PPV_ARGS(&up_pso));
        if (FAILED(hr)) { out_error = hr_msg("CreateGraphicsPipelineState(upscale)", hr); return false; }
        if (pipeline_lib) pipeline_lib->StorePipeline(L"XBridge_Upscale_PSO", up_pso.Get());
    }
    out_summary.pso_create_ms = profiler::qpc_now_ms() - t_pso_start;
    out_summary.pso_cache_hit = cache_hit;

    if (pipeline_lib && config.use_pso_cache && !cache_hit) {
        const SIZE_T sz = pipeline_lib->GetSerializedSize();
        if (sz > 0) {
            std::vector<uint8_t> buf(sz);
            if (SUCCEEDED(pipeline_lib->Serialize(buf.data(), sz))) {
                shader::save_binary_file(pso_cache_path, buf.data(), buf.size());
            }
        }
    }

    // Optional DirectStorage 1.4.0 NVMe-to-VRAM streaming benchmark.
    if (config.directstorage_bench_mb > 0) {
        const uint64_t byte_size = static_cast<uint64_t>(config.directstorage_bench_mb) * 1024ULL * 1024ULL;
        D3D12MA::ALLOCATION_DESC ds_ad{};
        ds_ad.HeapType = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC ds_rd{};
        ds_rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        ds_rd.Width = byte_size;
        ds_rd.Height = 1;
        ds_rd.DepthOrArraySize = 1;
        ds_rd.MipLevels = 1;
        ds_rd.SampleDesc.Count = 1;
        ds_rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

        Microsoft::WRL::ComPtr<D3D12MA::Allocation> ds_alloc;
        Microsoft::WRL::ComPtr<ID3D12Resource> ds_buf;
        hr = allocator->CreateResource(&ds_ad, &ds_rd, D3D12_RESOURCE_STATE_COMMON, nullptr, &ds_alloc, IID_PPV_ARGS(&ds_buf));
        if (FAILED(hr)) {
            out_error = hr_msg("D3D12MA CreateResource(DirectStorage)", hr);
            return false;
        }

        const std::filesystem::path tmp_asset = std::filesystem::temp_directory_path() / "xbridge_ds_bench.bin";
        {
            std::ofstream fout(tmp_asset, std::ios::binary | std::ios::trunc);
            std::vector<uint8_t> chunk(1024U * 1024U, 0x5A);
            for (uint32_t m = 0; m < config.directstorage_bench_mb; ++m) {
                fout.write(reinterpret_cast<const char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
            }
            fout.flush();
        }

        memory::DirectStorageStreamer streamer;
        if (!streamer.init(device.Get(), 12)) {
            std::filesystem::remove(tmp_asset);
            out_error = "DirectStorageStreamer::init failed.";
            return false;
        }
        memory::DirectStorageStats ds_stats{};
        std::string ds_err;
        const bool ok = streamer.stream_file_to_buffer(
            tmp_asset.string(), ds_buf.Get(), 0,
            static_cast<uint32_t>(byte_size), static_cast<uint32_t>(byte_size),
            false, ds_stats, ds_err);
        std::filesystem::remove(tmp_asset);
        if (!ok) {
            out_error = ds_err;
            return false;
        }
        out_summary.directstorage_gbps = ds_stats.effective_gbps;
        out_summary.directstorage_ms = ds_stats.elapsed_ms;
    }

    // Optional extra VRAM residency stress allocation (in 16 MB chunks via D3D12MA DEFAULT heap).
    std::vector<Microsoft::WRL::ComPtr<D3D12MA::Allocation>> vram_stress_allocs;
    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> vram_stress_res;
    if (config.extra_vram_mb > 0) {
        const uint32_t chunk_mb = 16;
        const uint32_t chunks = (config.extra_vram_mb + chunk_mb - 1) / chunk_mb;
        for (uint32_t c = 0; c < chunks; ++c) {
            D3D12MA::ALLOCATION_DESC ad{};
            ad.HeapType = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            rd.Width = static_cast<UINT64>(chunk_mb) * 1024ULL * 1024ULL;
            rd.Height = 1;
            rd.DepthOrArraySize = 1;
            rd.MipLevels = 1;
            rd.SampleDesc.Count = 1;
            rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            Microsoft::WRL::ComPtr<D3D12MA::Allocation> alloc;
            Microsoft::WRL::ComPtr<ID3D12Resource> buf;
            if (SUCCEEDED(allocator->CreateResource(&ad, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, &alloc, IID_PPV_ARGS(&buf)))) {
                vram_stress_allocs.push_back(alloc);
                vram_stress_res.push_back(buf);
            }
        }
    }

    // Descriptor heaps: RTV (kFrameCount + 3: swapchain/out, internal_rt, internal_mv), DSV (1), SRV (1).
    D3D12_DESCRIPTOR_HEAP_DESC rtv_heap_desc{};
    rtv_heap_desc.NumDescriptors = kFrameCount + 3;
    rtv_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> rtv_heap;
    hr = device->CreateDescriptorHeap(&rtv_heap_desc, IID_PPV_ARGS(&rtv_heap));
    if (FAILED(hr)) { out_error = hr_msg("CreateDescriptorHeap(RTV)", hr); return false; }
    const UINT rtv_inc = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    D3D12_DESCRIPTOR_HEAP_DESC dsv_heap_desc{};
    dsv_heap_desc.NumDescriptors = 1;
    dsv_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> dsv_heap;
    hr = device->CreateDescriptorHeap(&dsv_heap_desc, IID_PPV_ARGS(&dsv_heap));
    if (FAILED(hr)) { out_error = hr_msg("CreateDescriptorHeap(DSV)", hr); return false; }

    D3D12_DESCRIPTOR_HEAP_DESC srv_heap_desc{};
    srv_heap_desc.NumDescriptors = 1;
    srv_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srv_heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> srv_heap;
    hr = device->CreateDescriptorHeap(&srv_heap_desc, IID_PPV_ARGS(&srv_heap));
    if (FAILED(hr)) { out_error = hr_msg("CreateDescriptorHeap(SRV)", hr); return false; }

    const bool want_ffx_upscale = (config.upscaler_mode == "fsr3" || config.upscaler_mode == "fsr4");
    const bool want_ffx_fg = config.frame_gen;
    if (want_ffx_fg && !config.windowed) {
        out_error = "--frame-gen requires --windowed swapchain mode.";
        return false;
    }

#ifdef XBRIDGE_HAS_FFX
    upscaling::FfxBridge ffx_bridge;
    if (want_ffx_upscale || want_ffx_fg) {
        const std::string dll_dir = std::filesystem::path(shader_dir).parent_path().string();
        if (!ffx_bridge.load_dll(dll_dir, out_error)) {
            return false;
        }
    }
#else
    if (want_ffx_upscale || want_ffx_fg) {
        out_error = "FidelityFX SDK not compiled into this build.";
        return false;
    }
#endif

    // Swapchain (if windowed) or offscreen output target (if headless).
    HWND hwnd = nullptr;
    Microsoft::WRL::ComPtr<IDXGISwapChain4> swapchain;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, kFrameCount> output_targets;
    Microsoft::WRL::ComPtr<D3D12MA::Allocation> headless_out_alloc;
    if (config.windowed) {
        hwnd = create_render_window(config.output_width, config.output_height);
        if (!hwnd) {
            out_error = "Failed to create Win32 render window.";
            return false;
        }
        DXGI_SWAP_CHAIN_DESC1 sc_desc{};
        sc_desc.Width = config.output_width;
        sc_desc.Height = config.output_height;
        sc_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sc_desc.SampleDesc.Count = 1;
        sc_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sc_desc.BufferCount = kFrameCount;
        sc_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        sc_desc.Flags = (!want_ffx_fg && out_summary.features.tearing_supported) ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

#ifdef XBRIDGE_HAS_FFX
        if (want_ffx_fg) {
            if (!ffx_bridge.init_framegen_swapchain(hwnd, &sc_desc, factory.Get(), queue.Get(), &swapchain, out_error)) {
                DestroyWindow(hwnd);
                return false;
            }
        } else
#endif
        {
            Microsoft::WRL::ComPtr<IDXGISwapChain1> sc1;
            hr = factory->CreateSwapChainForHwnd(queue.Get(), hwnd, &sc_desc, nullptr, nullptr, &sc1);
            if (FAILED(hr)) {
                DestroyWindow(hwnd);
                out_error = hr_msg("CreateSwapChainForHwnd", hr);
                return false;
            }
            factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
            sc1.As(&swapchain);
        }

        for (uint32_t i = 0; i < kFrameCount; ++i) {
            swapchain->GetBuffer(i, IID_PPV_ARGS(&output_targets[i]));
            D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
            rtv.ptr += static_cast<SIZE_T>(i) * rtv_inc;
            device->CreateRenderTargetView(output_targets[i].Get(), nullptr, rtv);
        }
    } else {
        if (!create_render_target_texture(
                allocator.Get(), config.output_width, config.output_height,
                DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_STATE_COMMON,
                headless_out_alloc, output_targets[0])) {
            out_error = "Failed to create headless output render target.";
            return false;
        }
        D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        device->CreateRenderTargetView(output_targets[0].Get(), nullptr, rtv);
    }

    // Dynamic internal render target (+ depth & motion vectors for FSR 3.1 / FG).
    double active_scale = std::clamp(config.render_scale, 0.25, 1.0);
    uint32_t render_w = std::max(64u, static_cast<uint32_t>(std::round(config.output_width * active_scale)));
    uint32_t render_h = std::max(64u, static_cast<uint32_t>(std::round(config.output_height * active_scale)));

    Microsoft::WRL::ComPtr<D3D12MA::Allocation> internal_rt_alloc, internal_mv_alloc, internal_depth_alloc, upscaled_rt_alloc;
    Microsoft::WRL::ComPtr<ID3D12Resource> internal_rt, internal_mv, internal_depth, upscaled_rt;
    const D3D12_CPU_DESCRIPTOR_HANDLE internal_rtv = [&]() {
        auto h = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += static_cast<SIZE_T>(kFrameCount) * rtv_inc;
        return h;
    }();
    const D3D12_CPU_DESCRIPTOR_HANDLE internal_mv_rtv = [&]() {
        auto h = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += static_cast<SIZE_T>(kFrameCount + 1) * rtv_inc;
        return h;
    }();
    const D3D12_CPU_DESCRIPTOR_HANDLE internal_dsv = dsv_heap->GetCPUDescriptorHandleForHeapStart();
    const D3D12_CPU_DESCRIPTOR_HANDLE internal_srv = srv_heap->GetCPUDescriptorHandleForHeapStart();

    if (want_ffx_upscale) {
        if (!create_render_target_texture(
                allocator.Get(), config.output_width, config.output_height,
                DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                upscaled_rt_alloc, upscaled_rt, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) {
            if (hwnd) DestroyWindow(hwnd);
            out_error = "Failed to create UAV upscaled output render target.";
            return false;
        }
    }

    auto rebuild_internal_rt = [&](uint32_t w, uint32_t h) -> bool {
        internal_rt.Reset();
        internal_rt_alloc.Reset();
        internal_mv.Reset();
        internal_mv_alloc.Reset();
        internal_depth.Reset();
        internal_depth_alloc.Reset();

        if (!create_render_target_texture(
                allocator.Get(), w, h, DXGI_FORMAT_R8G8B8A8_UNORM,
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, internal_rt_alloc, internal_rt)) {
            return false;
        }
        device->CreateRenderTargetView(internal_rt.Get(), nullptr, internal_rtv);
        D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc{};
        srv_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srv_desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv_desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv_desc.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(internal_rt.Get(), &srv_desc, internal_srv);

        if (want_ffx_upscale || want_ffx_fg) {
            if (!create_render_target_texture(
                    allocator.Get(), w, h, DXGI_FORMAT_R16G16_FLOAT,
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, internal_mv_alloc, internal_mv)) {
                return false;
            }
            device->CreateRenderTargetView(internal_mv.Get(), nullptr, internal_mv_rtv);

            if (!create_depth_texture(
                    allocator.Get(), w, h, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                    internal_depth_alloc, internal_depth)) {
                return false;
            }
            device->CreateDepthStencilView(internal_depth.Get(), nullptr, internal_dsv);
        }
        return true;
    };

    if (!rebuild_internal_rt(render_w, render_h)) {
        if (hwnd) DestroyWindow(hwnd);
        out_error = "Failed to create internal scaled render target.";
        return false;
    }

#ifdef XBRIDGE_HAS_FFX
    if (want_ffx_upscale) {
        upscaling::FfxUpscalerConfig ucfg{};
        ucfg.max_render_width = config.output_width;
        ucfg.max_render_height = config.output_height;
        ucfg.output_width = config.output_width;
        ucfg.output_height = config.output_height;
        ucfg.choice = (config.upscaler_mode == "fsr4") ? upscaling::FfxUpscalerChoice::Fsr4 : upscaling::FfxUpscalerChoice::Fsr3;
        if (!ffx_bridge.init_upscaler(device.Get(), ucfg, out_summary.upscaler_version, out_error)) {
            if (hwnd) DestroyWindow(hwnd);
            return false;
        }
    }
    if (want_ffx_fg) {
        upscaling::FfxFrameGenConfig fgcfg{};
        fgcfg.max_render_width = config.output_width;
        fgcfg.max_render_height = config.output_height;
        fgcfg.display_width = config.output_width;
        fgcfg.display_height = config.output_height;
        fgcfg.backbuffer_format = DXGI_FORMAT_R8G8B8A8_UNORM;
        if (!ffx_bridge.init_framegen(device.Get(), fgcfg, out_summary.framegen_version, out_error)) {
            if (hwnd) DestroyWindow(hwnd);
            return false;
        }
    }
#endif

    // Command allocators + command list + fence.
    std::array<Microsoft::WRL::ComPtr<ID3D12CommandAllocator>, kFrameCount> allocators;
    std::array<uint64_t, kFrameCount> frame_fences{};
    for (uint32_t i = 0; i < kFrameCount; ++i) {
        hr = device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocators[i]));
        if (FAILED(hr)) {
            if (hwnd) DestroyWindow(hwnd);
            out_error = hr_msg("CreateCommandAllocator", hr);
            return false;
        }
    }

    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> cmd;
    hr = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators[0].Get(), nullptr, IID_PPV_ARGS(&cmd));
    if (FAILED(hr)) {
        if (hwnd) DestroyWindow(hwnd);
        out_error = hr_msg("CreateCommandList", hr);
        return false;
    }
    cmd->Close();

    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    hr = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    if (FAILED(hr)) {
        if (hwnd) DestroyWindow(hwnd);
        out_error = hr_msg("CreateFence", hr);
        return false;
    }
    HANDLE fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    uint64_t next_fence_value = 1;

    auto wait_for_fence = [&](uint64_t val) {
        if (val == 0 || fence->GetCompletedValue() >= val) return;
        fence->SetEventOnCompletion(val, fence_event);
        WaitForSingleObject(fence_event, INFINITE);
    };

    const bool use_compute = (config.compute_mode == "serial" || config.compute_mode == "async");
    const bool use_async_compute = (config.compute_mode == "async");

    Microsoft::WRL::ComPtr<ID3D12RootSignature> compute_rs;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> compute_pso;
    Microsoft::WRL::ComPtr<D3D12MA::Allocation> compute_buf_alloc;
    Microsoft::WRL::ComPtr<ID3D12Resource> compute_buf;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> compute_queue;
    std::array<Microsoft::WRL::ComPtr<ID3D12CommandAllocator>, kFrameCount> compute_allocators;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> compute_cmd;
    Microsoft::WRL::ComPtr<ID3D12Fence> compute_fence;
    uint64_t next_compute_fence = 1;

    if (use_compute) {
        shader::ShaderBlob cs_blob;
        if (!shader::load_cso_file((sdir / "async_compute.cs.cso").string(), cs_blob)) {
            if (hwnd) DestroyWindow(hwnd);
            out_error = "Failed to load async_compute.cs.cso";
            return false;
        }
        D3D12_ROOT_PARAMETER cparams[2]{};
        cparams[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        cparams[0].Constants.ShaderRegister = 0;
        cparams[0].Constants.Num32BitValues = 4;
        cparams[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        cparams[1].Descriptor.ShaderRegister = 0;

        D3D12_ROOT_SIGNATURE_DESC crs{};
        crs.NumParameters = 2;
        crs.pParameters = cparams;
        Microsoft::WRL::ComPtr<ID3DBlob> csig, cerr;
        if (FAILED(D3D12SerializeRootSignature(&crs, D3D_ROOT_SIGNATURE_VERSION_1, &csig, &cerr)) ||
            FAILED(device->CreateRootSignature(0, csig->GetBufferPointer(), csig->GetBufferSize(), IID_PPV_ARGS(&compute_rs)))) {
            if (hwnd) DestroyWindow(hwnd);
            out_error = "Failed to create compute root signature.";
            return false;
        }

        D3D12_COMPUTE_PIPELINE_STATE_DESC cpso{};
        cpso.pRootSignature = compute_rs.Get();
        cpso.CS = { cs_blob.bytecode.data(), cs_blob.bytecode.size() };
        if (FAILED(device->CreateComputePipelineState(&cpso, IID_PPV_ARGS(&compute_pso)))) {
            if (hwnd) DestroyWindow(hwnd);
            out_error = "Failed to create compute PSO.";
            return false;
        }

        D3D12MA::ALLOCATION_DESC cad{};
        cad.HeapType = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC crd{};
        crd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        crd.Width = 65536ULL * 16ULL; // 1 MB float4 buffer
        crd.Height = 1;
        crd.DepthOrArraySize = 1;
        crd.MipLevels = 1;
        crd.SampleDesc.Count = 1;
        crd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        crd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (FAILED(allocator->CreateResource(&cad, &crd, D3D12_RESOURCE_STATE_COMMON, nullptr, &compute_buf_alloc, IID_PPV_ARGS(&compute_buf)))) {
            if (hwnd) DestroyWindow(hwnd);
            out_error = "Failed to allocate compute UAV buffer.";
            return false;
        }

        if (use_async_compute) {
            D3D12_COMMAND_QUEUE_DESC cqd{};
            cqd.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
            if (FAILED(device->CreateCommandQueue(&cqd, IID_PPV_ARGS(&compute_queue))) ||
                FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&compute_fence)))) {
                if (hwnd) DestroyWindow(hwnd);
                out_error = "Failed to create async compute queue/fence.";
                return false;
            }
            for (uint32_t i = 0; i < kFrameCount; ++i) {
                device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE, IID_PPV_ARGS(&compute_allocators[i]));
            }
            device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, compute_allocators[0].Get(), nullptr, IID_PPV_ARGS(&compute_cmd));
            compute_cmd->Close();
        }
    }

    memory::VramBudgetController vram_ctrl{};
    adaptive::AdaptiveQualityController drs_ctrl({}, active_scale);
    profiler::TelemetryCollector telemetry;
    telemetry.reserve(config.frames);

    // Variable Rate Shading (VRS Tier 1/2) setup
    D3D12_SHADING_RATE vrs_rate = D3D12_SHADING_RATE_1X1;
    if (out_summary.features.variable_shading_rate_tier >= 1) {
        if (config.vrs_rate == "1x2") vrs_rate = D3D12_SHADING_RATE_1X2;
        else if (config.vrs_rate == "2x1") vrs_rate = D3D12_SHADING_RATE_2X1;
        else if (config.vrs_rate == "2x2") vrs_rate = D3D12_SHADING_RATE_2X2;
    }
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList5> cmd5;
    cmd.As(&cmd5);

    // GPU-driven ExecuteIndirect multi-draw batching setup
    struct IndirectDrawCommand {
        DrawConstants constants;
        D3D12_DRAW_ARGUMENTS draw;
    };
    static_assert(sizeof(IndirectDrawCommand) == 48, "Expected 48-byte indirect draw entry");

    Microsoft::WRL::ComPtr<ID3D12CommandSignature> cmd_sig;
    Microsoft::WRL::ComPtr<D3D12MA::Allocation> indirect_alloc;
    Microsoft::WRL::ComPtr<ID3D12Resource> indirect_buf;
    if (config.use_indirect_draws && config.draw_calls > 0) {
        D3D12_INDIRECT_ARGUMENT_DESC args[2]{};
        args[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
        args[0].Constant.RootParameterIndex = 0;
        args[0].Constant.DestOffsetIn32BitValues = 0;
        args[0].Constant.Num32BitValuesToSet = 8;
        args[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;

        D3D12_COMMAND_SIGNATURE_DESC sig_desc{};
        sig_desc.ByteStride = sizeof(IndirectDrawCommand);
        sig_desc.NumArgumentDescs = 2;
        sig_desc.pArgumentDescs = args;
        if (FAILED(device->CreateCommandSignature(&sig_desc, root_sig.Get(), IID_PPV_ARGS(&cmd_sig)))) {
            if (hwnd) DestroyWindow(hwnd);
            out_error = "CreateCommandSignature failed for ExecuteIndirect.";
            return false;
        }

        const uint64_t buf_bytes = static_cast<uint64_t>(config.draw_calls) * sizeof(IndirectDrawCommand);
        D3D12MA::ALLOCATION_DESC ad{};
        ad.HeapType = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = buf_bytes;
        rd.Height = 1;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(allocator->CreateResource(&ad, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, &indirect_alloc, IID_PPV_ARGS(&indirect_buf)))) {
            if (hwnd) DestroyWindow(hwnd);
            out_error = "Failed to allocate ExecuteIndirect buffer.";
            return false;
        }

        memory::UploadRingBuffer upload_ring;
        if (!upload_ring.init(allocator.Get(), std::max<uint64_t>(buf_bytes + 4096, 1024ULL * 1024ULL))) {
            if (hwnd) DestroyWindow(hwnd);
            out_error = "Failed to initialize UploadRingBuffer for ExecuteIndirect.";
            return false;
        }

        const uint64_t init_fence = next_fence_value++;
        auto slice = upload_ring.allocate(buf_bytes, 256, init_fence);
        if (!slice.valid()) {
            if (hwnd) DestroyWindow(hwnd);
            out_error = "UploadRingBuffer allocation failed for ExecuteIndirect.";
            return false;
        }

        auto* cmds_ptr = reinterpret_cast<IndirectDrawCommand*>(slice.cpu_ptr);
        for (uint32_t d = 0; d < config.draw_calls; ++d) {
            cmds_ptr[d].constants.time_sec = 0.25f;
            cmds_ptr[d].constants.draw_index = d;
            cmds_ptr[d].constants.total_draws = config.draw_calls;
            cmds_ptr[d].constants.alu_iterations = config.alu_iterations;
            cmds_ptr[d].constants.render_width = static_cast<float>(render_w);
            cmds_ptr[d].constants.render_height = static_cast<float>(render_h);
            cmds_ptr[d].constants.sharpness = 0.35f;
            cmds_ptr[d].constants.reserved = 0.0f;
            cmds_ptr[d].draw = { 6, 1, 0, 0 };
        }

        allocators[0]->Reset();
        cmd->Reset(allocators[0].Get(), nullptr);
        cmd->CopyBufferRegion(indirect_buf.Get(), 0, slice.resource, slice.offset, buf_bytes);
        transition_resource(cmd.Get(), indirect_buf.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        cmd->Close();
        ID3D12CommandList* init_lists[] = { cmd.Get() };
        queue->ExecuteCommandLists(1, init_lists);
        queue->Signal(fence.Get(), init_fence);
        wait_for_fence(init_fence);
        upload_ring.reclaim_completed(init_fence);
    }

    double peak_local_vram_mb = 0.0;
    double last_local_budget_mb = 0.0;
    double peak_process_ram_mb = 0.0;
    double last_frame_ms = 16.667;

    const uint32_t total_iterations = config.warmup_frames + config.frames;
    double bench_start_ms = 0.0;

    for (uint32_t f = 0; f < total_iterations; ++f) {
        if (hwnd) {
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }

        if (f == config.warmup_frames) {
            bench_start_ms = profiler::qpc_now_ms();
        }
        const double frame_t0 = profiler::qpc_now_ms();

        const uint32_t slot = config.windowed ? swapchain->GetCurrentBackBufferIndex() : (f % kFrameCount);
        const double wait_t0 = profiler::qpc_now_ms();
        wait_for_fence(frame_fences[slot]);
        const double gpu_wait_ms = profiler::qpc_now_ms() - wait_t0;

        const uint32_t target_w = std::max(64u, static_cast<uint32_t>(std::round(config.output_width * active_scale)));
        const uint32_t target_h = std::max(64u, static_cast<uint32_t>(std::round(config.output_height * active_scale)));
        if (target_w != render_w || target_h != render_h) {
            // Drain GPU before reallocating shared internal RT.
            for (uint32_t i = 0; i < kFrameCount; ++i) wait_for_fence(frame_fences[i]);
            render_w = target_w;
            render_h = target_h;
            if (!rebuild_internal_rt(render_w, render_h)) {
                out_error = "Failed to resize dynamic internal render target.";
                break;
            }
        }

        const double record_t0 = profiler::qpc_now_ms();
        allocators[slot]->Reset();
        cmd->Reset(allocators[slot].Get(), scene_pso.Get());

        // Pass 1: Render scene at internal resolution (render_w x render_h).
        transition_resource(cmd.Get(), internal_rt.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        D3D12_VIEWPORT vp1{ 0.0f, 0.0f, static_cast<float>(render_w), static_cast<float>(render_h), 0.0f, 1.0f };
        D3D12_RECT sc1{ 0, 0, static_cast<LONG>(render_w), static_cast<LONG>(render_h) };
        cmd->RSSetViewports(1, &vp1);
        cmd->RSSetScissorRects(1, &sc1);
        cmd->OMSetRenderTargets(1, &internal_rtv, FALSE, nullptr);
        const float clear_col[4] = { 0.04f, 0.05f, 0.08f, 1.0f };
        cmd->ClearRenderTargetView(internal_rtv, clear_col, 0, nullptr);

        cmd->SetGraphicsRootSignature(root_sig.Get());
        cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

        if (cmd5 && vrs_rate != D3D12_SHADING_RATE_1X1) {
            cmd5->RSSetShadingRate(vrs_rate, nullptr);
        }

        DrawConstants dc{};
        dc.time_sec = static_cast<float>(f) * (1.0f / 60.0f);
        dc.total_draws = config.draw_calls;
        dc.alu_iterations = config.alu_iterations;
        dc.render_width = static_cast<float>(render_w);
        dc.render_height = static_cast<float>(render_h);
        dc.sharpness = 0.35f;

        if (config.use_indirect_draws && cmd_sig && indirect_buf) {
            cmd->ExecuteIndirect(cmd_sig.Get(), config.draw_calls, indirect_buf.Get(), 0, nullptr, 0);
        } else {
            for (uint32_t d = 0; d < config.draw_calls; ++d) {
                dc.draw_index = d;
                cmd->SetGraphicsRoot32BitConstants(0, 8, &dc, 0);
                cmd->DrawInstanced(6, 1, 0, 0);
            }
        }

        if (cmd5 && vrs_rate != D3D12_SHADING_RATE_1X1) {
            cmd5->RSSetShadingRate(D3D12_SHADING_RATE_1X1, nullptr);
        }

        transition_resource(cmd.Get(), internal_rt.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

        if (want_ffx_upscale || want_ffx_fg) {
            transition_resource(cmd.Get(), internal_mv.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
            const float zero_mv[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            cmd->ClearRenderTargetView(internal_mv_rtv, zero_mv, 0, nullptr);
            transition_resource(cmd.Get(), internal_mv.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

            transition_resource(cmd.Get(), internal_depth.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
            cmd->ClearDepthStencilView(internal_dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
            transition_resource(cmd.Get(), internal_depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }

        // Pass 2: FidelityFX FSR 3.1/4 Upscale OR Contrast-Adaptive Sharpen to 1080p output target.
        const uint32_t out_idx = config.windowed ? slot : 0;
        ID3D12Resource* out_res = output_targets[out_idx].Get();
        const D3D12_RESOURCE_STATES out_initial = config.windowed ? D3D12_RESOURCE_STATE_PRESENT : D3D12_RESOURCE_STATE_COMMON;

#ifdef XBRIDGE_HAS_FFX
        if (want_ffx_upscale) {
            transition_resource(cmd.Get(), internal_rt.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            if (!ffx_bridge.dispatch_upscale(
                    cmd.Get(), internal_rt.Get(), internal_depth.Get(), internal_mv.Get(), upscaled_rt.Get(),
                    render_w, render_h, config.output_width, config.output_height,
                    static_cast<float>(last_frame_ms), 0.35f, f == 0, f)) {
                out_error = "ffx_bridge.dispatch_upscale failed.";
                break;
            }
            transition_resource(cmd.Get(), internal_rt.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            transition_resource(cmd.Get(), upscaled_rt.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
            transition_resource(cmd.Get(), out_res, out_initial, D3D12_RESOURCE_STATE_COPY_DEST);
            cmd->CopyResource(out_res, upscaled_rt.Get());
            transition_resource(cmd.Get(), out_res, D3D12_RESOURCE_STATE_COPY_DEST, out_initial);
            transition_resource(cmd.Get(), upscaled_rt.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        } else
#endif
        {
            transition_resource(cmd.Get(), out_res, out_initial, D3D12_RESOURCE_STATE_RENDER_TARGET);

            D3D12_CPU_DESCRIPTOR_HANDLE out_rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
            out_rtv.ptr += static_cast<SIZE_T>(out_idx) * rtv_inc;
            D3D12_VIEWPORT vp2{ 0.0f, 0.0f, static_cast<float>(config.output_width), static_cast<float>(config.output_height), 0.0f, 1.0f };
            D3D12_RECT sc2{ 0, 0, static_cast<LONG>(config.output_width), static_cast<LONG>(config.output_height) };
            cmd->RSSetViewports(1, &vp2);
            cmd->RSSetScissorRects(1, &sc2);
            cmd->OMSetRenderTargets(1, &out_rtv, FALSE, nullptr);

            cmd->SetPipelineState(up_pso.Get());
            ID3D12DescriptorHeap* heaps[] = { srv_heap.Get() };
            cmd->SetDescriptorHeaps(1, heaps);
            cmd->SetGraphicsRoot32BitConstants(0, 8, &dc, 0);
            cmd->SetGraphicsRootDescriptorTable(1, srv_heap->GetGPUDescriptorHandleForHeapStart());
            cmd->DrawInstanced(3, 1, 0, 0);

            transition_resource(cmd.Get(), out_res, D3D12_RESOURCE_STATE_RENDER_TARGET, out_initial);
        }

#ifdef XBRIDGE_HAS_FFX
        if (want_ffx_fg) {
            if (!ffx_bridge.configure_and_prepare_framegen(
                    swapchain.Get(), cmd.Get(), internal_depth.Get(), internal_mv.Get(),
                    render_w, render_h, static_cast<float>(last_frame_ms),
                    static_cast<uint64_t>(f) + 1ULL, true, f == 0)) {
                out_error = "ffx_bridge.configure_and_prepare_framegen failed.";
                break;
            }
        }
#endif

        if (use_compute && !use_async_compute) {
            struct ComputeConsts {
                float time_sec;
                uint32_t count;
                uint32_t iters;
                uint32_t reserved;
            } cc{ static_cast<float>(f) * (1.0f / 60.0f), 65536u, config.compute_iterations, 0u };
            cmd->SetComputeRootSignature(compute_rs.Get());
            cmd->SetPipelineState(compute_pso.Get());
            cmd->SetComputeRoot32BitConstants(0, 4, &cc, 0);
            cmd->SetComputeRootUnorderedAccessView(1, compute_buf->GetGPUVirtualAddress());
            cmd->Dispatch(1024, 1, 1);
        }

        cmd->Close();
        const double cpu_record_ms = profiler::qpc_now_ms() - record_t0;

        if (use_async_compute) {
            struct ComputeConsts {
                float time_sec;
                uint32_t count;
                uint32_t iters;
                uint32_t reserved;
            } cc{ static_cast<float>(f) * (1.0f / 60.0f), 65536u, config.compute_iterations, 0u };
            compute_allocators[slot]->Reset();
            compute_cmd->Reset(compute_allocators[slot].Get(), compute_pso.Get());
            compute_cmd->SetComputeRootSignature(compute_rs.Get());
            compute_cmd->SetComputeRoot32BitConstants(0, 4, &cc, 0);
            compute_cmd->SetComputeRootUnorderedAccessView(1, compute_buf->GetGPUVirtualAddress());
            compute_cmd->Dispatch(1024, 1, 1);
            compute_cmd->Close();

            ID3D12CommandList* clists[] = { compute_cmd.Get() };
            compute_queue->ExecuteCommandLists(1, clists);
            const uint64_t csig = next_compute_fence++;
            compute_queue->Signal(compute_fence.Get(), csig);

            ID3D12CommandList* lists[] = { cmd.Get() };
            queue->ExecuteCommandLists(1, lists);
            queue->Wait(compute_fence.Get(), csig);
        } else {
            ID3D12CommandList* lists[] = { cmd.Get() };
            queue->ExecuteCommandLists(1, lists);
        }

        if (config.windowed) {
            const UINT present_flags = (!want_ffx_fg && out_summary.features.tearing_supported) ? DXGI_PRESENT_ALLOW_TEARING : 0;
            swapchain->Present(0, present_flags);
        }

        const uint64_t signal_val = next_fence_value++;
        queue->Signal(fence.Get(), signal_val);
        frame_fences[slot] = signal_val;

        if (!config.windowed) {
            // In headless benchmark mode, synchronize GPU completion per frame to measure true per-frame GPU+CPU execution latency.
            wait_for_fence(signal_val);
        }

        const double frame_ms = profiler::qpc_now_ms() - frame_t0;
        last_frame_ms = frame_ms;

        // Query memory & feed adaptive controller every frame (or sampled).
        const MemorySnapshot mem = runtime::query_adapter_memory(adapter.Get());
        const auto budget_st = vram_ctrl.evaluate(mem.local_budget_mb, mem.local_usage_mb);

        if (config.adaptive_drs) {
            active_scale = drs_ctrl.update(frame_ms, budget_st.pressure);
        }

        if (f >= config.warmup_frames) {
            peak_local_vram_mb = std::max(peak_local_vram_mb, mem.local_usage_mb);
            last_local_budget_mb = mem.local_budget_mb;
            peak_process_ram_mb = std::max(peak_process_ram_mb, mem.process_working_set_mb);

            FrameSample sample{};
            sample.frame_index = f - config.warmup_frames;
            sample.frame_ms = frame_ms;
            sample.cpu_record_ms = cpu_record_ms;
            sample.gpu_wait_ms = gpu_wait_ms;
            sample.render_scale = active_scale;
            sample.draw_calls = config.draw_calls;
            sample.local_vram_mb = mem.local_usage_mb;
            telemetry.record_frame(sample);
        }
    }

    for (uint32_t i = 0; i < kFrameCount; ++i) {
        wait_for_fence(frame_fences[i]);
    }
    const double total_elapsed_ms = profiler::qpc_now_ms() - bench_start_ms;

    CloseHandle(fence_event);
#ifdef XBRIDGE_HAS_FFX
    if (want_ffx_fg) {
        ffx_bridge.destroy_framegen(swapchain.Get());
    }
    if (want_ffx_upscale) {
        ffx_bridge.destroy_upscaler();
    }
#endif
    if (hwnd) {
        DestroyWindow(hwnd);
    }

    const auto metrics = telemetry.compute_metrics();
    out_summary.render_width = render_w;
    out_summary.render_height = render_h;
    out_summary.final_render_scale = active_scale;
    out_summary.measured_frames = metrics.count;
    out_summary.total_elapsed_sec = total_elapsed_ms / 1000.0;
    out_summary.avg_rendered_fps = metrics.avg_rendered_fps;
    out_summary.one_percent_low_fps = metrics.one_percent_low_fps;
    out_summary.avg_frame_ms = metrics.avg_frame_ms;
    out_summary.min_frame_ms = metrics.min_frame_ms;
    out_summary.max_frame_ms = metrics.max_frame_ms;
    out_summary.p95_frame_ms = metrics.p95_frame_ms;
    out_summary.p99_frame_ms = metrics.p99_frame_ms;
    out_summary.peak_local_vram_mb = peak_local_vram_mb;
    out_summary.local_vram_budget_mb = last_local_budget_mb;
    out_summary.peak_process_ram_mb = peak_process_ram_mb;
    out_summary.frame_generation_active = want_ffx_fg;
    // Do not extrapolate displayed FPS when FG is active; measure empirically via PresentMon ETW.
    out_summary.avg_displayed_fps = want_ffx_fg ? 0.0 : metrics.avg_rendered_fps;
    if (!want_ffx_upscale) {
        out_summary.upscaler_version = "CAS";
    }

    if (!config.output_json_path.empty()) {
        profiler::write_summary_json(config.output_json_path, out_summary);
    }
    if (!config.output_csv_path.empty()) {
        profiler::write_samples_csv(config.output_csv_path, telemetry.samples());
    }
    return out_error.empty();
}

} // namespace xbridge::renderer
