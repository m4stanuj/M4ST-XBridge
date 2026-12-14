#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>

namespace xbridge::memory {

struct DirectStorageStats {
    bool available = false;
    uint32_t staging_buffer_mb = 0;
    uint64_t bytes_transferred = 0;
    double elapsed_ms = 0.0;
    double throughput_gbps = 0.0;
    std::string status_detail;
};

// Async NVMe-to-VRAM asset streamer powered by Microsoft DirectStorage 1.4.0.
class DirectStorageStreamer {
public:
    DirectStorageStreamer() = default;
    ~DirectStorageStreamer();

    bool init(ID3D12Device* device, uint32_t staging_buffer_mb = 12);
    void shutdown();

    bool stream_file_to_buffer(
        const std::string& file_path,
        ID3D12Resource* dst_buffer,
        uint64_t dst_offset,
        uint32_t byte_size,
        DirectStorageStats& out_stats,
        std::string& out_error);

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace xbridge::memory
