#pragma once

#include <D3D12MemAlloc.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <vector>

namespace xbridge::memory {

struct TransientResourceSpec {
    std::string name;
    D3D12_RESOURCE_DESC desc{};
    D3D12_RESOURCE_STATES initial_state = D3D12_RESOURCE_STATE_COMMON;
    const D3D12_CLEAR_VALUE* clear_value = nullptr;
    uint32_t first_pass = 0;
    uint32_t last_pass = 0; // Lifetime interval [first_pass, last_pass]
};

struct TransientAliasingStats {
    uint64_t unaliased_total_bytes = 0;
    uint64_t aliased_heap_bytes = 0;
    uint64_t saved_bytes = 0;
    uint32_t resource_count = 0;
};

// Interval-coloring transient resource allocator backed by D3D12MA::AllocateMemory + CreateAliasingResource.
class TransientAliasedPool {
public:
    bool build(
        ID3D12Device* device,
        D3D12MA::Allocator* allocator,
        const std::vector<TransientResourceSpec>& specs,
        std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>>& out_resources,
        TransientAliasingStats& out_stats);

    static void emit_aliasing_barrier(
        ID3D12GraphicsCommandList* cmd,
        ID3D12Resource* before_res,
        ID3D12Resource* after_res);

private:
    Microsoft::WRL::ComPtr<D3D12MA::Allocation> backing_memory_;
};

} // namespace xbridge::memory
