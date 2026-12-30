#pragma once

// M4ST-XBridge Drop-In Single-Header 4 GB VRAM Guard & Multi-Vendor Auto-Profile (MIT)
// Designed for Windows D3D12 engines and Xbox Series (d3d12_xs) compatibility layers
// (e.g. scarlett-layer Apache-2.0) running on 4 GB VRAM GPUs.

#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>

namespace m4st::xbridge {

enum class MemoryPressure : uint32_t {
    Nominal = 0,
    Elevated = 1,
    Critical = 2,
    OverBudget = 3,
};

struct BudgetPolicy {
    double safe_budget_ratio = 0.85;
    double elevated_threshold = 0.75;
    double critical_threshold = 0.90;
    double min_fallback_budget_mb = 3400.0;
};

struct BudgetStatus {
    double effective_budget_mb = 0.0;
    double current_usage_mb = 0.0;
    double utilization_ratio = 0.0;
    double headroom_mb = 0.0;
    MemoryPressure pressure = MemoryPressure::Nominal;
};

class VramBudgetController {
public:
    explicit VramBudgetController(BudgetPolicy policy = {}) : policy_(policy) {}

    [[nodiscard]] BudgetStatus evaluate(double os_local_budget_mb, double current_local_usage_mb) const {
        BudgetStatus st{};
        const double base_budget = os_local_budget_mb > 1.0 ? os_local_budget_mb : policy_.min_fallback_budget_mb;
        st.effective_budget_mb = base_budget * policy_.safe_budget_ratio;
        st.current_usage_mb = (std::max)(0.0, current_local_usage_mb);
        st.utilization_ratio = st.effective_budget_mb > 0.0
            ? (st.current_usage_mb / st.effective_budget_mb)
            : 1.0;
        st.headroom_mb = (std::max)(0.0, st.effective_budget_mb - st.current_usage_mb);

        if (st.utilization_ratio >= 1.0) {
            st.pressure = MemoryPressure::OverBudget;
        } else if (st.utilization_ratio >= policy_.critical_threshold) {
            st.pressure = MemoryPressure::Critical;
        } else if (st.utilization_ratio >= policy_.elevated_threshold) {
            st.pressure = MemoryPressure::Elevated;
        } else {
            st.pressure = MemoryPressure::Nominal;
        }
        return st;
    }

    [[nodiscard]] const BudgetPolicy& policy() const { return policy_; }

private:
    BudgetPolicy policy_;
};

// Stateful monitor with hysteresis + optional callback so engines can trim caches/DRS cleanly.
class VramGuardMonitor {
public:
    using PressureCallback = std::function<void(MemoryPressure prev, MemoryPressure next, const BudgetStatus&)>;

    explicit VramGuardMonitor(BudgetPolicy policy = {}, double hysteresis = 0.03)
        : ctrl_(policy), hysteresis_(hysteresis) {}

    void set_on_pressure_change(PressureCallback cb) { on_change_ = std::move(cb); }

    [[nodiscard]] BudgetStatus update(double os_local_budget_mb, double current_local_usage_mb) {
        const auto st = ctrl_.evaluate(os_local_budget_mb, current_local_usage_mb);
        MemoryPressure target = st.pressure;
        const auto& pol = ctrl_.policy();

        // Apply hysteresis only when relaxing pressure downward to avoid oscillation.
        if (target < last_pressure_) {
            if (last_pressure_ == MemoryPressure::OverBudget && st.utilization_ratio >= (1.0 - hysteresis_)) {
                target = MemoryPressure::OverBudget;
            } else if (last_pressure_ == MemoryPressure::Critical &&
                       st.utilization_ratio >= (pol.critical_threshold - hysteresis_)) {
                target = MemoryPressure::Critical;
            } else if (last_pressure_ == MemoryPressure::Elevated &&
                       st.utilization_ratio >= (pol.elevated_threshold - hysteresis_)) {
                target = MemoryPressure::Elevated;
            }
        }

        BudgetStatus effective = st;
        effective.pressure = target;
        if (target != last_pressure_) {
            const MemoryPressure prev = last_pressure_;
            last_pressure_ = target;
            if (on_change_) {
                on_change_(prev, target, effective);
            }
        }
        return effective;
    }

