#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <vector>

namespace xbridge::memory {

struct DirectStorageStats {
    bool available = false;
    bool gdeflate_enabled = false;
    bool cpu_fallback_forced = false;
    uint32_t staging_buffer_mb = 0;
    uint64_t compressed_bytes = 0;
    uint64_t uncompressed_bytes = 0;
    double elapsed_ms = 0.0;
    double effective_gbps = 0.0; // Uncompressed GB delivered per second
    double wire_gbps = 0.0;      // Compressed/disk GB transferred per second
    std::string status_detail;
};

// Async NVMe-to-VRAM asset streamer powered by Microsoft DirectStorage 1.4.0 (None or GDeflate GPU/CPU).
class DirectStorageStreamer {
public:
    DirectStorageStreamer() = default;
    ~DirectStorageStreamer();

    // Must configure disable_gpu_decompression before first queue creation in process.
    bool init(
        ID3D12Device* device,
        uint32_t staging_buffer_mb = 12,
        bool enable_gdeflate = false,
        bool disable_gpu_decompression = false);
    void shutdown();

    static bool compress_gdeflate(
        const void* src,
        size_t src_bytes,
        std::vector<uint8_t>& out_compressed);

    bool stream_file_to_buffer(
        const std::string& file_path,
        ID3D12Resource* dst_buffer,
        uint64_t dst_offset,
        uint32_t file_read_bytes,
        uint32_t uncompressed_bytes,
        bool compressed_gdeflate,
        DirectStorageStats& out_stats,
        std::string& out_error);

    // Non-blocking async enqueue + submit; poll via is_complete(fence_val).
    bool enqueue_async_read(
        const std::string& file_path,
        uint64_t file_offset,
        uint32_t file_read_bytes,
        ID3D12Resource* dst_buffer,
        uint64_t dst_offset,
        uint32_t uncompressed_bytes,
        bool compressed_gdeflate,
        uint64_t& out_fence_val,
        std::string& out_error);

    [[nodiscard]] bool is_complete(uint64_t fence_val) const;
    void wait_fence(uint64_t fence_val) const;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace xbridge::memory
