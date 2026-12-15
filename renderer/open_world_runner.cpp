#include "renderer/open_world_runner.hpp"

#include "adaptive/controller.hpp"
#include "adaptive/predictive_controller.hpp"
#include "memory/direct_storage_streamer.hpp"
#include "memory/residency_manager.hpp"
#include "memory/transient_allocator.hpp"
#include "memory/upload_ring.hpp"
#include "memory/vram_budget.hpp"
#include "profiler/amd_adl_telemetry.hpp"
#include "profiler/telemetry.hpp"
#include "runtime/capability_probe.hpp"
#include "shader/shader_cache.hpp"
#include "upscaling/ffx_bridge.hpp"

#include <D3D12MemAlloc.h>
#include <DirectXMath.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

using Microsoft::WRL::ComPtr;
using namespace DirectX;

namespace xbridge::renderer {
namespace {

constexpr UINT kMaxDescriptors = 128;

// Descriptor heap slot layout (shader-visible CBV_SRV_UAV heap)
enum DescSlot : UINT {
    SlotCullSrvInstances = 0,
    SlotCullUavVisible = 1,
    SlotCullUavCmds = 2,
    SlotCullUavCount = 3,

    SlotSriSrvColor = 4,
    SlotSriSrvMv = 5,
    SlotSriUavOut = 6,

    SlotDxrSrvTlas = 7,
    SlotDxrSrvDepth = 8,
    SlotDxrUavShadow = 9,

    SlotSceneSrvVisible = 10,
    SlotSceneSrvTexArray = 11,
    SlotSceneSrvDxrShadow = 12,
    SlotSceneUavFeedback = 13,

    SlotCasSrvColor = 14,

    SlotAsyncUavBuf = 15,
};

struct Vertex {
    float pos[3];
    float normal[3];
    float uv[2];
};

struct alignas(16) InstanceInputGpu {
    float base_pos[3];
    float scale_y;
    float extents[3];
    uint32_t kind;
    uint32_t tex_slot;
    float speed;
    float lane_phase;
    float reserved;
};

struct alignas(16) VisibleInstanceGpu {
    float cur_pos[3];
    float scale_y;
    float prev_pos[3];
    uint32_t kind;
    float extents[3];
    uint32_t tex_slot;
};

struct IndirectDrawCmdGpu {
    uint32_t start_instance;
    uint32_t index_count;
    uint32_t instance_count;
    uint32_t start_index;
    int32_t base_vertex;
    uint32_t start_instance_loc;
};

struct alignas(16) CullConstantsGpu {
    XMFLOAT4 planes[6];
    XMFLOAT3 camera_pos;
    float time;
    float prev_time;
    uint32_t instance_count;
    uint32_t index_count_per_instance;
    uint32_t enable_frustum_cull;
};

struct alignas(16) DxrConstantsGpu {
    XMFLOAT4X4 inv_view_proj;
    XMFLOAT3 sun_dir;
    uint32_t width;
    uint32_t height;
    float bias;
    float pad[2];
};

struct alignas(16) SceneConstantsGpu {
    XMFLOAT4X4 view_proj;
    XMFLOAT4X4 prev_view_proj;
    XMFLOAT4 light_pos[8];
    XMFLOAT4 light_color[8];
    XMFLOAT3 camera_pos;
    float time;
    XMFLOAT3 sun_dir;
    float mip_bias;
    uint32_t use_dxr_shadows;
    uint32_t use_sampler_feedback;
    uint32_t num_tex_slices;
    uint32_t alu_iterations;
};

struct StreamingChunkMeta {
    uint64_t offset = 0;
    uint32_t file_bytes = 0;
    uint32_t uncompressed_bytes = 0;
};

struct BenchWindow {
    HWND hwnd = nullptr;
    ATOM atom = 0;

    static LRESULT CALLBACK wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_DESTROY) {
            return 0;
        }
        return DefWindowProcW(h, msg, wp, lp);
    }

    bool create(uint32_t w, uint32_t h) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = wnd_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"M4STXBridgeOpenWorldClass";
        atom = RegisterClassExW(&wc);
        RECT rc{ 0, 0, static_cast<LONG>(w), static_cast<LONG>(h) };
        AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
        hwnd = CreateWindowExW(
            0, wc.lpszClassName, L"M4ST XBridge Open-World Benchmark",
            WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
            rc.right - rc.left, rc.bottom - rc.top,
            nullptr, nullptr, wc.hInstance, nullptr);
        if (!hwnd) {
            return false;
        }
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        UpdateWindow(hwnd);
        return true;
    }

    void pump() const {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    ~BenchWindow() {
        if (hwnd) {
            DestroyWindow(hwnd);
            hwnd = nullptr;
        }
        if (atom) {
            UnregisterClassW(L"M4STXBridgeOpenWorldClass", GetModuleHandleW(nullptr));
        }
    }
};

inline void transition_barrier(
    ID3D12GraphicsCommandList* cmd,
    ID3D12Resource* res,
    D3D12_RESOURCE_STATES& cur_state,
    D3D12_RESOURCE_STATES next_state) {
    if (!res || cur_state == next_state) {
        return;
    }
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = cur_state;
    b.Transition.StateAfter = next_state;
    cmd->ResourceBarrier(1, &b);
    cur_state = next_state;
}

inline void uav_barrier(ID3D12GraphicsCommandList* cmd, ID3D12Resource* res) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = res;
    cmd->ResourceBarrier(1, &b);
}

bool create_buffer(
    D3D12MA::Allocator* allocator,
    uint64_t bytes,
    D3D12_HEAP_TYPE heap_type,
    D3D12_RESOURCE_FLAGS flags,
    D3D12_RESOURCE_STATES initial_state,
    ComPtr<D3D12MA::Allocation>& out_alloc,
    ComPtr<ID3D12Resource>& out_res) {
    D3D12MA::ALLOCATION_DESC ad{};
    ad.HeapType = heap_type;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = bytes;
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = flags;
    return SUCCEEDED(allocator->CreateResource(&ad, &rd, initial_state, nullptr, &out_alloc, IID_PPV_ARGS(&out_res)));
}

D3D12_RESOURCE_DESC make_tex2d_desc(
    uint32_t w,
    uint32_t h,
    DXGI_FORMAT fmt,
    D3D12_RESOURCE_FLAGS flags,
    uint16_t array_size = 1,
    uint16_t mips = 1) {
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w;
    rd.Height = h;
    rd.DepthOrArraySize = array_size;
    rd.MipLevels = mips;
    rd.Format = fmt;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    rd.Flags = flags;
    return rd;
}

bool create_tex2d(
    D3D12MA::Allocator* allocator,
    const D3D12_RESOURCE_DESC& rd,
    D3D12_RESOURCE_STATES initial_state,
    const D3D12_CLEAR_VALUE* clear_val,
    ComPtr<D3D12MA::Allocation>& out_alloc,
    ComPtr<ID3D12Resource>& out_res) {
    D3D12MA::ALLOCATION_DESC ad{};
    ad.HeapType = D3D12_HEAP_TYPE_DEFAULT;
    return SUCCEEDED(allocator->CreateResource(&ad, &rd, initial_state, clear_val, &out_alloc, IID_PPV_ARGS(&out_res)));
}

void build_unit_cube(std::vector<Vertex>& verts, std::vector<uint16_t>& indices) {
    verts = {
        // Front (+Z)
        {{-0.5f, -0.5f,  0.5f}, { 0,  0,  1}, {0, 1}},
        {{ 0.5f, -0.5f,  0.5f}, { 0,  0,  1}, {1, 1}},
        {{ 0.5f,  0.5f,  0.5f}, { 0,  0,  1}, {1, 0}},
        {{-0.5f,  0.5f,  0.5f}, { 0,  0,  1}, {0, 0}},
        // Back (-Z)
        {{ 0.5f, -0.5f, -0.5f}, { 0,  0, -1}, {0, 1}},
        {{-0.5f, -0.5f, -0.5f}, { 0,  0, -1}, {1, 1}},
        {{-0.5f,  0.5f, -0.5f}, { 0,  0, -1}, {1, 0}},
        {{ 0.5f,  0.5f, -0.5f}, { 0,  0, -1}, {0, 0}},
        // Left (-X)
        {{-0.5f, -0.5f, -0.5f}, {-1,  0,  0}, {0, 1}},
        {{-0.5f, -0.5f,  0.5f}, {-1,  0,  0}, {1, 1}},
        {{-0.5f,  0.5f,  0.5f}, {-1,  0,  0}, {1, 0}},
        {{-0.5f,  0.5f, -0.5f}, {-1,  0,  0}, {0, 0}},
        // Right (+X)
        {{ 0.5f, -0.5f,  0.5f}, { 1,  0,  0}, {0, 1}},
        {{ 0.5f, -0.5f, -0.5f}, { 1,  0,  0}, {1, 1}},
        {{ 0.5f,  0.5f, -0.5f}, { 1,  0,  0}, {1, 0}},
        {{ 0.5f,  0.5f,  0.5f}, { 1,  0,  0}, {0, 0}},
        // Top (+Y)
        {{-0.5f,  0.5f,  0.5f}, { 0,  1,  0}, {0, 1}},
        {{ 0.5f,  0.5f,  0.5f}, { 0,  1,  0}, {1, 1}},
        {{ 0.5f,  0.5f, -0.5f}, { 0,  1,  0}, {1, 0}},
        {{-0.5f,  0.5f, -0.5f}, { 0,  1,  0}, {0, 0}},
        // Bottom (-Y)
        {{-0.5f, -0.5f, -0.5f}, { 0, -1,  0}, {0, 1}},
        {{ 0.5f, -0.5f, -0.5f}, { 0, -1,  0}, {1, 1}},
        {{ 0.5f, -0.5f,  0.5f}, { 0, -1,  0}, {1, 0}},
        {{-0.5f, -0.5f,  0.5f}, { 0, -1,  0}, {0, 0}},
    };
    indices.clear();
    for (uint16_t f = 0; f < 6; ++f) {
        const uint16_t b = static_cast<uint16_t>(f * 4);
        indices.push_back(b + 0);
        indices.push_back(b + 1);
        indices.push_back(b + 2);
        indices.push_back(b + 0);
        indices.push_back(b + 2);
        indices.push_back(b + 3);
    }
}

std::vector<InstanceInputGpu> build_city_instances(uint32_t total_count) {
    total_count = std::max<uint32_t>(total_count, 64);
    std::vector<InstanceInputGpu> out(total_count);

    // Instance 0: dark asphalt city slab
    out[0] = { { 0.0f, -0.25f, 0.0f }, 0.25f, { 280.0f, 0.25f, 280.0f }, 0u, 0u, 0.0f, 0.0f, 0.0f };

    const uint32_t buildings_end = std::min<uint32_t>(total_count, 1 + (total_count * 45) / 100);
    const uint32_t vehicles_end = std::min<uint32_t>(total_count, buildings_end + (total_count * 30) / 100);

    for (uint32_t i = 1; i < buildings_end; ++i) {
        const uint32_t b = i - 1;
        const int gx = static_cast<int>(b % 56) - 28;
        const int gz = static_cast<int>((b / 56) % 56) - 28;
        // Leave clear avenues every 4th cell for traffic
        const float px = static_cast<float>(gx) * 8.5f + ((gx % 4 == 0) ? 3.2f : 0.0f);
        const float pz = static_cast<float>(gz) * 8.5f + ((gz % 4 == 0) ? 3.2f : 0.0f);
        const float dist_center = std::sqrt(px * px + pz * pz);
        const float h = 7.0f + std::max(0.0f, 48.0f - dist_center * 0.22f) * (0.35f + 0.65f * ((b * 37u) % 100u) / 100.0f);
        const float w = 1.8f + ((b * 13u) % 10u) * 0.14f;
        out[i] = { { px, 0.0f, pz }, h, { w, h * 0.5f, w }, 0u, (b % 63u) + 1u, 0.0f, 0.0f, 0.0f };
    }

    for (uint32_t i = buildings_end; i < vehicles_end; ++i) {
        const uint32_t v = i - buildings_end;
        const int avenue = (static_cast<int>(v % 14) - 7) * 4;
        const float lane = static_cast<float>(avenue) * 8.5f - 2.0f + ((v & 2u) ? 4.0f : 0.0f);
        const bool along_x = ((v & 1u) == 0u);
        out[i] = {
            { along_x ? 0.0f : lane, 0.0f, along_x ? lane : 0.0f },
            1.45f,
            { along_x ? 2.1f : 0.95f, 0.72f, along_x ? 0.95f : 2.1f },
            1u,
            (v % 63u) + 1u,
            10.0f + static_cast<float>(v % 19u),
            static_cast<float>((v * 23u) % 480u),
            0.0f
        };
    }

    for (uint32_t i = vehicles_end; i < total_count; ++i) {
        const uint32_t p = i - vehicles_end;
        const int bx = static_cast<int>((p * 7u) % 52) - 26;
        const int bz = static_cast<int>((p * 11u) % 52) - 26;
        out[i] = {
            { static_cast<float>(bx) * 8.5f, 0.0f, static_cast<float>(bz) * 8.5f },
            1.75f,
            { 0.35f, 0.88f, 0.35f },
            2u,
            (p % 63u) + 1u,
            1.5f + static_cast<float>(p % 4u) * 0.4f,
            static_cast<float>((p * 17u) % 628u) * 0.01f,
            0.0f
        };
    }

    return out;
}