    [[nodiscard]] MemoryPressure current_pressure() const { return last_pressure_; }

private:
    VramBudgetController ctrl_;
    double hysteresis_ = 0.03;
    MemoryPressure last_pressure_ = MemoryPressure::Nominal;
    PressureCallback on_change_;
};

struct RdnaAutoProfile {
    const char* tier_name = "NonAmdDx12";
    double safe_vram_ratio = 0.85;
    uint32_t directstorage_staging_mb = 12;
    const char* recommended_upscaler = "FSR_3_1_6";
    bool analytical_fg_supported = true;
    bool async_compute_recommended = true;
    double min_render_scale = 0.50;
};

inline RdnaAutoProfile ClassifyAdapterProfile(const DXGI_ADAPTER_DESC1& desc) {
    RdnaAutoProfile p{};
    const double vram_mb = static_cast<double>(desc.DedicatedVideoMemory) / (1024.0 * 1024.0);
    if (desc.VendorId == 0x1002u) {
        if (vram_mb <= 1024.0) {
            p.tier_name = "AMD_APU_SharedVRAM";
            p.safe_vram_ratio = 0.75;
            p.directstorage_staging_mb = 8;
            p.recommended_upscaler = "FSR_3_1_6";
            p.async_compute_recommended = false;
        } else if (vram_mb <= 4608.0 || desc.DeviceId == 0x743Fu) {
            p.tier_name = "AMD_RDNA2_LowVRAM_4GB";
            p.safe_vram_ratio = 0.85;
            p.directstorage_staging_mb = 12;
            p.recommended_upscaler = "FSR_3_1_6";
            p.async_compute_recommended = true;
        } else {
            p.tier_name = "AMD_RDNA_Desktop";
            p.safe_vram_ratio = 0.90;
            p.directstorage_staging_mb = 32;
            p.recommended_upscaler = "FSR_3_1_6";
            p.async_compute_recommended = true;
        }
    } else if (desc.VendorId == 0x10DEu) {
        if (vram_mb <= 4608.0) {
            p.tier_name = "NVIDIA_LowVRAM_4GB";
            p.safe_vram_ratio = 0.85;
            p.directstorage_staging_mb = 12;
            p.recommended_upscaler = "FSR_3_1_6";
        } else {
            p.tier_name = "NVIDIA_Desktop";
            p.safe_vram_ratio = 0.90;
            p.directstorage_staging_mb = 32;
            p.recommended_upscaler = "FSR_3_1_6";
        }
    } else if (desc.VendorId == 0x8086u) {
        if (vram_mb <= 1024.0) {
            p.tier_name = "Intel_IGPU_SharedVRAM";
            p.safe_vram_ratio = 0.75;
            p.directstorage_staging_mb = 8;
            p.recommended_upscaler = "FSR_3_1_6";
            p.async_compute_recommended = false;
        } else if (vram_mb <= 4608.0) {
            p.tier_name = "Intel_Arc_LowVRAM_4GB";
            p.safe_vram_ratio = 0.85;
            p.directstorage_staging_mb = 12;
            p.recommended_upscaler = "FSR_3_1_6";
        } else {
            p.tier_name = "Intel_Arc_Desktop";
            p.safe_vram_ratio = 0.90;
            p.directstorage_staging_mb = 32;
            p.recommended_upscaler = "FSR_3_1_6";
        }
    }
    return p;
}

inline const char* PressureName(MemoryPressure p) {
    switch (p) {
    case MemoryPressure::Nominal: return "Nominal";
    case MemoryPressure::Elevated: return "Elevated";
    case MemoryPressure::Critical: return "Critical";
    case MemoryPressure::OverBudget: return "OverBudget";
    }
    return "Unknown";
}

inline BudgetStatus EvaluateDxgiVram(
    IDXGIAdapter1* adapter,
    const DXGI_ADAPTER_DESC1& desc,
    RdnaAutoProfile& outProfile,
    double& outOsBudgetMb) {
    outProfile = ClassifyAdapterProfile(desc);
    outOsBudgetMb = 0.0;
    double usageMb = 0.0;

    if (adapter) {
        Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter3;
        if (SUCCEEDED(adapter->QueryInterface(IID_PPV_ARGS(&adapter3)))) {
            DXGI_QUERY_VIDEO_MEMORY_INFO info{};
            if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
                outOsBudgetMb = static_cast<double>(info.Budget) / (1024.0 * 1024.0);
                usageMb = static_cast<double>(info.CurrentUsage) / (1024.0 * 1024.0);
            }
        }
    }

    BudgetPolicy policy{};
    policy.safe_budget_ratio = outProfile.safe_vram_ratio;
    VramBudgetController ctrl(policy);
    return ctrl.evaluate(outOsBudgetMb, usageMb);
}

inline bool PollPresentVramPressure(
    IDXGIFactory6* factory,
    uint64_t frameCount,
    MemoryPressure& lastPressure,
    BudgetStatus& outStatus,
    double& outOsBudgetMb) {
    if (!factory || (frameCount % 60u != 0u && frameCount != 1u)) {
        return false;
    }
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    if (FAILED(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)))) {
        return false;
    }
    DXGI_ADAPTER_DESC1 desc{};
    adapter->GetDesc1(&desc);
    RdnaAutoProfile profile{};
    outStatus = EvaluateDxgiVram(adapter.Get(), desc, profile, outOsBudgetMb);
    const bool transitioned = (outStatus.pressure != lastPressure);
    lastPressure = outStatus.pressure;
    return transitioned || (outStatus.pressure >= MemoryPressure::Critical);
}

} // namespace m4st::xbridge
