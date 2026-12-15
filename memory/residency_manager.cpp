#include "memory/residency_manager.hpp"

#include <algorithm>

namespace xbridge::memory {

LruResidencyManager::LruResidencyManager(ID3D12Device* device)
    : device_(device) {}

uint64_t LruResidencyManager::register_resource(
    ID3D12Pageable* pageable,
    uint64_t size_bytes,
    ResidencyPriority prio,
    const std::string& name) {
    const uint64_t id = next_id_++;
    ResidentEntry entry{};
    entry.id = id;
    entry.pageable = pageable;
    entry.size_bytes = size_bytes;
    entry.priority = prio;
    entry.resident = true;
    entry.debug_name = name;
    entries_.push_back(std::move(entry));
    stats_.total_tracked_bytes += size_bytes;
    stats_.resident_bytes += size_bytes;
    return id;
}

void LruResidencyManager::unregister_resource(uint64_t id) {
    auto it = std::find_if(entries_.begin(), entries_.end(), [id](const ResidentEntry& e) { return e.id == id; });
    if (it == entries_.end()) return;
    stats_.total_tracked_bytes = (stats_.total_tracked_bytes >= it->size_bytes) ? (stats_.total_tracked_bytes - it->size_bytes) : 0;
    if (it->resident) {
        stats_.resident_bytes = (stats_.resident_bytes >= it->size_bytes) ? (stats_.resident_bytes - it->size_bytes) : 0;
    } else {
        stats_.evicted_bytes = (stats_.evicted_bytes >= it->size_bytes) ? (stats_.evicted_bytes - it->size_bytes) : 0;
    }
    entries_.erase(it);
}

void LruResidencyManager::mark_used(uint64_t id, uint64_t frame_index, uint64_t fence_value) {
    for (auto& e : entries_) {
        if (e.id == id) {
            e.last_used_frame = frame_index;
            e.fence_value = fence_value;
            break;
        }
    }
}

bool LruResidencyManager::ensure_resident(uint64_t id, uint64_t frame_index, uint64_t fence_value) {
    for (auto& e : entries_) {
        if (e.id != id) continue;
        e.last_used_frame = frame_index;
        e.fence_value = fence_value;
        if (e.resident) return true;

        if (device_ && e.pageable) {
            ID3D12Pageable* objs[] = { e.pageable };
            Microsoft::WRL::ComPtr<ID3D12Device3> dev3;
            if (async_fence_ && SUCCEEDED(device_->QueryInterface(IID_PPV_ARGS(&dev3)))) {
                const UINT64 sig = ++async_fence_val_;
                if (FAILED(dev3->EnqueueMakeResident(D3D12_RESIDENCY_FLAG_NONE, 1, objs, async_fence_, sig))) {
                    return false;
                }
            } else {
                if (FAILED(device_->MakeResident(1, objs))) {
                    return false;
                }
            }
        }
        e.resident = true;
        stats_.resident_bytes += e.size_bytes;
        stats_.evicted_bytes = (stats_.evicted_bytes >= e.size_bytes) ? (stats_.evicted_bytes - e.size_bytes) : 0;
        stats_.total_make_residents += 1;
        return true;
    }
    return false;
}

uint64_t LruResidencyManager::enforce_budget(uint64_t target_budget_bytes, uint64_t completed_fence) {
    if (stats_.resident_bytes <= target_budget_bytes) {
        return 0;
    }

    // Collect indices of evictable entries sorted by priority ascending, then oldest frame first.
    std::vector<size_t> candidates;
    for (size_t i = 0; i < entries_.size(); ++i) {
        const auto& e = entries_[i];
        if (!e.resident) continue;
        if (e.priority == ResidencyPriority::PinnedHigh) continue;
        if (e.fence_value > completed_fence) continue;
        candidates.push_back(i);
    }

    std::sort(candidates.begin(), candidates.end(), [&](size_t a, size_t b) {
        if (entries_[a].priority != entries_[b].priority) {
            return static_cast<uint8_t>(entries_[a].priority) < static_cast<uint8_t>(entries_[b].priority);
        }
        return entries_[a].last_used_frame < entries_[b].last_used_frame;
    });

    uint64_t evicted_this_pass = 0;
    std::vector<ID3D12Pageable*> to_evict;
    std::vector<size_t> to_evict_idx;

    uint64_t projected_resident = stats_.resident_bytes;
    for (size_t idx : candidates) {
        if (projected_resident <= target_budget_bytes) break;
        auto& e = entries_[idx];
        if (device_ && e.pageable) {
            to_evict.push_back(e.pageable);
        }
        to_evict_idx.push_back(idx);
        projected_resident = (projected_resident >= e.size_bytes) ? (projected_resident - e.size_bytes) : 0;
    }

    if (!to_evict_idx.empty()) {
        if (device_ && !to_evict.empty()) {
            if (FAILED(device_->Evict(static_cast<UINT>(to_evict.size()), to_evict.data()))) {
                return 0;
            }
        }
        for (size_t idx : to_evict_idx) {
            auto& e = entries_[idx];
            e.resident = false;
            stats_.resident_bytes = (stats_.resident_bytes >= e.size_bytes) ? (stats_.resident_bytes - e.size_bytes) : 0;
            stats_.evicted_bytes += e.size_bytes;
            stats_.total_evictions += 1;
            evicted_this_pass += e.size_bytes;
        }
    }
    return evicted_this_pass;
}

} // namespace xbridge::memory
