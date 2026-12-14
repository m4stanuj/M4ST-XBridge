#include "runtime/capability_probe.hpp"
#include "profiler/telemetry.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <string>

namespace xbridge::runtime {

namespace {
std::string wide_to_utf8(const wchar_t* wstr) {
    if (!wstr) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) return {};
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

AdapterInfo to_adapter_info(uint32_t idx, const DXGI_ADAPTER_DESC3& desc) {
    AdapterInfo info{};
    info.index = idx;
    info.vendor_id = desc.VendorId;
    info.device_id = desc.DeviceId;
    info.luid = (static_cast<uint64_t>(static_cast<uint32_t>(desc.AdapterLuid.HighPart)) << 32) |
                static_cast<uint64_t>(desc.AdapterLuid.LowPart);
    info.description = wide_to_utf8(desc.Description);
    info.dedicated_vram_bytes = static_cast<uint64_t>(desc.DedicatedVideoMemory);
    info.shared_system_bytes = static_cast<uint64_t>(desc.SharedSystemMemory);
    info.is_software = (desc.Flags & DXGI_ADAPTER_FLAG3_SOFTWARE) != 0;
    info.is_amd = (desc.VendorId == 0x1002);
    info.is_discrete = (!info.is_software) && (desc.DedicatedVideoMemory >= (1024ULL * 1024ULL * 1024ULL));
    return info;
}

const char* shader_model_str(D3D_SHADER_MODEL sm) {
    switch (sm) {
    case D3D_SHADER_MODEL_6_7: return "6.7";
    case D3D_SHADER_MODEL_6_6: return "6.6";
    case D3D_SHADER_MODEL_6_5: return "6.5";
    case D3D_SHADER_MODEL_6_4: return "6.4";
    case D3D_SHADER_MODEL_6_3: return "6.3";
    case D3D_SHADER_MODEL_6_2: return "6.2";
    case D3D_SHADER_MODEL_6_1: return "6.1";
    case D3D_SHADER_MODEL_6_0: return "6.0";
    default: return "5.1";
    }
}
} // namespace

std::vector<AdapterInfo> enumerate_adapters(bool include_software) {
    std::vector<AdapterInfo> result;
    Microsoft::WRL::ComPtr<IDXGIFactory6> factory;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))) {
        return result;
    }

    for (UINT idx = 0;; ++idx) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> base;
        if (factory->EnumAdapterByGpuPreference(idx, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&base)) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        Microsoft::WRL::ComPtr<IDXGIAdapter4> adapter4;
        if (FAILED(base.As(&adapter4))) continue;
        DXGI_ADAPTER_DESC3 desc{};
        if (FAILED(adapter4->GetDesc3(&desc))) continue;
        auto info = to_adapter_info(idx, desc);
        if (!include_software && info.is_software) continue;
        result.push_back(std::move(info));
    }
    return result;
}

bool select_best_adapter(
    int32_t adapter_override,
    Microsoft::WRL::ComPtr<IDXGIFactory6>& out_factory,
    Microsoft::WRL::ComPtr<IDXGIAdapter4>& out_adapter,
    AdapterInfo& out_info) {
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&out_factory)))) {
        return false;
    }

    if (adapter_override >= 0) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> base;
        if (SUCCEEDED(out_factory->EnumAdapterByGpuPreference(
                static_cast<UINT>(adapter_override), DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&base)))) {
            if (SUCCEEDED(base.As(&out_adapter))) {
                DXGI_ADAPTER_DESC3 desc{};
                if (SUCCEEDED(out_adapter->GetDesc3(&desc))) {
                    out_info = to_adapter_info(static_cast<uint32_t>(adapter_override), desc);
                    return true;
                }
            }
        }
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIAdapter4> fallback_adapter;
    AdapterInfo fallback_info{};
    bool has_fallback = false;

    for (UINT idx = 0;; ++idx) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> base;
        if (out_factory->EnumAdapterByGpuPreference(idx, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&base)) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        Microsoft::WRL::ComPtr<IDXGIAdapter4> adapter4;
        if (FAILED(base.As(&adapter4))) continue;
        DXGI_ADAPTER_DESC3 desc{};
        if (FAILED(adapter4->GetDesc3(&desc))) continue;
        auto info = to_adapter_info(idx, desc);
        if (info.is_software) continue;

        // Verify D3D12 device creation succeeds.
        if (FAILED(D3D12CreateDevice(adapter4.Get(), D3D_FEATURE_LEVEL_12_0, __uuidof(ID3D12Device), nullptr))) {
            continue;
        }

        if (info.is_discrete) {
            out_adapter = adapter4;
            out_info = std::move(info);
            return true;
        }
        if (!has_fallback) {
            fallback_adapter = adapter4;
            fallback_info = std::move(info);
            has_fallback = true;
        }
    }

    if (has_fallback) {
        out_adapter = fallback_adapter;
        out_info = std::move(fallback_info);
        return true;
    }
    return false;
}

