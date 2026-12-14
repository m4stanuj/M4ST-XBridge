#pragma once

#include "xbridge/types.hpp"

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <vector>

namespace xbridge::runtime {

std::vector<AdapterInfo> enumerate_adapters(bool include_software = false);

bool select_best_adapter(
    int32_t adapter_override,
    Microsoft::WRL::ComPtr<IDXGIFactory6>& out_factory,
    Microsoft::WRL::ComPtr<IDXGIAdapter4>& out_adapter,
    AdapterInfo& out_info);

FeatureSupport query_d3d12_features(IDXGIFactory6* factory, ID3D12Device* device);

MemorySnapshot query_adapter_memory(IDXGIAdapter4* adapter);

} // namespace xbridge::runtime
