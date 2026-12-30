// Minimal drop-in example for external D3D12 / Xbox (d3d12_xs) engines.
// Compile with: cl /std:c++20 /I..\include dropin_d3d12_vram_guard.cpp dxgi.lib

#include "xbridge_vram_guard.hpp"

#include <cstdio>

int main() {
    Microsoft::WRL::ComPtr<IDXGIFactory6> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        return 1;
    }

    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    if (FAILED(factory->EnumAdapterByGpuPreference(
            0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)))) {
        return 1;
    }

    DXGI_ADAPTER_DESC1 desc{};
    adapter->GetDesc1(&desc);

    m4st::xbridge::RdnaAutoProfile profile{};
    double osBudgetMb = 0.0;
    const auto status = m4st::xbridge::EvaluateDxgiVram(adapter.Get(), desc, profile, osBudgetMb);

    std::printf("Profile=%s Upscaler=%s DSStaging=%uMB SafeBudget=%.1f/%.1fMB Usage=%.1fMB Pressure=%s\n",
                profile.tier_name,
                profile.recommended_upscaler,
                profile.directstorage_staging_mb,
                status.effective_budget_mb,
                osBudgetMb,
                status.current_usage_mb,
                m4st::xbridge::PressureName(status.pressure));
    return 0;
}