void extract_frustum_planes(const XMMATRIX& vp, XMFLOAT4 planes[6]) {
    XMFLOAT4X4 m{};
    XMStoreFloat4x4(&m, vp);
    const XMFLOAT4 c0(m._11, m._21, m._31, m._41);
    const XMFLOAT4 c1(m._12, m._22, m._32, m._42);
    const XMFLOAT4 c2(m._13, m._23, m._33, m._43);
    const XMFLOAT4 c3(m._14, m._24, m._34, m._44);

    auto norm = [](float a, float b, float c, float d) {
        const float len = std::max(1e-6f, std::sqrt(a * a + b * b + c * c));
        return XMFLOAT4(a / len, b / len, c / len, d / len);
    };
    planes[0] = norm(c3.x + c0.x, c3.y + c0.y, c3.z + c0.z, c3.w + c0.w); // Left
    planes[1] = norm(c3.x - c0.x, c3.y - c0.y, c3.z - c0.z, c3.w - c0.w); // Right
    planes[2] = norm(c3.x + c1.x, c3.y + c1.y, c3.z + c1.z, c3.w + c1.w); // Bottom
    planes[3] = norm(c3.x - c1.x, c3.y - c1.y, c3.z - c1.z, c3.w - c1.w); // Top
    planes[4] = norm(c2.x, c2.y, c2.z, c2.w);                             // Near [0,1]
    planes[5] = norm(c3.x - c2.x, c3.y - c2.y, c3.z - c2.z, c3.w - c2.w); // Far
}

void compute_camera(
    float t,
    float speed,
    uint32_t rw,
    uint32_t rh,
    XMMATRIX& out_vp,
    XMFLOAT3& out_pos,
    upscaling::FfxCameraBasis& out_basis) {
    const float ang = t * 0.22f * speed;
    const float radius = 92.0f + 26.0f * std::sin(t * 0.14f * speed);
    const float cx = std::cos(ang) * radius;
    const float cz = std::sin(ang) * radius;
    const float cy = 24.0f + 9.0f * std::sin(t * 0.35f * speed);
    const float look_ang = ang + 0.55f;
    const XMVECTOR eye = XMVectorSet(cx, cy, cz, 1.0f);
    const XMVECTOR target = XMVectorSet(std::cos(look_ang) * 28.0f, 11.0f, std::sin(look_ang) * 28.0f, 1.0f);
    const XMVECTOR world_up = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);

    const XMVECTOR fwd = XMVector3Normalize(XMVectorSubtract(target, eye));
    const XMVECTOR right = XMVector3Normalize(XMVector3Cross(world_up, fwd));
    const XMVECTOR up = XMVector3Cross(fwd, right);

    XMStoreFloat3(&out_pos, eye);
    XMFLOAT3 f3{}, r3{}, u3{};
    XMStoreFloat3(&f3, fwd);
    XMStoreFloat3(&r3, right);
    XMStoreFloat3(&u3, up);
    out_basis.position[0] = out_pos.x; out_basis.position[1] = out_pos.y; out_basis.position[2] = out_pos.z;
    out_basis.forward[0] = f3.x; out_basis.forward[1] = f3.y; out_basis.forward[2] = f3.z;
    out_basis.right[0] = r3.x; out_basis.right[1] = r3.y; out_basis.right[2] = r3.z;
    out_basis.up[0] = u3.x; out_basis.up[1] = u3.y; out_basis.up[2] = u3.z;

    const float aspect = static_cast<float>(rw) / static_cast<float>(std::max(1u, rh));
    const XMMATRIX view = XMMatrixLookAtLH(eye, target, world_up);
    const XMMATRIX proj = XMMatrixPerspectiveFovLH(1.04719755f, aspect, 0.1f, 1000.0f);
    out_vp = XMMatrixMultiply(view, proj);
}

bool prepare_streaming_pack(
    const std::string& path,
    bool compress_gdeflate,
    uint32_t chunk_bytes,
    uint32_t num_chunks,
    std::vector<StreamingChunkMeta>& out_meta) {
    namespace fs = std::filesystem;
    fs::create_directories(fs::path(path).parent_path());
    out_meta.clear();

    // Generate deterministic BC7-like entropy data (compressible ~2:1)
    std::vector<uint8_t> raw(chunk_bytes);
    for (uint32_t i = 0; i < chunk_bytes; ++i) {
        raw[i] = static_cast<uint8_t>(((i * 13u) ^ (i >> 4)) & 0x7Fu);
    }

    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        return false;
    }

    uint64_t offset = 0;
    for (uint32_t c = 0; c < num_chunks; ++c) {
        // Perturb first 64 KB so chunks aren't identical
        raw[0] = static_cast<uint8_t>(c);
        raw[1024] = static_cast<uint8_t>(c * 17u);

        if (compress_gdeflate) {
            std::vector<uint8_t> comp;
            if (!memory::DirectStorageStreamer::compress_gdeflate(raw.data(), raw.size(), comp)) {
                return false;
            }
            ofs.write(reinterpret_cast<const char*>(comp.data()), static_cast<std::streamsize>(comp.size()));
            out_meta.push_back({ offset, static_cast<uint32_t>(comp.size()), chunk_bytes });
            offset += comp.size();
        } else {
            ofs.write(reinterpret_cast<const char*>(raw.data()), static_cast<std::streamsize>(raw.size()));
            out_meta.push_back({ offset, chunk_bytes, chunk_bytes });
            offset += chunk_bytes;
        }
    }
    return ofs.good();
}

} // namespace

