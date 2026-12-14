#include "renderer/dx12_context.hpp"

#include "adaptive/controller.hpp"
#include "memory/vram_budget.hpp"
#include "profiler/telemetry.hpp"
#include "runtime/capability_probe.hpp"
#include "shader/shader_cache.hpp"

#include <D3D12MemAlloc.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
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
    Microsoft::WRL::ComPtr<ID3D12Resource>& out_res) {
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
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

    D3D12_CLEAR_VALUE clear{};
    clear.Format = format;
    clear.Color[0] = 0.04f;
    clear.Color[1] = 0.05f;
    clear.Color[2] = 0.08f;
    clear.Color[3] = 1.0f;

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

    // Descriptor heaps: RTV (up to kFrameCount + 2) and SRV (1).
    D3D12_DESCRIPTOR_HEAP_DESC rtv_heap_desc{};
    rtv_heap_desc.NumDescriptors = kFrameCount + 2;
    rtv_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> rtv_heap;
    hr = device->CreateDescriptorHeap(&rtv_heap_desc, IID_PPV_ARGS(&rtv_heap));
    if (FAILED(hr)) { out_error = hr_msg("CreateDescriptorHeap(RTV)", hr); return false; }
    const UINT rtv_inc = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    D3D12_DESCRIPTOR_HEAP_DESC srv_heap_desc{};
    srv_heap_desc.NumDescriptors = 1;
    srv_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srv_heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> srv_heap;
    hr = device->CreateDescriptorHeap(&srv_heap_desc, IID_PPV_ARGS(&srv_heap));
    if (FAILED(hr)) { out_error = hr_msg("CreateDescriptorHeap(SRV)", hr); return false; }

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
        sc_desc.Flags = out_summary.features.tearing_supported ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

        Microsoft::WRL::ComPtr<IDXGISwapChain1> sc1;
        hr = factory->CreateSwapChainForHwnd(queue.Get(), hwnd, &sc_desc, nullptr, nullptr, &sc1);
        if (FAILED(hr)) {
            DestroyWindow(hwnd);
            out_error = hr_msg("CreateSwapChainForHwnd", hr);
            return false;
        }
        factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
        sc1.As(&swapchain);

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

    // Dynamic internal render target (resized when render_scale changes).
    double active_scale = std::clamp(config.render_scale, 0.25, 1.0);
    uint32_t render_w = std::max(64u, static_cast<uint32_t>(std::round(config.output_width * active_scale)));
    uint32_t render_h = std::max(64u, static_cast<uint32_t>(std::round(config.output_height * active_scale)));

    Microsoft::WRL::ComPtr<D3D12MA::Allocation> internal_rt_alloc;
    Microsoft::WRL::ComPtr<ID3D12Resource> internal_rt;
    const D3D12_CPU_DESCRIPTOR_HANDLE internal_rtv = [&]() {
        auto h = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += static_cast<SIZE_T>(kFrameCount) * rtv_inc;
        return h;
    }();
    const D3D12_CPU_DESCRIPTOR_HANDLE internal_srv = srv_heap->GetCPUDescriptorHandleForHeapStart();

    auto rebuild_internal_rt = [&](uint32_t w, uint32_t h) -> bool {
        internal_rt.Reset();
        internal_rt_alloc.Reset();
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
        return true;
    };

    if (!rebuild_internal_rt(render_w, render_h)) {
        if (hwnd) DestroyWindow(hwnd);
        out_error = "Failed to create internal scaled render target.";
        return false;
    }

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

    memory::VramBudgetController vram_ctrl{};
    adaptive::AdaptiveQualityController drs_ctrl({}, active_scale);
    profiler::TelemetryCollector telemetry;
    telemetry.reserve(config.frames);

    double peak_local_vram_mb = 0.0;
    double last_local_budget_mb = 0.0;
    double peak_process_ram_mb = 0.0;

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

        DrawConstants dc{};
        dc.time_sec = static_cast<float>(f) * (1.0f / 60.0f);
        dc.total_draws = config.draw_calls;
        dc.alu_iterations = config.alu_iterations;
        dc.render_width = static_cast<float>(render_w);
        dc.render_height = static_cast<float>(render_h);
        dc.sharpness = 0.35f;

        for (uint32_t d = 0; d < config.draw_calls; ++d) {
            dc.draw_index = d;
            cmd->SetGraphicsRoot32BitConstants(0, 8, &dc, 0);
            cmd->DrawInstanced(6, 1, 0, 0);
        }

        transition_resource(cmd.Get(), internal_rt.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

        // Pass 2: Upscale / Contrast-Adaptive Sharpen to 1080p output target.
        const uint32_t out_idx = config.windowed ? slot : 0;
        ID3D12Resource* out_res = output_targets[out_idx].Get();
        const D3D12_RESOURCE_STATES out_initial = config.windowed ? D3D12_RESOURCE_STATE_PRESENT : D3D12_RESOURCE_STATE_COMMON;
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
        cmd->Close();
        const double cpu_record_ms = profiler::qpc_now_ms() - record_t0;

        ID3D12CommandList* lists[] = { cmd.Get() };
        queue->ExecuteCommandLists(1, lists);

        if (config.windowed) {
            const UINT present_flags = out_summary.features.tearing_supported ? DXGI_PRESENT_ALLOW_TEARING : 0;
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
    out_summary.frame_generation_active = false;
    out_summary.avg_displayed_fps = metrics.avg_rendered_fps;

    if (!config.output_json_path.empty()) {
        profiler::write_summary_json(config.output_json_path, out_summary);
    }
    if (!config.output_csv_path.empty()) {
        profiler::write_samples_csv(config.output_csv_path, telemetry.samples());
    }
    return out_error.empty();
}

} // namespace xbridge::renderer
