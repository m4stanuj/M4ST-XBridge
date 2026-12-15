#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <vector>

namespace xbridge::memory {

enum class ResidencyPriority : uint8_t {
    StreamingLow = 0,
    Standard = 1,
    PinnedHigh = 2,
};

struct ResidentEntry {
    uint64_t id = 0;
    ID3D12Pageable* pageable = nullptr;
    uint64_t size_bytes = 0;
    uint64_t last_used_frame = 0;
    uint64_t fence_value = 0;
    ResidencyPriority priority = ResidencyPriority::Standard;
    bool resident = true;
    std::string debug_name;
};

struct ResidencyStats {
    uint64_t total_tracked_bytes = 0;
    uint64_t resident_bytes = 0;
    uint64_t evicted_bytes = 0;
    uint64_t total_evictions = 0;
    uint64_t total_make_residents = 0;
};

// LRU D3D12 residency manager tailored for 4GB RX 6500M budgets.
class LruResidencyManager {
public:
    explicit LruResidencyManager(ID3D12Device* device = nullptr);

    void set_device(ID3D12Device* device) noexcept { device_ = device; }
    void set_async_fence(ID3D12Fence* fence) noexcept { async_fence_ = fence; }
    uint64_t register_resource(ID3D12Pageable* pageable, uint64_t size_bytes, ResidencyPriority prio, const std::string& name);
    void unregister_resource(uint64_t id);

    void mark_used(uint64_t id, uint64_t frame_index, uint64_t fence_value);
    bool ensure_resident(uint64_t id, uint64_t frame_index, uint64_t fence_value);

    // Evicts cold non-pinned resources (where fence_value <= completed_fence) until resident_bytes <= target_budget_bytes.
    uint64_t enforce_budget(uint64_t target_budget_bytes, uint64_t completed_fence);

    [[nodiscard]] ResidencyStats stats() const noexcept { return stats_; }

private:
    ID3D12Device* device_ = nullptr;
    ID3D12Fence* async_fence_ = nullptr;
    uint64_t async_fence_val_ = 0;
    uint64_t next_id_ = 1;
    std::vector<ResidentEntry> entries_;
    ResidencyStats stats_{};
};

} // namespace xbridge::memory