bool OpenWorldRunner::run(
    const BenchmarkConfig& config,
    const std::string& shader_dir,
    BenchmarkSummary& out_summary,
    std::string& out_error) {

    const uint32_t out_w = std::max(64u, config.output_width);
    const uint32_t out_h = std::max(64u, config.output_height);
    double cur_scale = std::clamp(config.render_scale, 0.50, 1.0);
    auto scaled_dim = [&](uint32_t base, double s) {
        return std::max(64u, (static_cast<uint32_t>(std::lround(base * s)) + 7u) & ~7u);
    };
    const uint32_t max_rw = out_w;
    const uint32_t max_rh = out_h;
    uint32_t cur_rw = scaled_dim(out_w, cur_scale);
    uint32_t cur_rh = scaled_dim(out_h, cur_scale);

    // 1. Adapter, Device5, Feature Probe & D3D12MA Allocator
    ComPtr<IDXGIFactory6> factory;
    ComPtr<IDXGIAdapter4> adapter;
    if (!runtime::select_best_adapter(config.adapter_override, factory, adapter, out_summary.adapter)) {
        out_error = "Failed to select DXGI adapter.";
        return false;
    }

    ComPtr<ID3D12Device> base_device;
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&base_device)))) {
        out_error = "D3D12CreateDevice failed.";
        return false;
    }
    ComPtr<ID3D12Device5> device5;
    base_device.As(&device5);
    ComPtr<ID3D12Device8> device8;
    base_device.As(&device8);

    out_summary.features = runtime::query_d3d12_features(factory.Get(), base_device.Get());
    out_summary.config = config;

    // Must configure DirectStorage before queue creation if forcing CPU fallback!
    memory::DirectStorageStreamer dstorage;
    const bool use_gdeflate = (config.decomp_mode != "none");
    const bool cpu_decomp = (config.decomp_mode == "gdeflate-cpu");
    const bool dstorage_ok = dstorage.init(base_device.Get(), 12, use_gdeflate, cpu_decomp);

    D3D12MA::ALLOCATOR_DESC alloc_desc{};
    alloc_desc.pDevice = base_device.Get();
    alloc_desc.pAdapter = adapter.Get();
    ComPtr<D3D12MA::Allocator> allocator;
    if (FAILED(D3D12MA::CreateAllocator(&alloc_desc, &allocator))) {
        out_error = "D3D12MA::CreateAllocator failed.";
        return false;
    }

    // 2. Direct & Compute Command Queues
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ComPtr<ID3D12CommandQueue> direct_queue;
    if (FAILED(base_device->CreateCommandQueue(&qd, IID_PPV_ARGS(&direct_queue)))) {
        out_error = "Failed to create DIRECT queue.";
        return false;
    }

    ComPtr<ID3D12CommandQueue> compute_queue;
    ComPtr<ID3D12CommandAllocator> async_alloc;
    ComPtr<ID3D12GraphicsCommandList> async_cmd;
    ComPtr<ID3D12Fence> compute_fence;
    uint64_t compute_fence_val = 0;
    const bool use_async_compute = (config.compute_mode == "async");
    if (use_async_compute) {
        D3D12_COMMAND_QUEUE_DESC cqd{};
        cqd.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
        base_device->CreateCommandQueue(&cqd, IID_PPV_ARGS(&compute_queue));
        base_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE, IID_PPV_ARGS(&async_alloc));
        base_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, async_alloc.Get(), nullptr, IID_PPV_ARGS(&async_cmd));
        async_cmd->Close();
        base_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&compute_fence));
    }

    // 3. FFX Bridge + Optional Window/Swapchain + FG
    const std::filesystem::path exe_dir = shader_dir.empty()
        ? std::filesystem::current_path()
        : std::filesystem::path(shader_dir).parent_path();
    upscaling::FfxBridge ffx;
    std::string ffx_err;
    const bool ffx_loaded = ffx.load_dll(exe_dir.string(), ffx_err) || ffx.load_dll(std::filesystem::current_path().string(), ffx_err);
    const bool want_ffx_upscale = ffx_loaded && (config.upscaler_mode == "fsr3" || config.upscaler_mode == "fsr4");

    std::string selected_upscaler = "CAS";
    if (want_ffx_upscale) {
        upscaling::FfxUpscalerConfig ucfg{};
        ucfg.max_render_width = max_rw;
        ucfg.max_render_height = max_rh;
        ucfg.output_width = out_w;
        ucfg.output_height = out_h;
        ucfg.choice = (config.upscaler_mode == "fsr4") ? upscaling::FfxUpscalerChoice::Fsr4 : upscaling::FfxUpscalerChoice::Fsr3;
        std::string uerr;
        if (!ffx.init_upscaler(base_device.Get(), ucfg, selected_upscaler, uerr)) {
            selected_upscaler = "CAS (FFX fallback: " + uerr + ")";
        }
    }
    out_summary.upscaler_version = selected_upscaler;

    BenchWindow window;
    ComPtr<IDXGISwapChain4> swapchain;
    bool fg_active = false;
    std::string fg_version = "none";
    std::array<ComPtr<ID3D12Resource>, 2> backbuffers;
    if (config.windowed) {
        if (!window.create(out_w, out_h)) {
            out_error = "Failed to create Win32 benchmark window.";
            return false;
        }
        DXGI_SWAP_CHAIN_DESC1 sc_desc{};
        sc_desc.Width = out_w;
        sc_desc.Height = out_h;
        sc_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sc_desc.SampleDesc.Count = 1;
        sc_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sc_desc.BufferCount = 2;
        sc_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        sc_desc.Flags = out_summary.features.tearing_supported ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

        if (config.frame_gen && ffx_loaded) {
            std::string sc_err, fg_err;
            if (ffx.init_framegen_swapchain(window.hwnd, &sc_desc, factory.Get(), direct_queue.Get(), &swapchain, sc_err)) {
                upscaling::FfxFrameGenConfig fgcfg{};
                fgcfg.max_render_width = max_rw;
                fgcfg.max_render_height = max_rh;
                fgcfg.display_width = out_w;
                fgcfg.display_height = out_h;
                fg_active = ffx.init_framegen(base_device.Get(), fgcfg, fg_version, fg_err);
                if (!fg_active) {
                    fg_version = "init_failed: " + fg_err;
                }
            } else {
                fg_version = "sc_failed: " + sc_err;
            }
        }
        if (!swapchain) {
            ComPtr<IDXGISwapChain1> sc1;
            if (FAILED(factory->CreateSwapChainForHwnd(direct_queue.Get(), window.hwnd, &sc_desc, nullptr, nullptr, &sc1))) {
                out_error = "CreateSwapChainForHwnd failed.";
                return false;
            }
            sc1.As(&swapchain);
        }
        factory->MakeWindowAssociation(window.hwnd, DXGI_MWA_NO_ALT_ENTER);
        for (UINT i = 0; i < 2; ++i) {
            swapchain->GetBuffer(i, IID_PPV_ARGS(&backbuffers[i]));
        }
    }
    out_summary.frame_generation_active = fg_active;
    out_summary.framegen_version = fg_version;

    // 4. Load Compiled Open-World Shaders & Track Permutation Deduplication
    const double t_shader0 = profiler::qpc_now_ms();
    auto s_path = [&](const char* name) { return (std::filesystem::path(shader_dir) / name).string(); };
    shader::ShaderBlob vs_scene, ps_scene, cs_cull, cs_vrs, cs_dxr, cs_async, vs_cas, ps_cas;
    if (!shader::load_cso_file(s_path("open_world_scene.vs.cso"), vs_scene) ||
        !shader::load_cso_file(s_path("open_world_scene.ps.cso"), ps_scene) ||
        !shader::load_cso_file(s_path("open_world_cull.cs.cso"), cs_cull) ||
        !shader::load_cso_file(s_path("open_world_vrs_sri.cs.cso"), cs_vrs) ||
        !shader::load_cso_file(s_path("open_world_dxr.cs.cso"), cs_dxr) ||
        !shader::load_cso_file(s_path("async_compute.cs.cso"), cs_async) ||
        !shader::load_cso_file(s_path("upscale_blit.vs.cso"), vs_cas) ||
        !shader::load_cso_file(s_path("upscale_blit.ps.cso"), ps_cas)) {
        out_error = "Failed to load one or more compiled .cso shaders from: " + shader_dir;
        return false;
    }
    out_summary.shader_load_ms = profiler::qpc_now_ms() - t_shader0;

    shader::ShaderPermutationRegistry perm_reg;
    auto reg_perm = [&](uint64_t vs_h, uint64_t ps_h, uint64_t cs_h, uint32_t fmt, uint32_t flags, const char* lbl) {
        bool dup = false;
        perm_reg.register_or_reuse({ vs_h, ps_h, cs_h, fmt, flags }, lbl, dup);
    };
    reg_perm(vs_scene.fnv1a_hash, ps_scene.fnv1a_hash, 0, DXGI_FORMAT_R8G8B8A8_UNORM, 1u, "OW_Main");
    reg_perm(vs_scene.fnv1a_hash, 0, 0, DXGI_FORMAT_D32_FLOAT, 2u, "OW_ZPrepass");
    reg_perm(0, 0, cs_cull.fnv1a_hash, 0, 0, "OW_Cull");
    reg_perm(0, 0, cs_vrs.fnv1a_hash, 0, 0, "OW_VrsSri");
    reg_perm(0, 0, cs_dxr.fnv1a_hash, 0, 0, "OW_DxrShadow");
    reg_perm(0, 0, cs_async.fnv1a_hash, 0, 0, "OW_Async");
    reg_perm(vs_cas.fnv1a_hash, ps_cas.fnv1a_hash, 0, DXGI_FORMAT_R8G8B8A8_UNORM, 3u, "OW_Cas");
    // Exercise city material/LOD alias queries that share identical shader permutations
    for (uint32_t m = 0; m < 12; ++m) {
        reg_perm(vs_scene.fnv1a_hash, ps_scene.fnv1a_hash, 0, DXGI_FORMAT_R8G8B8A8_UNORM, 1u, "OW_MatReuse");
    }

    // 5. Root Signatures & PSOs
    auto serialize_rs = [&](const D3D12_ROOT_SIGNATURE_DESC& d, ComPtr<ID3D12RootSignature>& out_rs) -> bool {
        ComPtr<ID3DBlob> blob, err;
        if (FAILED(D3D12SerializeRootSignature(&d, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err))) {
            if (err) {
                out_error = static_cast<const char*>(err->GetBufferPointer());
            }
            return false;
        }
        return SUCCEEDED(base_device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&out_rs)));
    };

    ComPtr<ID3D12RootSignature> rs_cull, rs_vrs, rs_dxr, rs_scene, rs_async, rs_cas;
    {
        // Cull RS: b0(CBV), t0(SRV), Table(3 UAVs u0..u2)
        D3D12_DESCRIPTOR_RANGE uav_r{ D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 3, 0, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND };
        D3D12_ROOT_PARAMETER p[3]{};
        p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        p[0].Descriptor = { 0, 0 };
        p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        p[1].Descriptor = { 0, 0 };
        p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[2].DescriptorTable = { 1, &uav_r };
        D3D12_ROOT_SIGNATURE_DESC d{ 3, p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
        if (!serialize_rs(d, rs_cull)) return false;
    }
    {
        // VRS SRI RS: b0(4 constants), Table(2 SRVs t0..t1), Table(1 UAV u0)
        D3D12_DESCRIPTOR_RANGE srv_r{ D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND };
        D3D12_DESCRIPTOR_RANGE uav_r{ D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND };
        D3D12_ROOT_PARAMETER p[3]{};
        p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        p[0].Constants = { 0, 0, 4 };
        p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[1].DescriptorTable = { 1, &srv_r };
        p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[2].DescriptorTable = { 1, &uav_r };
        D3D12_ROOT_SIGNATURE_DESC d{ 3, p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
        if (!serialize_rs(d, rs_vrs)) return false;
    }
    {
        // DXR RS: b0(CBV), t0(Root SRV TLAS), Table(1 SRV t1), Table(1 UAV u0)
        D3D12_DESCRIPTOR_RANGE srv_r{ D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND };
        D3D12_DESCRIPTOR_RANGE uav_r{ D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND };
        D3D12_ROOT_PARAMETER p[4]{};
        p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        p[0].Descriptor = { 0, 0 };
        p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        p[1].Descriptor = { 0, 0 };
        p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[2].DescriptorTable = { 1, &srv_r };
        p[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[3].DescriptorTable = { 1, &uav_r };
        D3D12_ROOT_SIGNATURE_DESC d{ 4, p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
        if (!serialize_rs(d, rs_dxr)) return false;
    }
    {
        // Scene RS: b0(CBV), b1(1 constant), Table(3 SRVs t0..t2), Table(1 UAV u0), StaticSampler s0
        D3D12_DESCRIPTOR_RANGE srv_r{ D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND };
        D3D12_DESCRIPTOR_RANGE uav_r{ D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND };
        D3D12_ROOT_PARAMETER p[4]{};
        p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        p[0].Descriptor = { 0, 0 };
        p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        p[1].Constants = { 1, 0, 1 };
        p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[2].DescriptorTable = { 1, &srv_r };
        p[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[3].DescriptorTable = { 1, &uav_r };

        D3D12_STATIC_SAMPLER_DESC samp{};
        samp.Filter = D3D12_FILTER_ANISOTROPIC;
        samp.AddressU = samp.AddressV = samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        samp.MaxAnisotropy = 4;
        samp.MaxLOD = D3D12_FLOAT32_MAX;
        samp.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_SIGNATURE_DESC d{ 4, p, 1, &samp, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT };
        if (!serialize_rs(d, rs_scene)) return false;
    }
    {
        // Async RS: b0(4 constants), Table(1 UAV u0)
        D3D12_DESCRIPTOR_RANGE uav_r{ D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND };
        D3D12_ROOT_PARAMETER p[2]{};
        p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        p[0].Constants = { 0, 0, 4 };
        p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[1].DescriptorTable = { 1, &uav_r };
        D3D12_ROOT_SIGNATURE_DESC d{ 2, p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
        if (!serialize_rs(d, rs_async)) return false;
    }
    {
        // CAS Blit RS: b0(8 constants), Table(1 SRV t0), StaticSampler s0
        D3D12_DESCRIPTOR_RANGE srv_r{ D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND };
        D3D12_ROOT_PARAMETER p[2]{};
        p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        p[0].Constants = { 0, 0, 8 };
        p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p[1].DescriptorTable = { 1, &srv_r };
        D3D12_STATIC_SAMPLER_DESC samp{};
        samp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samp.AddressU = samp.AddressV = samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_ROOT_SIGNATURE_DESC d{ 2, p, 1, &samp, D3D12_ROOT_SIGNATURE_FLAG_NONE };
        if (!serialize_rs(d, rs_cas)) return false;
    }

    const double t_pso0 = profiler::qpc_now_ms();
    auto create_cs_pso = [&](ID3D12RootSignature* rs, const shader::ShaderBlob& blob, ComPtr<ID3D12PipelineState>& out_pso) -> bool {
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = rs;
        pd.CS = { blob.bytecode.data(), blob.bytecode.size() };
        return SUCCEEDED(base_device->CreateComputePipelineState(&pd, IID_PPV_ARGS(&out_pso)));
    };

    ComPtr<ID3D12PipelineState> pso_cull, pso_vrs, pso_dxr, pso_async, pso_scene_color, pso_scene_color_zro, pso_scene_zpre, pso_cas;
    if (!create_cs_pso(rs_cull.Get(), cs_cull, pso_cull) ||
        !create_cs_pso(rs_vrs.Get(), cs_vrs, pso_vrs) ||
        !create_cs_pso(rs_async.Get(), cs_async, pso_async)) {
        out_error = "Failed to create open-world compute PSOs.";
        return false;
    }
    if (config.dxr_shadows && out_summary.features.raytracing_tier > 0) {
        if (!create_cs_pso(rs_dxr.Get(), cs_dxr, pso_dxr)) {
            out_error = "Failed to create DXR RayQuery PSO.";
            return false;
        }
    }

    const D3D12_INPUT_ELEMENT_DESC ia_elems[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };

    auto make_scene_pso_desc = [&](bool zprepass, bool z_write) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = rs_scene.Get();
        pd.VS = { vs_scene.bytecode.data(), vs_scene.bytecode.size() };
        if (!zprepass) {
            pd.PS = { ps_scene.bytecode.data(), ps_scene.bytecode.size() };
        }
        pd.InputLayout = { ia_elems, 3 };
        pd.BlendState.AlphaToCoverageEnable = FALSE;
        for (int i = 0; i < 8; ++i) {
            pd.BlendState.RenderTarget[i].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        }
        pd.SampleMask = UINT_MAX;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_BACK;
        pd.RasterizerState.DepthClipEnable = TRUE;
        pd.DepthStencilState.DepthEnable = TRUE;
        pd.DepthStencilState.DepthWriteMask = z_write ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
        pd.DepthStencilState.DepthFunc = z_write ? D3D12_COMPARISON_FUNC_LESS : D3D12_COMPARISON_FUNC_LESS_EQUAL;
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        pd.SampleDesc.Count = 1;
        if (!zprepass) {
            pd.NumRenderTargets = 2;
            pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
            pd.RTVFormats[1] = DXGI_FORMAT_R16G16_FLOAT;
        }
        return pd;
    };

    auto pd_main = make_scene_pso_desc(false, true);
    auto pd_zro = make_scene_pso_desc(false, false);
    auto pd_zpre = make_scene_pso_desc(true, true);
    if (FAILED(base_device->CreateGraphicsPipelineState(&pd_main, IID_PPV_ARGS(&pso_scene_color))) ||
        FAILED(base_device->CreateGraphicsPipelineState(&pd_zro, IID_PPV_ARGS(&pso_scene_color_zro))) ||
        FAILED(base_device->CreateGraphicsPipelineState(&pd_zpre, IID_PPV_ARGS(&pso_scene_zpre)))) {
        out_error = "Failed to create open-world graphics PSOs.";
        return false;
    }

    {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = rs_cas.Get();
        pd.VS = { vs_cas.bytecode.data(), vs_cas.bytecode.size() };
        pd.PS = { ps_cas.bytecode.data(), ps_cas.bytecode.size() };
        pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pd.SampleMask = UINT_MAX;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 1;
        pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        pd.SampleDesc.Count = 1;
        if (FAILED(base_device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&pso_cas)))) {
            out_error = "Failed to create CAS blit PSO.";
            return false;
        }
    }
    out_summary.pso_create_ms = profiler::qpc_now_ms() - t_pso0;
    out_summary.pso_cache_hit = false;

    // CommandSignature for GPU-driven ExecuteIndirect
    ComPtr<ID3D12CommandSignature> cmd_sig;
    {
        D3D12_INDIRECT_ARGUMENT_DESC args[2]{};
        args[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
        args[0].Constant.RootParameterIndex = 1;
        args[0].Constant.DestOffsetIn32BitValues = 0;
        args[0].Constant.Num32BitValuesToSet = 1;
        args[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
        D3D12_COMMAND_SIGNATURE_DESC csd{};
        csd.ByteStride = sizeof(IndirectDrawCmdGpu);
        csd.NumArgumentDescs = 2;
        csd.pArgumentDescs = args;
        if (FAILED(base_device->CreateCommandSignature(&csd, rs_scene.Get(), IID_PPV_ARGS(&cmd_sig)))) {
            out_error = "CreateCommandSignature failed.";
            return false;
        }
    }

    // 6. Descriptor Heaps (Main CBV_SRV_UAV + RTV + DSV)
    ComPtr<ID3D12DescriptorHeap> cbv_srv_uav_heap, rtv_heap, dsv_heap;
    auto create_heap = [&](D3D12_DESCRIPTOR_HEAP_TYPE t, UINT n, bool vis, ComPtr<ID3D12DescriptorHeap>& out_h) {
        D3D12_DESCRIPTOR_HEAP_DESC hd{ t, n, vis ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0 };
        return SUCCEEDED(base_device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&out_h)));
    };
    if (!create_heap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kMaxDescriptors, true, cbv_srv_uav_heap) ||
        !create_heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 8, false, rtv_heap) ||
        !create_heap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 2, false, dsv_heap)) {
        out_error = "CreateDescriptorHeap failed.";
        return false;
    }
    const UINT srv_inc = base_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const UINT rtv_inc = base_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    auto cpu_srv = [&](UINT slot) {
        auto h = cbv_srv_uav_heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += static_cast<SIZE_T>(slot) * srv_inc;
        return h;
    };
    auto gpu_srv = [&](UINT slot) {
        auto h = cbv_srv_uav_heap->GetGPUDescriptorHandleForHeapStart();
        h.ptr += static_cast<SIZE_T>(slot) * srv_inc;
        return h;
    };
    auto cpu_rtv = [&](UINT slot) {
        auto h = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += static_cast<SIZE_T>(slot) * rtv_inc;
        return h;
    };

    // 7. Render Targets, Depth, Motion Vectors & Transient Aliased Pool
    ComPtr<D3D12MA::Allocation> color_alloc, mv_alloc, depth_alloc, upscaled_alloc;
    ComPtr<ID3D12Resource> color_tex, mv_tex, depth_tex, upscaled_tex;
    const D3D12_CLEAR_VALUE color_clr{ DXGI_FORMAT_R8G8B8A8_UNORM, { 0.08f, 0.11f, 0.16f, 1.0f } };
    const D3D12_CLEAR_VALUE mv_clr{ DXGI_FORMAT_R16G16_FLOAT, { 0.0f, 0.0f, 0.0f, 0.0f } };
    const D3D12_CLEAR_VALUE depth_clr{ DXGI_FORMAT_D32_FLOAT, { 1.0f, 0 } };

    const auto color_rd = make_tex2d_desc(max_rw, max_rh, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    const auto mv_rd = make_tex2d_desc(max_rw, max_rh, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    const auto depth_rd = make_tex2d_desc(max_rw, max_rh, DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    const auto up_rd = make_tex2d_desc(out_w, out_h, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);

    if (!create_tex2d(allocator.Get(), color_rd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, &color_clr, color_alloc, color_tex) ||
        !create_tex2d(allocator.Get(), mv_rd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, &mv_clr, mv_alloc, mv_tex) ||
        !create_tex2d(allocator.Get(), depth_rd, D3D12_RESOURCE_STATE_DEPTH_WRITE, &depth_clr, depth_alloc, depth_tex) ||
        !create_tex2d(allocator.Get(), up_rd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, &color_clr, upscaled_alloc, upscaled_tex)) {
        out_error = "Failed to allocate open-world render targets.";
        return false;
    }

    D3D12_RESOURCE_STATES state_color = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_STATES state_mv = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_STATES state_depth = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    D3D12_RESOURCE_STATES state_upscaled = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    // RTVs & DSV
    base_device->CreateRenderTargetView(color_tex.Get(), nullptr, cpu_rtv(0));
    base_device->CreateRenderTargetView(mv_tex.Get(), nullptr, cpu_rtv(1));
    base_device->CreateRenderTargetView(upscaled_tex.Get(), nullptr, cpu_rtv(2));
    D3D12_DEPTH_STENCIL_VIEW_DESC dsvd{};
    dsvd.Format = DXGI_FORMAT_D32_FLOAT;
    dsvd.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    const UINT dsv_inc = base_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    auto dsv_rw_h = dsv_heap->GetCPUDescriptorHandleForHeapStart();
    auto dsv_ro_h = dsv_rw_h;
    dsv_ro_h.ptr += dsv_inc;
    base_device->CreateDepthStencilView(depth_tex.Get(), &dsvd, dsv_rw_h);
    dsvd.Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH;
    base_device->CreateDepthStencilView(depth_tex.Get(), &dsvd, dsv_ro_h);

    // Transient resources:
    //  [0] computeScratch (pass 0..0), [1] dxrShadowMask (pass 1..2), [2] vrsSriTex (pass 0..2), [3] postScratch (pass 3..3)
    const uint32_t sri_w = (max_rw + 7u) / 8u;
    const uint32_t sri_h = (max_rh + 7u) / 8u;
    memory::TransientAliasedPool transient_pool;
    std::vector<ComPtr<ID3D12Resource>> transient_res;
    std::vector<ComPtr<D3D12MA::Allocation>> non_aliased_allocs;
    memory::TransientAliasingStats alias_stats{};

    std::vector<memory::TransientResourceSpec> tspecs = {
        { "OW_ComputeScratch", make_tex2d_desc(max_rw, max_rh, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, 0, 0 },
        { "OW_DxrShadowMask", make_tex2d_desc(max_rw, max_rh, DXGI_FORMAT_R8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, 1, 2 },
        { "OW_PostScratch", make_tex2d_desc(out_w, out_h, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, 3, 3 },
    };
    if (config.transient_alias) {
        if (!transient_pool.build(base_device.Get(), allocator.Get(), tspecs, transient_res, alias_stats)) {
            out_error = "TransientAliasedPool::build failed.";
            return false;
        }
    } else {
        transient_res.resize(tspecs.size());
        non_aliased_allocs.resize(tspecs.size());
        for (size_t i = 0; i < tspecs.size(); ++i) {
            if (!create_tex2d(allocator.Get(), tspecs[i].desc, tspecs[i].initial_state, nullptr, non_aliased_allocs[i], transient_res[i])) {
                out_error = "Non-aliased transient resource creation failed.";
                return false;
            }
        }
    }
    out_summary.transient_vram_saved_mb = static_cast<double>(alias_stats.saved_bytes) / (1024.0 * 1024.0);

    ComPtr<D3D12MA::Allocation> vrs_sri_alloc;
    ComPtr<ID3D12Resource> vrs_sri_tex;
    if (!create_tex2d(allocator.Get(), make_tex2d_desc(sri_w, sri_h, DXGI_FORMAT_R8_UINT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, vrs_sri_alloc, vrs_sri_tex)) {
        out_error = "Failed to allocate VRS SRI texture.";
        return false;
    }
    D3D12_RESOURCE_STATES state_sri = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    D3D12_RESOURCE_STATES state_dxr_mask = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    // 8. Scene Geometry, Instances, Cull Buffers, BC7 Texture Array, Sampler Feedback, Reserved/Tiled Atlas, Working-Set Chunks
    const uint32_t inst_count = std::max<uint32_t>(64u, config.openworld_instances);
    std::vector<Vertex> cube_verts;
    std::vector<uint16_t> cube_indices;
    build_unit_cube(cube_verts, cube_indices);
    const std::vector<InstanceInputGpu> instances = build_city_instances(inst_count);

    ComPtr<D3D12MA::Allocation> vb_alloc, ib_alloc, inst_in_alloc, vis_alloc, cmd_alloc, cnt_alloc, cnt_rb_alloc, zero_buf_alloc;
    ComPtr<ID3D12Resource> vb_res, ib_res, inst_in_res, vis_res, cmd_res, cnt_res, cnt_rb_res, zero_buf_res;

    const uint64_t vb_bytes = cube_verts.size() * sizeof(Vertex);
    const uint64_t ib_bytes = cube_indices.size() * sizeof(uint16_t);
    const uint64_t inst_in_bytes = instances.size() * sizeof(InstanceInputGpu);
    const uint64_t vis_bytes = instances.size() * sizeof(VisibleInstanceGpu);
    const uint64_t cmd_bytes = instances.size() * sizeof(IndirectDrawCmdGpu);

    if (!create_buffer(allocator.Get(), vb_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, vb_alloc, vb_res) ||
        !create_buffer(allocator.Get(), ib_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, ib_alloc, ib_res) ||
        !create_buffer(allocator.Get(), inst_in_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, inst_in_alloc, inst_in_res) ||
        !create_buffer(allocator.Get(), vis_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, vis_alloc, vis_res) ||
        !create_buffer(allocator.Get(), cmd_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, cmd_alloc, cmd_res) ||
        !create_buffer(allocator.Get(), 256, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, cnt_alloc, cnt_res) ||
        !create_buffer(allocator.Get(), 256, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, cnt_rb_alloc, cnt_rb_res) ||
        !create_buffer(allocator.Get(), 256, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, zero_buf_alloc, zero_buf_res)) {
        out_error = "Failed to allocate open-world GPU geometry/cull buffers.";
        return false;
    }
    {
        void* zp = nullptr;
        zero_buf_res->Map(0, nullptr, &zp);
        std::memset(zp, 0, 256);
        zero_buf_res->Unmap(0, nullptr);
    }

    D3D12_RESOURCE_STATES state_vis = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    D3D12_RESOURCE_STATES state_cmd = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    D3D12_RESOURCE_STATES state_cnt = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    // BC7 Texture2DArray (64 slices x 256x256 with mips = 9 mips) + Sampler Feedback UAV
    constexpr uint16_t kTexSlices = 64;
    constexpr uint32_t kTexDim = 256;
    constexpr uint16_t kTexMips = 9;
    ComPtr<D3D12MA::Allocation> tex_arr_alloc;
    ComPtr<ID3D12Resource> tex_arr_res;
    const auto tex_arr_rd = make_tex2d_desc(kTexDim, kTexDim, DXGI_FORMAT_BC7_UNORM, D3D12_RESOURCE_FLAG_NONE, kTexSlices, kTexMips);
    if (!create_tex2d(allocator.Get(), tex_arr_rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, tex_arr_alloc, tex_arr_res)) {
        out_error = "Failed to create BC7 Texture2DArray.";
        return false;
    }

    // Optional Sampler Feedback Texture2DArray + Resolved R8_UINT + Readback
    const bool hw_sampler_feedback = (device8 != nullptr && out_summary.features.sampler_feedback_tier >= 90);
    ComPtr<D3D12MA::Allocation> fb_alloc, fb_resolved_alloc, fb_rb_alloc, dummy_uav_alloc;
    ComPtr<ID3D12Resource> fb_tex, fb_resolved_tex, fb_rb_buf, dummy_uav_tex;
    D3D12_RESOURCE_STATES state_fb = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    D3D12_RESOURCE_STATES state_fb_res = D3D12_RESOURCE_STATE_COPY_DEST;
    if (hw_sampler_feedback) {
        D3D12_RESOURCE_DESC1 fb_rd{};
        fb_rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        fb_rd.Width = kTexDim;
        fb_rd.Height = kTexDim;
        fb_rd.DepthOrArraySize = kTexSlices;
        fb_rd.MipLevels = kTexMips;
        fb_rd.Format = DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE;
        fb_rd.SampleDesc.Count = 1;
        fb_rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        fb_rd.SamplerFeedbackMipRegion = { 16, 16, 1 };
        D3D12MA::ALLOCATION_DESC fad{};
        fad.HeapType = D3D12_HEAP_TYPE_DEFAULT;
        if (SUCCEEDED(allocator->CreateResource2(&fad, &fb_rd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, &fb_alloc, IID_PPV_ARGS(&fb_tex)))) {
            create_tex2d(allocator.Get(), make_tex2d_desc(kTexDim / 16, kTexDim / 16, DXGI_FORMAT_R8_UINT, D3D12_RESOURCE_FLAG_NONE, kTexSlices, 1),
                D3D12_RESOURCE_STATE_COPY_DEST, nullptr, fb_resolved_alloc, fb_resolved_tex);
            create_buffer(allocator.Get(), 4096, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, fb_rb_alloc, fb_rb_buf);
        }
    }
    if (!fb_tex) {
        create_tex2d(allocator.Get(), make_tex2d_desc(4, 4, DXGI_FORMAT_R8_UINT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, 1, 1),
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, dummy_uav_alloc, dummy_uav_tex);
    }

    // Reserved / Tiled 64KB Tile Resource for terrain mipmap residency proof
    ComPtr<ID3D12Resource> tiled_atlas;
    ComPtr<D3D12MA::Allocation> tiled_heap_alloc;
    D3D12_TILE_SHAPE tiled_shape{};
    UINT total_tiles = 0;
    const auto tiled_rd = make_tex2d_desc(1024, 1024, DXGI_FORMAT_BC7_UNORM, D3D12_RESOURCE_FLAG_NONE, 1, 1);
    if (SUCCEEDED(base_device->CreateReservedResource(
        &tiled_rd,
        D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&tiled_atlas)))) {
        UINT num_sub = 1;
        D3D12_SUBRESOURCE_TILING sub_tiling{};
        base_device->GetResourceTiling(tiled_atlas.Get(), &total_tiles, nullptr, &tiled_shape, &num_sub, 0, &sub_tiling);
        D3D12MA::ALLOCATION_DESC tad{};
        tad.HeapType = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_ALLOCATION_INFO tai{ static_cast<UINT64>(total_tiles) * D3D12_TILED_RESOURCE_TILE_SIZE_IN_BYTES, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT };
        if (total_tiles > 0 && SUCCEEDED(allocator->AllocateMemory(&tad, &tai, &tiled_heap_alloc))) {
            D3D12_TILED_RESOURCE_COORDINATE coord{ 0, 0, 0, 0 };
            D3D12_TILE_REGION_SIZE reg{ total_tiles, FALSE, 0, 0, 0 };
            D3D12_TILE_RANGE_FLAGS range_flag = D3D12_TILE_RANGE_FLAG_NONE;
            UINT range_off = static_cast<UINT>(tiled_heap_alloc->GetOffset() / D3D12_TILED_RESOURCE_TILE_SIZE_IN_BYTES);
            UINT range_cnt = total_tiles;
            direct_queue->UpdateTileMappings(tiled_atlas.Get(), 1, &coord, &reg, tiled_heap_alloc->GetHeap(), 1, &range_flag, &range_off, &range_cnt, D3D12_TILE_MAPPING_FLAG_NONE);
        }
    }

    // Async compute buffer (compute_mode != "none")
    constexpr uint32_t kAsyncElems = 65536;
    ComPtr<D3D12MA::Allocation> async_alloc_buf;
    ComPtr<ID3D12Resource> async_res_buf;
    create_buffer(allocator.Get(), kAsyncElems * 16ull, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, async_alloc_buf, async_res_buf);

    // 9. Populate Descriptor Heap Slots
    {
        auto make_buf_srv = [&](ID3D12Resource* r, UINT num, UINT stride, UINT slot) {
            D3D12_SHADER_RESOURCE_VIEW_DESC d{};
            d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            d.Buffer.NumElements = num;
            d.Buffer.StructureByteStride = stride;
            base_device->CreateShaderResourceView(r, &d, cpu_srv(slot));
        };
        auto make_buf_uav = [&](ID3D12Resource* r, UINT num, UINT stride, bool raw, UINT slot) {
            D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
            d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            if (raw) {
                d.Format = DXGI_FORMAT_R32_TYPELESS;
                d.Buffer.NumElements = num;
                d.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
            } else {
                d.Buffer.NumElements = num;
                d.Buffer.StructureByteStride = stride;
            }
            base_device->CreateUnorderedAccessView(r, nullptr, &d, cpu_srv(slot));
        };

        make_buf_srv(inst_in_res.Get(), inst_count, sizeof(InstanceInputGpu), SlotCullSrvInstances);
        make_buf_uav(vis_res.Get(), inst_count, sizeof(VisibleInstanceGpu), false, SlotCullUavVisible);
        make_buf_uav(cmd_res.Get(), inst_count, sizeof(IndirectDrawCmdGpu), false, SlotCullUavCmds);
        make_buf_uav(cnt_res.Get(), 64, 0, true, SlotCullUavCount);

        base_device->CreateShaderResourceView(color_tex.Get(), nullptr, cpu_srv(SlotSriSrvColor));
        base_device->CreateShaderResourceView(mv_tex.Get(), nullptr, cpu_srv(SlotSriSrvMv));
        base_device->CreateUnorderedAccessView(vrs_sri_tex.Get(), nullptr, nullptr, cpu_srv(SlotSriUavOut));

        D3D12_SHADER_RESOURCE_VIEW_DESC dsrv{};
        dsrv.Format = DXGI_FORMAT_R32_FLOAT;
        dsrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        dsrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        dsrv.Texture2D.MipLevels = 1;
        base_device->CreateShaderResourceView(depth_tex.Get(), &dsrv, cpu_srv(SlotDxrSrvDepth));
        base_device->CreateUnorderedAccessView(transient_res[1].Get(), nullptr, nullptr, cpu_srv(SlotDxrUavShadow));

        make_buf_srv(vis_res.Get(), inst_count, sizeof(VisibleInstanceGpu), SlotSceneSrvVisible);
        D3D12_SHADER_RESOURCE_VIEW_DESC tsrv{};
        tsrv.Format = DXGI_FORMAT_BC7_UNORM;
        tsrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
        tsrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        tsrv.Texture2DArray.MipLevels = kTexMips;
        tsrv.Texture2DArray.ArraySize = kTexSlices;
        base_device->CreateShaderResourceView(tex_arr_res.Get(), &tsrv, cpu_srv(SlotSceneSrvTexArray));

        // SlotSceneSrvDxrShadow: point to DXR mask (transitioned to PSR before scene pass when DXR active; or cleared 1.0 dummy/mask)
        D3D12_SHADER_RESOURCE_VIEW_DESC ssrv{};
        ssrv.Format = DXGI_FORMAT_R8_UNORM;
        ssrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        ssrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        ssrv.Texture2D.MipLevels = 1;
        base_device->CreateShaderResourceView(transient_res[1].Get(), &ssrv, cpu_srv(SlotSceneSrvDxrShadow));

        if (fb_tex && device8) {
            device8->CreateSamplerFeedbackUnorderedAccessView(tex_arr_res.Get(), fb_tex.Get(), cpu_srv(SlotSceneUavFeedback));
        } else {
            base_device->CreateUnorderedAccessView(dummy_uav_tex.Get(), nullptr, nullptr, cpu_srv(SlotSceneUavFeedback));
        }

        base_device->CreateShaderResourceView(color_tex.Get(), nullptr, cpu_srv(SlotCasSrvColor));
        make_buf_uav(async_res_buf.Get(), kAsyncElems, 16, false, SlotAsyncUavBuf);
    }

    // 10. Upload Geometry, Instances, and Initial BC7 Texture Array via Command List + Wait
    ComPtr<ID3D12CommandAllocator> cmd_allocs[2];
    ComPtr<ID3D12GraphicsCommandList> cmds[2];
    ComPtr<ID3D12Fence> fence;
    HANDLE fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    uint64_t next_fence = 1;
    std::array<uint64_t, 2> slot_fence{ 0, 0 };
    if (FAILED(base_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
        out_error = "CreateFence failed.";
        return false;
    }
    for (int i = 0; i < 2; ++i) {
        base_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&cmd_allocs[i]));
        base_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, cmd_allocs[i].Get(), nullptr, IID_PPV_ARGS(&cmds[i]));
        cmds[i]->Close();
    }
    ComPtr<ID3D12GraphicsCommandList4> cmd4;
    cmds[0].As(&cmd4);

    memory::UploadRingBuffer upload_ring;
    if (!upload_ring.init(allocator.Get(), 64ull * 1024ull * 1024ull)) {
        out_error = "UploadRingBuffer::init failed.";
        return false;
    }

    // Build initial upload command list
    {
        cmd_allocs[0]->Reset();
        cmds[0]->Reset(cmd_allocs[0].Get(), nullptr);

        auto copy_buf = [&](ID3D12Resource* dst, const void* src, uint64_t sz, D3D12_RESOURCE_STATES after) {
            auto sl = upload_ring.allocate(sz, 256, 1);
            std::memcpy(sl.cpu_ptr, src, static_cast<size_t>(sz));
            cmds[0]->CopyBufferRegion(dst, 0, sl.resource, sl.offset, sz);
            D3D12_RESOURCE_BARRIER b{};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition = { dst, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COPY_DEST, after };
            cmds[0]->ResourceBarrier(1, &b);
        };
        copy_buf(vb_res.Get(), cube_verts.data(), vb_bytes, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
        copy_buf(ib_res.Get(), cube_indices.data(), ib_bytes, D3D12_RESOURCE_STATE_INDEX_BUFFER);
        copy_buf(inst_in_res.Get(), instances.data(), inst_in_bytes, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

        // Upload mip 0 of 64 BC7 slices (each slice 64x64 blocks * 16 bytes = 65536 bytes; total 4 MB)
        for (uint16_t s = 0; s < kTexSlices; ++s) {
            for (uint16_t m = 0; m < kTexMips; ++m) {
                const uint32_t mw = std::max(1u, kTexDim >> m);
                const uint32_t blocks_x = std::max(1u, (mw + 3u) / 4u);
                const uint32_t blocks_y = blocks_x;
                const uint32_t row_bytes = blocks_x * 16u;
                D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
                UINT num_rows = 0;
                UINT64 row_sz = 0, total_sz = 0;
                const UINT sub = static_cast<UINT>(m + s * kTexMips);
                base_device->GetCopyableFootprints(&tex_arr_rd, sub, 1, 0, &fp, &num_rows, &row_sz, &total_sz);
                auto sl = upload_ring.allocate(total_sz, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, 1);
                if (sl.valid()) {
                    fp.Offset = sl.offset;
                    for (uint32_t by = 0; by < blocks_y; ++by) {
                        uint8_t* dst_row = sl.cpu_ptr + by * fp.Footprint.RowPitch;
                        for (uint32_t bx = 0; bx < row_bytes; ++bx) {
                            dst_row[bx] = static_cast<uint8_t>((s * 29u + bx * 7u + by * 13u + m * 41u) & 0xFFu);
                        }
                    }
                    D3D12_TEXTURE_COPY_LOCATION dst_loc{ tex_arr_res.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { sub } };
                    D3D12_TEXTURE_COPY_LOCATION src_loc{ sl.resource, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, { fp } };
                    cmds[0]->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);
                }
            }
        }
        D3D12_RESOURCE_BARRIER tb{};
        tb.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        tb.Transition = { tex_arr_res.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE };
        cmds[0]->ResourceBarrier(1, &tb);

        cmds[0]->Close();
        ID3D12CommandList* lists[] = { cmds[0].Get() };
        direct_queue->ExecuteCommandLists(1, lists);
        direct_queue->Signal(fence.Get(), next_fence);
        fence->SetEventOnCompletion(next_fence, fence_event);
        WaitForSingleObject(fence_event, INFINITE);
        upload_ring.reclaim_completed(next_fence);
        next_fence++;
    }

    // 11. Build DXR Tier 1.1 BLAS + TLAS Buffers if dxr_shadows active
    const uint32_t dxr_max_inst = std::min<uint32_t>(inst_count, 1024u);
    ComPtr<D3D12MA::Allocation> blas_alloc, tlas_alloc, blas_scratch_alloc, tlas_scratch_alloc, tlas_inst_alloc;
    ComPtr<ID3D12Resource> blas_res, tlas_res, blas_scratch_res, tlas_scratch_res, tlas_inst_res;
    uint8_t* tlas_inst_cpu = nullptr;
    const bool active_dxr = (config.dxr_shadows && pso_dxr && device5 && cmd4);
    if (active_dxr) {
        D3D12_RAYTRACING_GEOMETRY_DESC geom{};
        geom.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        geom.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        geom.Triangles.VertexBuffer = { vb_res->GetGPUVirtualAddress(), sizeof(Vertex) };
        geom.Triangles.VertexCount = static_cast<UINT>(cube_verts.size());
        geom.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        geom.Triangles.IndexBuffer = ib_res->GetGPUVirtualAddress();
        geom.Triangles.IndexCount = static_cast<UINT>(cube_indices.size());
        geom.Triangles.IndexFormat = DXGI_FORMAT_R16_UINT;

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS blas_in{};
        blas_in.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        blas_in.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        blas_in.NumDescs = 1;
        blas_in.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        blas_in.pGeometryDescs = &geom;

        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO blas_pre{};
        device5->GetRaytracingAccelerationStructurePrebuildInfo(&blas_in, &blas_pre);

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tlas_in{};
        tlas_in.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        tlas_in.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
        tlas_in.NumDescs = dxr_max_inst;
        tlas_in.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO tlas_pre{};
        device5->GetRaytracingAccelerationStructurePrebuildInfo(&tlas_in, &tlas_pre);

        create_buffer(allocator.Get(), std::max<uint64_t>(256, blas_pre.ResultDataMaxSizeInBytes), D3D12_HEAP_TYPE_DEFAULT,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, blas_alloc, blas_res);
        create_buffer(allocator.Get(), std::max<uint64_t>(256, blas_pre.ScratchDataSizeInBytes), D3D12_HEAP_TYPE_DEFAULT,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, blas_scratch_alloc, blas_scratch_res);
        create_buffer(allocator.Get(), std::max<uint64_t>(256, tlas_pre.ResultDataMaxSizeInBytes), D3D12_HEAP_TYPE_DEFAULT,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, tlas_alloc, tlas_res);
        create_buffer(allocator.Get(), std::max<uint64_t>(256, tlas_pre.ScratchDataSizeInBytes), D3D12_HEAP_TYPE_DEFAULT,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, tlas_scratch_alloc, tlas_scratch_res);
        create_buffer(allocator.Get(), dxr_max_inst * sizeof(D3D12_RAYTRACING_INSTANCE_DESC), D3D12_HEAP_TYPE_UPLOAD,
            D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, tlas_inst_alloc, tlas_inst_res);
        tlas_inst_res->Map(0, nullptr, reinterpret_cast<void**>(&tlas_inst_cpu));

        // Build static unit-cube BLAS once
        cmd_allocs[0]->Reset();
        cmds[0]->Reset(cmd_allocs[0].Get(), nullptr);
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC bdesc{};
        bdesc.Inputs = blas_in;
        bdesc.DestAccelerationStructureData = blas_res->GetGPUVirtualAddress();
        bdesc.ScratchAccelerationStructureData = blas_scratch_res->GetGPUVirtualAddress();
        cmd4->BuildRaytracingAccelerationStructure(&bdesc, 0, nullptr);
        D3D12_RESOURCE_BARRIER uav_b{};
        uav_b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        uav_b.UAV.pResource = blas_res.Get();
        cmds[0]->ResourceBarrier(1, &uav_b);
        cmds[0]->Close();
        ID3D12CommandList* blists[] = { cmds[0].Get() };
        direct_queue->ExecuteCommandLists(1, blists);
        direct_queue->Signal(fence.Get(), next_fence);
        fence->SetEventOnCompletion(next_fence, fence_event);
        WaitForSingleObject(fence_event, INFINITE);
        next_fence++;
    }

    // 12. Real Working-Set Texture Pool (tests PCIe 3.0 x4 spillover >3444 MB vs LRU/Sampler-Feedback capping)
    constexpr uint32_t kWsChunkMb = 16;
    const uint32_t ws_chunks = config.working_set_mb / kWsChunkMb;
    std::vector<ComPtr<ID3D12Resource>> ws_textures;
    std::vector<uint64_t> ws_residency_ids;
    // Working-set residency manager (use async EnqueueMakeResident via dedicated fence to eliminate synchronous WDDM stalls)
    ComPtr<ID3D12Fence> residency_fence;
    base_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&residency_fence));
    memory::LruResidencyManager residency_mgr(base_device.Get());
    residency_mgr.set_async_fence(residency_fence.Get());
    const bool strict_streaming_budget = (config.mip_streaming == "adaptive" || config.mip_streaming == "sampler-feedback");

    if (ws_chunks > 0) {
        ws_textures.reserve(ws_chunks);
        ws_residency_ids.reserve(ws_chunks);
        const D3D12MA::Allocator* unused_ptr = allocator.Get();
        (void)unused_ptr;
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        const auto ws_rd = make_tex2d_desc(2048, 2048, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE); // 16 MB each
        for (uint32_t c = 0; c < ws_chunks; ++c) {
            ComPtr<ID3D12Resource> r;
            if (FAILED(base_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &ws_rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&r)))) {
                break;
            }
            const uint64_t rid = residency_mgr.register_resource(
                r.Get(),
                static_cast<uint64_t>(kWsChunkMb) * 1024ull * 1024ull,
                memory::ResidencyPriority::Standard,
                "WSChunk_" + std::to_string(c));
            ws_textures.push_back(r);
            ws_residency_ids.push_back(rid);
        }

        // Prime chunks on GPU with small 4 KB CopyBufferRegion / CopyTextureRegion touch so WDDM actually commits backing pages
        const uint32_t batch = 32;
        for (uint32_t start = 0; start < ws_textures.size(); start += batch) {
            cmd_allocs[0]->Reset();
            cmds[0]->Reset(cmd_allocs[0].Get(), nullptr);
            const uint32_t end = std::min<uint32_t>(static_cast<uint32_t>(ws_textures.size()), start + batch);
            for (uint32_t c = start; c < end; ++c) {
                D3D12_RESOURCE_BARRIER b0{ D3D12_RESOURCE_BARRIER_TYPE_TRANSITION, D3D12_RESOURCE_BARRIER_FLAG_NONE };
                b0.Transition = { ws_textures[c].Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST };
                cmds[0]->ResourceBarrier(1, &b0);

                D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
                fp.Footprint = { DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256 };
                auto sl = upload_ring.allocate(16384, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, next_fence);
                if (sl.valid()) {
                    fp.Offset = sl.offset;
                    D3D12_TEXTURE_COPY_LOCATION dl{ ws_textures[c].Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
                    D3D12_TEXTURE_COPY_LOCATION sloc{ sl.resource, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, { fp } };
                    D3D12_BOX box{ 0, 0, 0, 64, 64, 1 };
                    cmds[0]->CopyTextureRegion(&dl, 0, 0, 0, &sloc, &box);
                }

                D3D12_RESOURCE_BARRIER b1{ D3D12_RESOURCE_BARRIER_TYPE_TRANSITION, D3D12_RESOURCE_BARRIER_FLAG_NONE };
                b1.Transition = { ws_textures[c].Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON };
                cmds[0]->ResourceBarrier(1, &b1);
            }
            cmds[0]->Close();
            ID3D12CommandList* l[] = { cmds[0].Get() };
            direct_queue->ExecuteCommandLists(1, l);
            direct_queue->Signal(fence.Get(), next_fence);
            fence->SetEventOnCompletion(next_fence, fence_event);
            WaitForSingleObject(fence_event, INFINITE);
            upload_ring.reclaim_completed(next_fence);
            next_fence++;

            if (strict_streaming_budget) {
                const auto mem_now = runtime::query_adapter_memory(adapter.Get());
                const uint64_t cap_bytes = static_cast<uint64_t>(std::max(1500.0, mem_now.local_budget_mb * 0.72) * 1024.0 * 1024.0);
                residency_mgr.enforce_budget(cap_bytes, next_fence - 1);
            }
        }
    }

    // 13. DirectStorage Async Continuous Streaming Pack (4 MB chunks)
    constexpr uint32_t kDsChunkBytes = 4u * 1024u * 1024u;
    constexpr uint32_t kDsRingSlots = 4u;
    ComPtr<D3D12MA::Allocation> ds_dst_alloc;
    ComPtr<ID3D12Resource> ds_dst_buf;
    create_buffer(allocator.Get(), static_cast<uint64_t>(kDsChunkBytes) * kDsRingSlots, D3D12_HEAP_TYPE_DEFAULT,
        D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON, ds_dst_alloc, ds_dst_buf);

    std::vector<StreamingChunkMeta> ds_meta;
    const std::string ds_pack_path = (exe_dir / "cache" /
        (use_gdeflate ? "ow_stream_gd.bin" : "ow_stream_raw.bin")).string();
    const bool ds_ready = dstorage_ok && prepare_streaming_pack(ds_pack_path, use_gdeflate, kDsChunkBytes, 16, ds_meta);
    std::array<uint64_t, kDsRingSlots> ds_slot_fences{};
    uint64_t ds_total_uncompressed = 0;
    uint64_t ds_total_compressed = 0;
    double t_ds_start = profiler::qpc_now_ms();

    // 14. ADL Hardware Telemetry + Controllers
    profiler::AmdAdlTelemetry adl;
    const bool adl_ok = adl.init("6500M");

    const auto mem_init = runtime::query_adapter_memory(adapter.Get());
    out_summary.local_vram_budget_mb = mem_init.local_budget_mb;
    memory::VramBudgetController budget_ctrl;
    adaptive::AdaptiveQualityController drs_ctrl(adaptive::AdaptiveConfig{}, cur_scale);
    adaptive::PredictiveController pred_ctrl(33.333, cur_scale);

    // 15. Main Open-World Frame Loop
    const uint32_t total_frames = config.warmup_frames + config.frames;
    profiler::TelemetryCollector collector;
    collector.reserve(config.frames);

    double peak_local_vram_mb = 0.0;
    double peak_non_local_vram_mb = 0.0;
    double peak_ram_mb = 0.0;
    double sum_cpu_rec_ms = 0.0;
    double sum_gpu_wait_ms = 0.0;
    uint64_t sum_active_draws = 0;
    uint32_t active_draw_samples = 0;

    double sum_edge_temp = 0.0;
    double peak_hotspot_temp = 0.0;
    double sum_gfx_clk = 0.0;
    double sum_mem_clk = 0.0;
    double sum_power = 0.0;
    uint32_t adl_samples = 0;

    float cur_mip_bias = 0.0f;
    adaptive::VrsPreset cur_vrs_preset = adaptive::VrsPreset::Rate1x1;
    if (config.vrs_rate == "1x2") cur_vrs_preset = adaptive::VrsPreset::Rate1x2;
    else if (config.vrs_rate == "2x1") cur_vrs_preset = adaptive::VrsPreset::Rate2x1;
    else if (config.vrs_rate == "2x2") cur_vrs_preset = adaptive::VrsPreset::Rate2x2;
    else if (config.vrs_rate == "adaptive-sri") cur_vrs_preset = adaptive::VrsPreset::AdaptiveSri;

    XMMATRIX prev_vp = XMMatrixIdentity();
    float sim_time = 0.0f;
    float prev_sim_time = 0.0f;
    double t_measured_start = profiler::qpc_now_ms();
    double measured_elapsed_start = 0.0;
    double last_frame_ms = 16.667;
    UINT swap_present_start = 0;
    UINT swap_present_end = 0;
    DXGI_FRAME_STATISTICS dxgi_fs_start{};
    DXGI_FRAME_STATISTICS dxgi_fs_end{};
    bool has_dxgi_fs_start = false;
    bool has_dxgi_fs_end = false;

    for (uint32_t f = 0; f < total_frames; ++f) {
        if (config.windowed) {
            window.pump();
        }
        const double t_frame0 = profiler::qpc_now_ms();
        const UINT slot = f & 1u;
        if (slot_fence[slot] > 0 && fence->GetCompletedValue() < slot_fence[slot]) {
            fence->SetEventOnCompletion(slot_fence[slot], fence_event);
            WaitForSingleObject(fence_event, INFINITE);
        }
        upload_ring.reclaim_completed(fence->GetCompletedValue());

        if (f == config.warmup_frames) {
            measured_elapsed_start = profiler::qpc_now_ms();
            t_ds_start = measured_elapsed_start;
            (void)t_measured_start;
            if (config.windowed && swapchain) {
                swapchain->GetLastPresentCount(&swap_present_start);
                has_dxgi_fs_start = SUCCEEDED(swapchain->GetFrameStatistics(&dxgi_fs_start));
            }
        }

        // DirectStorage continuous background read (non-blocking backpressure when slot still in flight)
        double streaming_pending_mb = 0.0;
        if (ds_ready) {
            const uint32_t ds_slot = f % kDsRingSlots;
            if (ds_slot_fences[ds_slot] == 0 || dstorage.is_complete(ds_slot_fences[ds_slot])) {
                const auto& meta = ds_meta[f % ds_meta.size()];
                uint64_t dfv = 0;
                std::string derr;
                if (dstorage.enqueue_async_read(
                        ds_pack_path, meta.offset, meta.file_bytes,
                        ds_dst_buf.Get(), static_cast<uint64_t>(ds_slot) * kDsChunkBytes,
                        meta.uncompressed_bytes, use_gdeflate, dfv, derr)) {
                    ds_slot_fences[ds_slot] = dfv;
                    if (f >= config.warmup_frames) {
                        ds_total_uncompressed += meta.uncompressed_bytes;
                        ds_total_compressed += meta.file_bytes;
                    }
                }
            }
            for (uint64_t df : ds_slot_fences) {
                if (df != 0 && !dstorage.is_complete(df)) {
                    streaming_pending_mb += static_cast<double>(kDsChunkBytes) / (1024.0 * 1024.0);
                }
            }
        }

        // Working-set residency rotation (async EnqueueMakeResident + 8-frame hysteresis to eliminate WDDM stalls)
        if (!ws_residency_ids.empty() && strict_streaming_budget && (f % 8u) == 0u) {
            const uint32_t c0 = ((f / 8u) * 2u) % static_cast<uint32_t>(ws_residency_ids.size());
            const uint32_t c1 = (c0 + 1u) % static_cast<uint32_t>(ws_residency_ids.size());
            residency_mgr.ensure_resident(ws_residency_ids[c0], f, next_fence);
            residency_mgr.ensure_resident(ws_residency_ids[c1], f, next_fence);
            const uint64_t cap_bytes = static_cast<uint64_t>(std::max(1500.0, mem_init.local_budget_mb * 0.72) * 1024.0 * 1024.0);
            residency_mgr.enforce_budget(cap_bytes, fence->GetCompletedValue());
        }

        // Camera + matrices
        const float dt = 1.0f / 60.0f;
        prev_sim_time = sim_time;
        sim_time += dt;
        cur_rw = scaled_dim(out_w, cur_scale);
        cur_rh = scaled_dim(out_h, cur_scale);

        XMMATRIX vp = XMMatrixIdentity();
        XMFLOAT3 cam_pos{};
        upscaling::FfxCameraBasis cam_basis{};
        compute_camera(sim_time, static_cast<float>(config.camera_speed), cur_rw, cur_rh, vp, cam_pos, cam_basis);
        if (f == 0) {
            prev_vp = vp;
        }

        // Read back compacted active draw count periodically
        if (config.gpu_cull && f > 2 && (f % 8u) == 0u) {
            uint32_t* pcnt = nullptr;
            D3D12_RANGE rr{ 0, 4 };
            if (SUCCEEDED(cnt_rb_res->Map(0, &rr, reinterpret_cast<void**>(&pcnt)))) {
                if (f >= config.warmup_frames) {
                    sum_active_draws += std::min(inst_count, *pcnt);
                    ++active_draw_samples;
                }
                D3D12_RANGE wr{ 0, 0 };
                cnt_rb_res->Unmap(0, &wr);
            }
        }

        const double t_rec0 = profiler::qpc_now_ms();
        cmd_allocs[slot]->Reset();
        auto* cmd = cmds[slot].Get();
        cmd->Reset(cmd_allocs[slot].Get(), nullptr);

        ID3D12DescriptorHeap* heaps[] = { cbv_srv_uav_heap.Get() };
        cmd->SetDescriptorHeaps(1, heaps);

        // Pass 0: Async Compute overlap OR serial compute
        if (use_async_compute && compute_queue && async_cmd) {
            if (compute_fence_val > 0 && compute_fence->GetCompletedValue() < compute_fence_val) {
                compute_fence->SetEventOnCompletion(compute_fence_val, fence_event);
                WaitForSingleObject(fence_event, INFINITE);
            }
            async_alloc->Reset();
            async_cmd->Reset(async_alloc.Get(), pso_async.Get());
            async_cmd->SetDescriptorHeaps(1, heaps);
            async_cmd->SetComputeRootSignature(rs_async.Get());
            const uint32_t ac[4] = { std::bit_cast<uint32_t>(sim_time), kAsyncElems, config.compute_iterations, 0u };
            async_cmd->SetComputeRoot32BitConstants(0, 4, ac, 0);
            async_cmd->SetComputeRootDescriptorTable(1, gpu_srv(SlotAsyncUavBuf));
            async_cmd->Dispatch((kAsyncElems + 63u) / 64u, 1, 1);
            async_cmd->Close();
            ID3D12CommandList* al[] = { async_cmd.Get() };
            compute_queue->ExecuteCommandLists(1, al);
            compute_queue->Signal(compute_fence.Get(), ++compute_fence_val);
        } else if (config.compute_mode == "serial") {
            cmd->SetComputeRootSignature(rs_async.Get());
            cmd->SetPipelineState(pso_async.Get());
            const uint32_t ac[4] = { std::bit_cast<uint32_t>(sim_time), kAsyncElems, config.compute_iterations, 0u };
            cmd->SetComputeRoot32BitConstants(0, 4, ac, 0);
            cmd->SetComputeRootDescriptorTable(1, gpu_srv(SlotAsyncUavBuf));
            cmd->Dispatch((kAsyncElems + 63u) / 64u, 1, 1);
        }

        // Transient alias barrier [postScratch -> dxrShadowMask] if transient_alias enabled
        if (config.transient_alias) {
            memory::TransientAliasedPool::emit_aliasing_barrier(cmd, transient_res[2].Get(), transient_res[1].Get());
        }

        // Pass 1: GPU Frustum Cull + Compacted Indirect Generation
        transition_barrier(cmd, cnt_res.Get(), state_cnt, D3D12_RESOURCE_STATE_COPY_DEST);
        cmd->CopyBufferRegion(cnt_res.Get(), 0, zero_buf_res.Get(), 0, 4);
        transition_barrier(cmd, cnt_res.Get(), state_cnt, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        transition_barrier(cmd, vis_res.Get(), state_vis, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        transition_barrier(cmd, cmd_res.Get(), state_cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        auto cull_sl = upload_ring.allocate(sizeof(CullConstantsGpu), 256, next_fence);
        {
            CullConstantsGpu* cc = reinterpret_cast<CullConstantsGpu*>(cull_sl.cpu_ptr);
            extract_frustum_planes(vp, cc->planes);
            cc->camera_pos = cam_pos;
            cc->time = sim_time;
            cc->prev_time = prev_sim_time;
            cc->instance_count = inst_count;
            cc->index_count_per_instance = static_cast<uint32_t>(cube_indices.size());
            cc->enable_frustum_cull = config.gpu_cull ? 1u : 0u;
        }
        cmd->SetComputeRootSignature(rs_cull.Get());
        cmd->SetPipelineState(pso_cull.Get());
        cmd->SetComputeRootConstantBufferView(0, cull_sl.gpu_va);
        cmd->SetComputeRootShaderResourceView(1, inst_in_res->GetGPUVirtualAddress());
        cmd->SetComputeRootDescriptorTable(2, gpu_srv(SlotCullUavVisible));
        cmd->Dispatch((inst_count + 63u) / 64u, 1, 1);

        transition_barrier(cmd, vis_res.Get(), state_vis, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        transition_barrier(cmd, cmd_res.Get(), state_cmd, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        transition_barrier(cmd, cnt_res.Get(), state_cnt, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);

        // Prepare SceneConstants
        auto scene_sl = upload_ring.allocate(sizeof(SceneConstantsGpu), 256, next_fence);
        {
            SceneConstantsGpu* sc = reinterpret_cast<SceneConstantsGpu*>(scene_sl.cpu_ptr);
            XMStoreFloat4x4(&sc->view_proj, XMMatrixTranspose(vp));
            XMStoreFloat4x4(&sc->prev_view_proj, XMMatrixTranspose(prev_vp));
            for (uint32_t i = 0; i < 8; ++i) {
                const float a = sim_time * 0.7f + static_cast<float>(i) * 0.7854f;
                sc->light_pos[i] = { std::cos(a) * 55.0f, 12.0f, std::sin(a) * 55.0f, 38.0f };
                sc->light_color[i] = { (i & 1u) ? 1.0f : 0.35f, (i & 2u) ? 0.85f : 0.45f, (i & 4u) ? 1.0f : 0.25f, 1.0f };
            }
            sc->camera_pos = cam_pos;
            sc->time = sim_time;
            sc->sun_dir = { 0.48f, 0.78f, -0.40f };
            sc->mip_bias = cur_mip_bias;
            sc->use_dxr_shadows = active_dxr ? 1u : 0u;
            sc->use_sampler_feedback = (config.mip_streaming == "sampler-feedback" && hw_sampler_feedback) ? 1u : 0u;
            sc->num_tex_slices = kTexSlices;
            sc->alu_iterations = config.alu_iterations;
        }

        const D3D12_VIEWPORT vp_rect{ 0.0f, 0.0f, static_cast<float>(cur_rw), static_cast<float>(cur_rh), 0.0f, 1.0f };
        const D3D12_RECT sc_rect{ 0, 0, static_cast<LONG>(cur_rw), static_cast<LONG>(cur_rh) };
        D3D12_VERTEX_BUFFER_VIEW vbv{ vb_res->GetGPUVirtualAddress(), static_cast<UINT>(vb_bytes), sizeof(Vertex) };
        D3D12_INDEX_BUFFER_VIEW ibv{ ib_res->GetGPUVirtualAddress(), static_cast<UINT>(ib_bytes), DXGI_FORMAT_R16_UINT };

        auto emit_draws = [&]() {
            if (config.gpu_cull || config.use_indirect_draws) {
                cmd->ExecuteIndirect(cmd_sig.Get(), inst_count, cmd_res.Get(), 0, cnt_res.Get(), 0);
            } else {
                for (uint32_t d = 0; d < inst_count; ++d) {
                    cmd->SetGraphicsRoot32BitConstant(1, d, 0);
                    cmd->DrawIndexedInstanced(static_cast<UINT>(cube_indices.size()), 1, 0, 0, 0);
                }
            }
        };

        // Pass 2 (Optional): Depth Pre-Pass + TLAS Rebuild + DXR Tier 1.1 Inline RayQuery Shadow Mask
        transition_barrier(cmd, depth_tex.Get(), state_depth, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        const auto dsv_h = dsv_heap->GetCPUDescriptorHandleForHeapStart();
        const UINT dsv_inc_loop = base_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
        auto dsv_ro_loop = dsv_h;
        dsv_ro_loop.ptr += dsv_inc_loop;
        cmd->ClearDepthStencilView(dsv_h, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);

        if (active_dxr) {
            cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            cmd->IASetVertexBuffers(0, 1, &vbv);
            cmd->IASetIndexBuffer(&ibv);
            cmd->RSSetViewports(1, &vp_rect);
            cmd->RSSetScissorRects(1, &sc_rect);
            cmd->SetGraphicsRootSignature(rs_scene.Get());
            cmd->SetPipelineState(pso_scene_zpre.Get());
            cmd->SetGraphicsRootConstantBufferView(0, scene_sl.gpu_va);
            cmd->SetGraphicsRootDescriptorTable(2, gpu_srv(SlotSceneSrvVisible));
            cmd->SetGraphicsRootDescriptorTable(3, gpu_srv(SlotSceneUavFeedback));
            cmd->OMSetRenderTargets(0, nullptr, FALSE, &dsv_h);
            emit_draws();

            // Update TLAS instances matching current traffic/building transforms
            D3D12_RAYTRACING_INSTANCE_DESC* tdesc = reinterpret_cast<D3D12_RAYTRACING_INSTANCE_DESC*>(tlas_inst_cpu);
            for (uint32_t i = 0; i < dxr_max_inst; ++i) {
                const auto& ins = instances[i];
                float px = ins.base_pos[0], py = ins.base_pos[1], pz = ins.base_pos[2];
                if (ins.kind == 1u) {
                    const float offset = std::fmod(ins.lane_phase + sim_time * ins.speed, 480.0f) - 240.0f;
                    if ((ins.tex_slot & 1u) == 0u) px = offset;
                    else pz = offset;
                }
                const float sx = ins.extents[0] * 2.0f;
                const float sy = ins.scale_y;
                const float sz = ins.extents[2] * 2.0f;
                auto& tr = tdesc[i];
                std::memset(&tr, 0, sizeof(tr));
                tr.Transform[0][0] = sx; tr.Transform[0][3] = px;
                tr.Transform[1][1] = sy; tr.Transform[1][3] = py + sy * 0.5f;
                tr.Transform[2][2] = sz; tr.Transform[2][3] = pz;
                tr.InstanceID = i;
                tr.InstanceMask = 0xFF;
                tr.AccelerationStructure = blas_res->GetGPUVirtualAddress();
            }

            D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC tbd{};
            tbd.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
            tbd.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
            tbd.Inputs.NumDescs = dxr_max_inst;
            tbd.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
            tbd.Inputs.InstanceDescs = tlas_inst_res->GetGPUVirtualAddress();
            tbd.DestAccelerationStructureData = tlas_res->GetGPUVirtualAddress();
            tbd.ScratchAccelerationStructureData = tlas_scratch_res->GetGPUVirtualAddress();
            static_cast<ID3D12GraphicsCommandList4*>(cmd)->BuildRaytracingAccelerationStructure(&tbd, 0, nullptr);
            uav_barrier(cmd, tlas_res.Get());

            transition_barrier(cmd, depth_tex.Get(), state_depth, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            transition_barrier(cmd, transient_res[1].Get(), state_dxr_mask, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

            auto dxr_sl = upload_ring.allocate(sizeof(DxrConstantsGpu), 256, next_fence);
            DxrConstantsGpu* dc = reinterpret_cast<DxrConstantsGpu*>(dxr_sl.cpu_ptr);
            XMStoreFloat4x4(&dc->inv_view_proj, XMMatrixTranspose(XMMatrixInverse(nullptr, vp)));
            dc->sun_dir = { 0.48f, 0.78f, -0.40f };
            dc->width = cur_rw;
            dc->height = cur_rh;
            dc->bias = 0.08f;

            cmd->SetComputeRootSignature(rs_dxr.Get());
            cmd->SetPipelineState(pso_dxr.Get());
            cmd->SetComputeRootConstantBufferView(0, dxr_sl.gpu_va);
            cmd->SetComputeRootShaderResourceView(1, tlas_res->GetGPUVirtualAddress());
            cmd->SetComputeRootDescriptorTable(2, gpu_srv(SlotDxrSrvDepth));
            cmd->SetComputeRootDescriptorTable(3, gpu_srv(SlotDxrUavShadow));
            cmd->Dispatch((cur_rw + 7u) / 8u, (cur_rh + 3u) / 4u, 1);

            transition_barrier(cmd, transient_res[1].Get(), state_dxr_mask, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            transition_barrier(cmd, depth_tex.Get(), state_depth, D3D12_RESOURCE_STATE_DEPTH_READ);
        } else {
            transition_barrier(cmd, transient_res[1].Get(), state_dxr_mask, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }

        // Pass 3: Adaptive VRS Shading Rate Image generation from previous frame's Color + MotionVectors
        const bool use_sri = (cur_vrs_preset == adaptive::VrsPreset::AdaptiveSri) && (out_summary.features.variable_shading_rate_tier >= 2);
        if (use_sri) {
            transition_barrier(cmd, color_tex.Get(), state_color, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            transition_barrier(cmd, mv_tex.Get(), state_mv, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            transition_barrier(cmd, vrs_sri_tex.Get(), state_sri, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

            cmd->SetComputeRootSignature(rs_vrs.Get());
            cmd->SetPipelineState(pso_vrs.Get());
            const uint32_t vc[4] = { cur_rw, cur_rh, (cur_rw + 7u) / 8u, (cur_rh + 7u) / 8u };
            cmd->SetComputeRoot32BitConstants(0, 4, vc, 0);
            cmd->SetComputeRootDescriptorTable(1, gpu_srv(SlotSriSrvColor));
            cmd->SetComputeRootDescriptorTable(2, gpu_srv(SlotSriUavOut));
            cmd->Dispatch((vc[2] + 7u) / 8u, (vc[3] + 7u) / 8u, 1);
            transition_barrier(cmd, vrs_sri_tex.Get(), state_sri, D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE);
        }

        // Pass 4: Open-World Main Color + Motion Vectors Pass
        transition_barrier(cmd, color_tex.Get(), state_color, D3D12_RESOURCE_STATE_RENDER_TARGET);
        transition_barrier(cmd, mv_tex.Get(), state_mv, D3D12_RESOURCE_STATE_RENDER_TARGET);
        transition_barrier(cmd, fb_tex ? fb_tex.Get() : dummy_uav_tex.Get(), state_fb, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        const D3D12_CPU_DESCRIPTOR_HANDLE rtvs[2] = { cpu_rtv(0), cpu_rtv(1) };
        cmd->ClearRenderTargetView(rtvs[0], color_clr.Color, 0, nullptr);
        cmd->ClearRenderTargetView(rtvs[1], mv_clr.Color, 0, nullptr);
        cmd->OMSetRenderTargets(2, rtvs, FALSE, active_dxr ? &dsv_ro_loop : &dsv_h);
        cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cmd->IASetVertexBuffers(0, 1, &vbv);
        cmd->IASetIndexBuffer(&ibv);
        cmd->RSSetViewports(1, &vp_rect);
        cmd->RSSetScissorRects(1, &sc_rect);
        cmd->SetGraphicsRootSignature(rs_scene.Get());
        cmd->SetPipelineState(active_dxr ? pso_scene_color_zro.Get() : pso_scene_color.Get());
        cmd->SetGraphicsRootConstantBufferView(0, scene_sl.gpu_va);
        cmd->SetGraphicsRootDescriptorTable(2, gpu_srv(SlotSceneSrvVisible));
        cmd->SetGraphicsRootDescriptorTable(3, gpu_srv(SlotSceneUavFeedback));

        ComPtr<ID3D12GraphicsCommandList5> cmd5;
        cmds[slot].As(&cmd5);
        if (cmd5 && out_summary.features.variable_shading_rate_tier >= 1) {
            D3D12_SHADING_RATE_COMBINER comb[2] = { D3D12_SHADING_RATE_COMBINER_PASSTHROUGH, D3D12_SHADING_RATE_COMBINER_PASSTHROUGH };
            D3D12_SHADING_RATE rate = D3D12_SHADING_RATE_1X1;
            if (use_sri) {
                comb[1] = D3D12_SHADING_RATE_COMBINER_OVERRIDE;
                cmd5->RSSetShadingRate(D3D12_SHADING_RATE_1X1, comb);
                cmd5->RSSetShadingRateImage(vrs_sri_tex.Get());
            } else {
                if (cur_vrs_preset == adaptive::VrsPreset::Rate1x2) rate = D3D12_SHADING_RATE_1X2;
                else if (cur_vrs_preset == adaptive::VrsPreset::Rate2x1) rate = D3D12_SHADING_RATE_2X1;
                else if (cur_vrs_preset == adaptive::VrsPreset::Rate2x2) rate = D3D12_SHADING_RATE_2X2;
                cmd5->RSSetShadingRate(rate, comb);
                cmd5->RSSetShadingRateImage(nullptr);
            }
        }

        emit_draws();

        // Reset VRS immediately after scene pass before upscaling
        if (cmd5 && out_summary.features.variable_shading_rate_tier >= 1) {
            D3D12_SHADING_RATE_COMBINER comb[2] = { D3D12_SHADING_RATE_COMBINER_PASSTHROUGH, D3D12_SHADING_RATE_COMBINER_PASSTHROUGH };
            cmd5->RSSetShadingRate(D3D12_SHADING_RATE_1X1, comb);
            cmd5->RSSetShadingRateImage(nullptr);
        }

        // Resolve 1 Sampler Feedback slice per frame when sampler-feedback streaming is enabled
        if (config.mip_streaming == "sampler-feedback" && fb_tex && fb_resolved_tex && cmd4) {
            const uint32_t sl_idx = f % kTexSlices;
            transition_barrier(cmd, fb_tex.Get(), state_fb, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
            transition_barrier(cmd, fb_resolved_tex.Get(), state_fb_res, D3D12_RESOURCE_STATE_RESOLVE_DEST);
            cmd4->ResolveSubresourceRegion(fb_resolved_tex.Get(), sl_idx, 0, 0, fb_tex.Get(), sl_idx, nullptr, DXGI_FORMAT_R8_UINT, D3D12_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK);
            transition_barrier(cmd, fb_tex.Get(), state_fb, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }

        // Copy compacted draw count for CPU readback sample
        if (config.gpu_cull && (f % 8u) == 0u) {
            transition_barrier(cmd, cnt_res.Get(), state_cnt, D3D12_RESOURCE_STATE_COPY_SOURCE);
            cmd->CopyBufferRegion(cnt_rb_res.Get(), 0, cnt_res.Get(), 0, 4);
        }

        // Pass 5: Upscaling (FSR 3.1.6 / FSR 4.1.2 / CAS Blit)
        transition_barrier(cmd, color_tex.Get(), state_color, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        transition_barrier(cmd, mv_tex.Get(), state_mv, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        transition_barrier(cmd, depth_tex.Get(), state_depth, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        if (config.transient_alias) {
            memory::TransientAliasedPool::emit_aliasing_barrier(cmd, transient_res[1].Get(), transient_res[2].Get());
        }

        if (want_ffx_upscale) {
            transition_barrier(cmd, upscaled_tex.Get(), state_upscaled, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            ffx.dispatch_upscale(
                cmd, color_tex.Get(), depth_tex.Get(), mv_tex.Get(), upscaled_tex.Get(),
                cur_rw, cur_rh, out_w, out_h, static_cast<float>(last_frame_ms), 0.5f, f == 0, f);
        } else {
            transition_barrier(cmd, color_tex.Get(), state_color, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            transition_barrier(cmd, upscaled_tex.Get(), state_upscaled, D3D12_RESOURCE_STATE_RENDER_TARGET);
            const auto urtv = cpu_rtv(2);
            cmd->OMSetRenderTargets(1, &urtv, FALSE, nullptr);
            const D3D12_VIEWPORT uvp{ 0.0f, 0.0f, static_cast<float>(out_w), static_cast<float>(out_h), 0.0f, 1.0f };
            const D3D12_RECT usc{ 0, 0, static_cast<LONG>(out_w), static_cast<LONG>(out_h) };
            cmd->RSSetViewports(1, &uvp);
            cmd->RSSetScissorRects(1, &usc);
            cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            cmd->SetGraphicsRootSignature(rs_cas.Get());
            cmd->SetPipelineState(pso_cas.Get());
            const uint32_t cc[8] = {
                std::bit_cast<uint32_t>(sim_time), 0u, 1u, 0u,
                std::bit_cast<uint32_t>(static_cast<float>(cur_rw)),
                std::bit_cast<uint32_t>(static_cast<float>(cur_rh)),
                std::bit_cast<uint32_t>(0.55f), 0u
            };
            cmd->SetGraphicsRoot32BitConstants(0, 8, cc, 0);
            cmd->SetGraphicsRootDescriptorTable(1, gpu_srv(SlotCasSrvColor));
            cmd->DrawInstanced(3, 1, 0, 0);
            transition_barrier(cmd, color_tex.Get(), state_color, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }

        // Pass 6: Present + FSR 3.1.6 Frame Generation
        if (config.windowed && swapchain) {
            const UINT bb_idx = swapchain->GetCurrentBackBufferIndex();
            ID3D12Resource* bb = backbuffers[bb_idx].Get();
            transition_barrier(cmd, upscaled_tex.Get(), state_upscaled, D3D12_RESOURCE_STATE_COPY_SOURCE);
            D3D12_RESOURCE_BARRIER b2rt{ D3D12_RESOURCE_BARRIER_TYPE_TRANSITION, D3D12_RESOURCE_BARRIER_FLAG_NONE };
            b2rt.Transition = { bb, 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST };
            cmd->ResourceBarrier(1, &b2rt);
            cmd->CopyResource(bb, upscaled_tex.Get());
            b2rt.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
            b2rt.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
            cmd->ResourceBarrier(1, &b2rt);

            if (fg_active) {
                ffx.configure_and_prepare_framegen(
                    swapchain.Get(), cmd, depth_tex.Get(), mv_tex.Get(),
                    cur_rw, cur_rh, static_cast<float>(last_frame_ms), static_cast<uint64_t>(f) + 1ull, true, f == 0, &cam_basis);
            }
        }

        cmd->Close();
        const double t_rec1 = profiler::qpc_now_ms();

        // Wait on async compute before direct submission if overlapping across frames cleanly
        if (use_async_compute && compute_queue && compute_fence_val > 0) {
            direct_queue->Wait(compute_fence.Get(), compute_fence_val);
        }

        ID3D12CommandList* exec_lists[] = { cmd };
        direct_queue->ExecuteCommandLists(1, exec_lists);
        const UINT64 cur_fv = next_fence++;
        direct_queue->Signal(fence.Get(), cur_fv);
        slot_fence[slot] = cur_fv;

        if (config.windowed && swapchain) {
            const UINT present_flags = (!fg_active && out_summary.features.tearing_supported) ? DXGI_PRESENT_ALLOW_TEARING : 0;
            swapchain->Present(0, present_flags);
        }

        const double t_wait0 = profiler::qpc_now_ms();
        if (fence->GetCompletedValue() < cur_fv) {
            fence->SetEventOnCompletion(cur_fv, fence_event);
            WaitForSingleObject(fence_event, INFINITE);
        }
        const double t_wait1 = profiler::qpc_now_ms();

        const double t_frame1 = profiler::qpc_now_ms();
        last_frame_ms = std::max(0.01, t_frame1 - t_frame0);
        prev_vp = vp;

        // Telemetry + Controllers update
        const auto mem_now = runtime::query_adapter_memory(adapter.Get());
        const auto proc_mem = profiler::query_process_memory();
        peak_local_vram_mb = std::max(peak_local_vram_mb, mem_now.local_usage_mb);
        peak_non_local_vram_mb = std::max(peak_non_local_vram_mb, mem_now.non_local_usage_mb);
        peak_ram_mb = std::max(peak_ram_mb, proc_mem.process_working_set_mb);

        const auto budget_st = budget_ctrl.evaluate(mem_now.local_budget_mb, mem_now.local_usage_mb);
        if (config.predictive_ctrl) {
            adaptive::PredictiveInput pi{};
            pi.last_frame_ms = last_frame_ms;
            pi.camera_speed_norm = std::clamp(config.camera_speed / 2.5, 0.0, 1.0);
            pi.streaming_pending_mb = streaming_pending_mb;
            pi.local_vram_usage_mb = mem_now.local_usage_mb;
            pi.local_vram_budget_mb = mem_now.local_budget_mb;
            pi.pressure = budget_st.pressure;
            const auto pd = pred_ctrl.update(pi);
            if (config.adaptive_drs) {
                cur_scale = pd.render_scale;
            }
            cur_mip_bias = pd.mip_lod_bias;
            if (config.vrs_rate == "adaptive-sri" || config.vrs_rate == "auto") {
                cur_vrs_preset = pd.vrs_preset;
            }
        } else if (config.adaptive_drs) {
            cur_scale = drs_ctrl.update(last_frame_ms, budget_st.pressure);
        }

        if (f >= config.warmup_frames) {
            const double cpu_ms = t_rec1 - t_rec0;
            const double gpu_wait_ms = t_wait1 - t_wait0;
            sum_cpu_rec_ms += cpu_ms;
            sum_gpu_wait_ms += gpu_wait_ms;

            FrameSample samp{};
            samp.frame_index = f - config.warmup_frames;
            samp.frame_ms = last_frame_ms;
            samp.cpu_record_ms = cpu_ms;
            samp.gpu_wait_ms = gpu_wait_ms;
            samp.render_scale = cur_scale;
            samp.draw_calls = inst_count;
            samp.local_vram_mb = mem_now.local_usage_mb;
            collector.record_frame(samp);

            if (adl_ok && ((f - config.warmup_frames) % 15u) == 0u) {
                const auto gs = adl.sample();
                if (gs.valid) {
                    sum_edge_temp += gs.edge_temp_c;
                    peak_hotspot_temp = std::max(peak_hotspot_temp, gs.hotspot_temp_c);
                    sum_gfx_clk += static_cast<double>(gs.gfx_clock_mhz);
                    sum_mem_clk += static_cast<double>(gs.mem_clock_mhz);
                    sum_power += gs.asic_power_w;
                    ++adl_samples;
                }
            }
        }
    }

    // Wait for all pending work & drain DirectStorage
    const uint64_t final_fv = next_fence++;
    direct_queue->Signal(fence.Get(), final_fv);
    if (fence->GetCompletedValue() < final_fv) {
        fence->SetEventOnCompletion(final_fv, fence_event);
        WaitForSingleObject(fence_event, INFINITE);
    }
    for (uint64_t df : ds_slot_fences) {
        if (df != 0 && !dstorage.is_complete(df)) {
            dstorage.wait_fence(df);
        }
    }
    const double ds_elapsed_ms = std::max(0.01, profiler::qpc_now_ms() - t_ds_start);
    if (config.windowed && swapchain) {
        swapchain->GetLastPresentCount(&swap_present_end);
        has_dxgi_fs_end = SUCCEEDED(swapchain->GetFrameStatistics(&dxgi_fs_end));
    }

    if (tlas_inst_res && tlas_inst_cpu) {
        tlas_inst_res->Unmap(0, nullptr);
    }
    if (fg_active) {
        ffx.destroy_framegen(swapchain.Get());
    }
    ffx.destroy_upscaler();
    dstorage.shutdown();
    adl.shutdown();
    upload_ring.shutdown();
    if (fence_event) {
        CloseHandle(fence_event);
    }

    const auto metrics = collector.compute_metrics();
    out_summary.render_width = cur_rw;
    out_summary.render_height = cur_rh;
    out_summary.final_render_scale = cur_scale;
    out_summary.measured_frames = metrics.count;
    out_summary.total_elapsed_sec = (profiler::qpc_now_ms() - measured_elapsed_start) / 1000.0;
    out_summary.avg_rendered_fps = metrics.avg_rendered_fps;
    if (config.windowed && swapchain && out_summary.total_elapsed_sec > 0.0) {
        const uint64_t fs_delta = (has_dxgi_fs_start && has_dxgi_fs_end && dxgi_fs_end.PresentCount >= dxgi_fs_start.PresentCount)
            ? (dxgi_fs_end.PresentCount - dxgi_fs_start.PresentCount) : 0ull;
        const uint64_t pc_delta = (swap_present_end >= swap_present_start) ? (swap_present_end - swap_present_start) : 0ull;
        const uint64_t disp_frames = std::max(fs_delta, pc_delta);
        if (disp_frames > 0) {
            out_summary.avg_displayed_fps = static_cast<double>(disp_frames) / out_summary.total_elapsed_sec;
        }
    }
    out_summary.one_percent_low_fps = metrics.one_percent_low_fps;
    out_summary.avg_frame_ms = metrics.avg_frame_ms;
    out_summary.min_frame_ms = metrics.min_frame_ms;
    out_summary.max_frame_ms = metrics.max_frame_ms;
    out_summary.p95_frame_ms = metrics.p95_frame_ms;
    out_summary.p99_frame_ms = metrics.p99_frame_ms;
    out_summary.avg_cpu_record_ms = metrics.count > 0 ? (sum_cpu_rec_ms / metrics.count) : 0.0;
    out_summary.avg_gpu_wait_ms = metrics.count > 0 ? (sum_gpu_wait_ms / metrics.count) : 0.0;
    out_summary.peak_local_vram_mb = peak_local_vram_mb;
    out_summary.peak_non_local_vram_mb = peak_non_local_vram_mb;
    out_summary.peak_process_ram_mb = peak_ram_mb;
    out_summary.deduplicated_psos = perm_reg.stats().deduplicated_hits;
    out_summary.active_draws_avg = active_draw_samples > 0
        ? static_cast<uint32_t>(sum_active_draws / active_draw_samples)
        : inst_count;
    out_summary.directstorage_ms = ds_elapsed_ms;
    if (ds_total_uncompressed > 0) {
        out_summary.directstorage_gbps = (static_cast<double>(ds_total_uncompressed) / 1e9) / (ds_elapsed_ms / 1000.0);
    }
    if (adl_samples > 0) {
        out_summary.avg_gpu_edge_temp_c = sum_edge_temp / adl_samples;
        out_summary.peak_gpu_hotspot_temp_c = peak_hotspot_temp;
        out_summary.avg_gpu_clock_mhz = sum_gfx_clk / adl_samples;
        out_summary.avg_mem_clock_mhz = sum_mem_clk / adl_samples;
        out_summary.avg_gpu_power_w = sum_power / adl_samples;
    }

    if (!config.output_json_path.empty()) {
        profiler::write_summary_json(config.output_json_path, out_summary);
    }
    if (!config.output_csv_path.empty()) {
        profiler::write_samples_csv(config.output_csv_path, collector.samples());
    }
    return true;
}

} // namespace xbridge::renderer
