#include "memory/transient_allocator.hpp"

#include <algorithm>
#include <numeric>

namespace xbridge::memory {

namespace {
uint64_t align_up(uint64_t val, uint64_t align) {
    if (align <= 1) return val;
    return (val + align - 1) & ~(align - 1);
}
} // namespace

bool TransientAliasedPool::build(
    ID3D12Device* device,
    D3D12MA::Allocator* allocator,
    const std::vector<TransientResourceSpec>& specs,
    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>>& out_resources,
    TransientAliasingStats& out_stats) {

    out_resources.clear();
    out_stats = TransientAliasingStats{};
    backing_memory_.Reset();

    if (!device || !allocator || specs.empty()) {
        return false;
    }

    const size_t n = specs.size();
    std::vector<D3D12_RESOURCE_ALLOCATION_INFO> infos(n);
    uint64_t max_align = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    uint64_t sum_bytes = 0;

    for (size_t i = 0; i < n; ++i) {
        infos[i] = device->GetResourceAllocationInfo(0, 1, &specs[i].desc);
        if (infos[i].SizeInBytes == UINT64_MAX) {
            return false;
        }
        max_align = std::max(max_align, infos[i].Alignment);
        sum_bytes += infos[i].SizeInBytes;
    }

    // Greedy interval-graph offset assignment: place each resource at lowest free offset among overlapping lifetimes.
    std::vector<size_t> order(n);
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        if (specs[a].first_pass != specs[b].first_pass) {
            return specs[a].first_pass < specs[b].first_pass;
        }
        return infos[a].SizeInBytes > infos[b].SizeInBytes;
    });

    struct PlacedSpan {
        uint64_t start;
        uint64_t end;
        uint32_t first_pass;
        uint32_t last_pass;
    };

    std::vector<PlacedSpan> placed;
    placed.reserve(n);
    std::vector<uint64_t> offsets(n, 0);
    uint64_t peak_end = 0;

    for (size_t idx : order) {
        const auto& sp = specs[idx];
        const uint64_t sz = infos[idx].SizeInBytes;
        const uint64_t al = std::max<uint64_t>(infos[idx].Alignment, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT);

        std::vector<std::pair<uint64_t, uint64_t>> busy;
        for (const auto& p : placed) {
            const bool overlap = !(sp.last_pass < p.first_pass || sp.first_pass > p.last_pass);
            if (overlap) {
                busy.emplace_back(p.start, p.end);
            }
        }
        std::sort(busy.begin(), busy.end());

        uint64_t candidate = 0;
        for (const auto& b : busy) {
            candidate = align_up(candidate, al);
            if (candidate + sz <= b.first) {
                break;
            }
            candidate = std::max(candidate, b.second);
        }
        candidate = align_up(candidate, al);

        offsets[idx] = candidate;
        placed.push_back({ candidate, candidate + sz, sp.first_pass, sp.last_pass });
        peak_end = std::max(peak_end, candidate + sz);
    }

    D3D12MA::ALLOCATION_DESC alloc_desc{};
    alloc_desc.HeapType = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_ALLOCATION_INFO total_info{};
    total_info.SizeInBytes = align_up(peak_end, max_align);
    total_info.Alignment = max_align;

    if (FAILED(allocator->AllocateMemory(&alloc_desc, &total_info, &backing_memory_))) {
        return false;
    }

    out_resources.resize(n);
    for (size_t i = 0; i < n; ++i) {
        if (FAILED(allocator->CreateAliasingResource(
                backing_memory_.Get(),
                offsets[i],
                &specs[i].desc,
                specs[i].initial_state,
                specs[i].clear_value,
                IID_PPV_ARGS(&out_resources[i])))) {
            out_resources.clear();
            backing_memory_.Reset();
            return false;
        }
    }

    out_stats.unaliased_total_bytes = sum_bytes;
    out_stats.aliased_heap_bytes = total_info.SizeInBytes;
    out_stats.saved_bytes = (sum_bytes > total_info.SizeInBytes) ? (sum_bytes - total_info.SizeInBytes) : 0;
    out_stats.resource_count = static_cast<uint32_t>(n);
    return true;
}

void TransientAliasedPool::emit_aliasing_barrier(
    ID3D12GraphicsCommandList* cmd,
    ID3D12Resource* before_res,
    ID3D12Resource* after_res) {
    if (!cmd) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
    b.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b.Aliasing.pResourceBefore = before_res;
    b.Aliasing.pResourceAfter = after_res;
    cmd->ResourceBarrier(1, &b);
}

} // namespace xbridge::memory
