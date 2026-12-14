#include "memory/upload_ring.hpp"

#include <algorithm>

namespace xbridge::memory {

namespace {
uint64_t align_up(uint64_t value, uint64_t alignment) {
    if (alignment <= 1) return value;
    return (value + alignment - 1) & ~(alignment - 1);
}
} // namespace

UploadRingBuffer::~UploadRingBuffer() {
    shutdown();
}

bool UploadRingBuffer::init(D3D12MA::Allocator* allocator, uint64_t capacity_bytes) {
    shutdown();
    if (!allocator || capacity_bytes == 0) return false;

    D3D12MA::ALLOCATION_DESC alloc_desc{};
    alloc_desc.HeapType = D3D12_HEAP_TYPE_UPLOAD;

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = capacity_bytes;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_UNKNOWN;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    if (FAILED(allocator->CreateResource(
            &alloc_desc, &desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
            &allocation_, IID_PPV_ARGS(&resource_)))) {
        return false;
    }

    D3D12_RANGE read_range{ 0, 0 };
    if (FAILED(resource_->Map(0, &read_range, reinterpret_cast<void**>(&mapped_base_)))) {
        shutdown();
        return false;
    }

    gpu_base_ = resource_->GetGPUVirtualAddress();
    capacity_ = capacity_bytes;
    head_ = 0;
    tail_ = 0;
    used_ = 0;
    peak_used_ = 0;
    return true;
}

void UploadRingBuffer::shutdown() {
    if (resource_ && mapped_base_) {
        resource_->Unmap(0, nullptr);
    }
    mapped_base_ = nullptr;
    gpu_base_ = 0;
    capacity_ = 0;
    head_ = 0;
    tail_ = 0;
    used_ = 0;
    retired_.clear();
    resource_.Reset();
    allocation_.Reset();
}

void UploadRingBuffer::reclaim_completed(uint64_t completed_fence_value) {
    while (!retired_.empty() && retired_.front().fence_value <= completed_fence_value) {
        const auto& front = retired_.front();
        tail_ = front.new_tail;
        used_ = (used_ >= front.bytes) ? (used_ - front.bytes) : 0;
        retired_.pop_front();
    }
    if (retired_.empty()) {
        head_ = 0;
        tail_ = 0;
        used_ = 0;
    }
}

UploadSlice UploadRingBuffer::allocate(uint64_t size_bytes, uint64_t alignment, uint64_t submit_fence_value) {
    UploadSlice slice{};
    if (!mapped_base_ || size_bytes == 0 || size_bytes > capacity_) {
        return slice;
    }

    const uint64_t align = std::max<uint64_t>(alignment, 1);
    uint64_t aligned_head = align_up(head_, align);
    uint64_t pad = aligned_head - head_;

    if (head_ >= tail_) {
        // Space to end of buffer
        if (aligned_head + size_bytes <= capacity_) {
            const uint64_t total_consumed = pad + size_bytes;
            head_ = aligned_head + size_bytes;
            used_ += total_consumed;
            peak_used_ = std::max(peak_used_, used_);
            retired_.push_back({ submit_fence_value, head_, total_consumed });

            slice.resource = resource_.Get();
            slice.offset = aligned_head;
            slice.size = size_bytes;
            slice.gpu_va = gpu_base_ + aligned_head;
            slice.cpu_ptr = mapped_base_ + aligned_head;
            return slice;
        }
        // Wrap around to offset 0 if enough space before tail_
        const uint64_t wrap_waste = capacity_ - head_;
        if (size_bytes <= tail_ && (used_ + wrap_waste + size_bytes) <= capacity_) {
            const uint64_t total_consumed = wrap_waste + size_bytes;
            head_ = size_bytes;
            used_ += total_consumed;
            peak_used_ = std::max(peak_used_, used_);
            retired_.push_back({ submit_fence_value, head_, total_consumed });

            slice.resource = resource_.Get();
            slice.offset = 0;
            slice.size = size_bytes;
            slice.gpu_va = gpu_base_;
            slice.cpu_ptr = mapped_base_;
            return slice;
        }
        return slice;
    } else {
        // head_ < tail_: contiguous free region [head_, tail_)
        if (aligned_head + size_bytes <= tail_) {
            const uint64_t total_consumed = pad + size_bytes;
            head_ = aligned_head + size_bytes;
            used_ += total_consumed;
            peak_used_ = std::max(peak_used_, used_);
            retired_.push_back({ submit_fence_value, head_, total_consumed });

            slice.resource = resource_.Get();
            slice.offset = aligned_head;
            slice.size = size_bytes;
            slice.gpu_va = gpu_base_ + aligned_head;
            slice.cpu_ptr = mapped_base_ + aligned_head;
            return slice;
        }
        return slice;
    }
}

} // namespace xbridge::memory
