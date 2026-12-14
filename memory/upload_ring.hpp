#pragma once

#include <D3D12MemAlloc.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <deque>

namespace xbridge::memory {

struct UploadSlice {
    ID3D12Resource* resource = nullptr;
    uint64_t offset = 0;
    uint64_t size = 0;
    uint64_t gpu_va = 0;
    uint8_t* cpu_ptr = nullptr;
    bool valid() const noexcept { return cpu_ptr != nullptr && resource != nullptr; }
};

// Fence-tracked D3D12 UPLOAD ring buffer backed by D3D12MA for zero-thrash staging.
class UploadRingBuffer {
public:
    UploadRingBuffer() = default;
    ~UploadRingBuffer();

    UploadRingBuffer(const UploadRingBuffer&) = delete;
    UploadRingBuffer& operator=(const UploadRingBuffer&) = delete;

    bool init(D3D12MA::Allocator* allocator, uint64_t capacity_bytes);
    void shutdown();

    void reclaim_completed(uint64_t completed_fence_value);
    UploadSlice allocate(uint64_t size_bytes, uint64_t alignment, uint64_t submit_fence_value);

    [[nodiscard]] uint64_t capacity_bytes() const noexcept { return capacity_; }
    [[nodiscard]] uint64_t used_bytes() const noexcept { return used_; }
    [[nodiscard]] uint64_t peak_used_bytes() const noexcept { return peak_used_; }

private:
    struct RetiredRegion {
        uint64_t fence_value = 0;
        uint64_t new_tail = 0;
        uint64_t bytes = 0;
    };

    Microsoft::WRL::ComPtr<D3D12MA::Allocation> allocation_;
    Microsoft::WRL::ComPtr<ID3D12Resource> resource_;
    uint8_t* mapped_base_ = nullptr;
    uint64_t gpu_base_ = 0;
    uint64_t capacity_ = 0;
    uint64_t head_ = 0;
    uint64_t tail_ = 0;
    uint64_t used_ = 0;
    uint64_t peak_used_ = 0;
    std::deque<RetiredRegion> retired_;
};

} // namespace xbridge::memory