FeatureSupport query_d3d12_features(IDXGIFactory6* factory, ID3D12Device* device) {
    FeatureSupport fs{};
    if (!device) return fs;

    D3D12_FEATURE_DATA_SHADER_MODEL sm{ D3D_SHADER_MODEL_6_7 };
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm)))) {
        fs.max_shader_model = shader_model_str(sm.HighestShaderModel);
    } else {
        fs.max_shader_model = "6.0";
    }

    D3D12_FEATURE_DATA_D3D12_OPTIONS1 opt1{};
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &opt1, sizeof(opt1)))) {
        fs.wave_ops = (opt1.WaveOps == TRUE);
        fs.wave_lane_count_min = opt1.WaveLaneCountMin;
        fs.wave_lane_count_max = opt1.WaveLaneCountMax;
    }

    D3D12_FEATURE_DATA_D3D12_OPTIONS5 opt5{};
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &opt5, sizeof(opt5)))) {
        fs.raytracing_tier = static_cast<int>(opt5.RaytracingTier);
        fs.render_passes_tier = static_cast<int>(opt5.RenderPassesTier);
    }

    D3D12_FEATURE_DATA_D3D12_OPTIONS6 opt6{};
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS6, &opt6, sizeof(opt6)))) {
        fs.variable_shading_rate_tier = static_cast<int>(opt6.VariableShadingRateTier);
    }

    D3D12_FEATURE_DATA_D3D12_OPTIONS7 opt7{};
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &opt7, sizeof(opt7)))) {
        fs.mesh_shader_tier = static_cast<int>(opt7.MeshShaderTier);
        fs.sampler_feedback_tier = static_cast<int>(opt7.SamplerFeedbackTier);
    }

    D3D12_FEATURE_DATA_ARCHITECTURE1 arch{};
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE1, &arch, sizeof(arch)))) {
        fs.uma = (arch.UMA == TRUE);
        fs.cache_coherent_uma = (arch.CacheCoherentUMA == TRUE);
    }

    if (factory) {
        BOOL allow_tearing = FALSE;
        if (SUCCEEDED(factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow_tearing, sizeof(allow_tearing)))) {
            fs.tearing_supported = (allow_tearing == TRUE);
        }
    }
    return fs;
}

MemorySnapshot query_adapter_memory(IDXGIAdapter4* adapter) {
    MemorySnapshot snap = profiler::query_process_memory();
    if (!adapter) return snap;

    constexpr double kToMB = 1.0 / (1024.0 * 1024.0);
    DXGI_QUERY_VIDEO_MEMORY_INFO local_info{};
    if (SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local_info))) {
        snap.local_budget_mb = static_cast<double>(local_info.Budget) * kToMB;
        snap.local_usage_mb = static_cast<double>(local_info.CurrentUsage) * kToMB;
    }

    DXGI_QUERY_VIDEO_MEMORY_INFO non_local_info{};
    if (SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &non_local_info))) {
        snap.non_local_budget_mb = static_cast<double>(non_local_info.Budget) * kToMB;
        snap.non_local_usage_mb = static_cast<double>(non_local_info.CurrentUsage) * kToMB;
    }
    return snap;
}

} // namespace xbridge::runtime
