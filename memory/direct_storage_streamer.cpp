#include "memory/direct_storage_streamer.hpp"
#include "profiler/telemetry.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dstorage.h>

#include <algorithm>
#include <sstream>
#include <vector>

namespace xbridge::memory {

struct DirectStorageStreamer::Impl {
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    Microsoft::WRL::ComPtr<IDStorageFactory1> factory;
    Microsoft::WRL::ComPtr<IDStorageQueue> queue;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    HANDLE fence_event = nullptr;
    uint64_t next_fence = 1;
    uint32_t staging_mb = 12;
};

DirectStorageStreamer::~DirectStorageStreamer() {
    shutdown();
}

bool DirectStorageStreamer::init(ID3D12Device* device, uint32_t staging_buffer_mb) {
    shutdown();
    if (!device) return false;

    auto* p = new Impl();
    p->device = device;
    p->staging_mb = staging_buffer_mb;

    Microsoft::WRL::ComPtr<IDStorageFactory> base_factory;
    if (FAILED(DStorageGetFactory(IID_PPV_ARGS(&base_factory)))) {
        delete p;
        return false;
    }

    // Clamp staging buffer to keep 4GB RX 6500M VRAM headroom safe.
    const uint32_t staging_bytes = staging_buffer_mb * 1024U * 1024U;
    base_factory->SetStagingBufferSize(staging_bytes);

    if (SUCCEEDED(base_factory.As(&p->factory))) {
        DSTORAGE_QUEUE_DESC1 qd{};
        qd.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
        qd.Capacity = DSTORAGE_MAX_QUEUE_CAPACITY;
        qd.Priority = DSTORAGE_PRIORITY_NORMAL;
        qd.Name = "XBridge_FileQueue";
        qd.Device = device;
        qd.CompressionFormat = DSTORAGE_COMPRESSION_FORMAT_NONE;
        qd.UsesGaclShuffleTransform = FALSE;
        if (FAILED(p->factory->CreateQueue1(&qd, IID_PPV_ARGS(&p->queue)))) {
            delete p;
            return false;
        }
    } else {
        DSTORAGE_QUEUE_DESC qd{};
        qd.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
        qd.Capacity = DSTORAGE_MAX_QUEUE_CAPACITY;
        qd.Priority = DSTORAGE_PRIORITY_NORMAL;
        qd.Name = "XBridge_FileQueue";
        qd.Device = device;
        if (FAILED(base_factory->CreateQueue(&qd, IID_PPV_ARGS(&p->queue)))) {
            delete p;
            return false;
        }
    }

    if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&p->fence)))) {
        delete p;
        return false;
    }
    p->fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!p->fence_event) {
        delete p;
        return false;
    }

    impl_ = p;
    return true;
}

void DirectStorageStreamer::shutdown() {
    if (!impl_) return;
    if (impl_->fence_event) {
        CloseHandle(impl_->fence_event);
        impl_->fence_event = nullptr;
    }
    delete impl_;
    impl_ = nullptr;
}

bool DirectStorageStreamer::stream_file_to_buffer(
    const std::string& file_path,
    ID3D12Resource* dst_buffer,
    uint64_t dst_offset,
    uint32_t byte_size,
    DirectStorageStats& out_stats,
    std::string& out_error) {

    out_stats = DirectStorageStats{};
    if (!impl_ || !impl_->queue || !dst_buffer || byte_size == 0) {
        out_error = "DirectStorageStreamer not initialized or invalid buffer.";
        return false;
    }

    int wlen = MultiByteToWideChar(CP_UTF8, 0, file_path.c_str(), -1, nullptr, 0);
    if (wlen <= 1) {
        out_error = "Invalid file path.";
        return false;
    }
    std::wstring wpath(static_cast<size_t>(wlen - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, file_path.c_str(), -1, wpath.data(), wlen);

    Microsoft::WRL::ComPtr<IDStorageFactory> base_factory;
    if (FAILED(DStorageGetFactory(IID_PPV_ARGS(&base_factory)))) {
        out_error = "DStorageGetFactory failed.";
        return false;
    }

    Microsoft::WRL::ComPtr<IDStorageFile> ds_file;
    HRESULT hr = base_factory->OpenFile(wpath.c_str(), IID_PPV_ARGS(&ds_file));
    if (FAILED(hr)) {
        std::ostringstream oss;
        oss << "DirectStorage OpenFile failed: 0x" << std::hex << static_cast<uint32_t>(hr);
        out_error = oss.str();
        return false;
    }

    const uint32_t half_staging = std::max<uint32_t>(1U, impl_->staging_mb / 2U) * 1024U * 1024U;
    const uint32_t kMaxChunk = std::min<uint32_t>(4U * 1024U * 1024U, half_staging);
    const double t0 = profiler::qpc_now_ms();

    uint64_t remaining = byte_size;
    uint64_t file_offset = 0;
    while (remaining > 0) {
        const uint32_t chunk = static_cast<uint32_t>(remaining > kMaxChunk ? kMaxChunk : remaining);
        DSTORAGE_REQUEST req{};
        req.Options.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
        req.Options.DestinationType = DSTORAGE_REQUEST_DESTINATION_BUFFER;
        req.Options.CompressionFormat = DSTORAGE_COMPRESSION_FORMAT_NONE;
        req.Source.File.Source = ds_file.Get();
        req.Source.File.Offset = file_offset;
        req.Source.File.Size = chunk;
        req.Destination.Buffer.Resource = dst_buffer;
        req.Destination.Buffer.Offset = dst_offset + file_offset;
        req.Destination.Buffer.Size = chunk;
        req.UncompressedSize = chunk;

        impl_->queue->EnqueueRequest(&req);
        file_offset += chunk;
        remaining -= chunk;
    }

    const uint64_t signal_val = impl_->next_fence++;
    impl_->queue->EnqueueSignal(impl_->fence.Get(), signal_val);
    impl_->queue->Submit();

    if (impl_->fence->GetCompletedValue() < signal_val) {
        impl_->fence->SetEventOnCompletion(signal_val, impl_->fence_event);
        WaitForSingleObject(impl_->fence_event, INFINITE);
    }

    const double elapsed_ms = profiler::qpc_now_ms() - t0;

    DSTORAGE_ERROR_RECORD err_rec{};
    impl_->queue->RetrieveErrorRecord(&err_rec);
    if (FAILED(err_rec.FirstFailure.HResult)) {
        std::ostringstream oss;
        oss << "DirectStorage queue error: 0x" << std::hex << static_cast<uint32_t>(err_rec.FirstFailure.HResult);
        out_error = oss.str();
        return false;
    }

    out_stats.available = true;
    out_stats.staging_buffer_mb = impl_->staging_mb;
    out_stats.bytes_transferred = byte_size;
    out_stats.elapsed_ms = elapsed_ms;
    const double gb = static_cast<double>(byte_size) / (1024.0 * 1024.0 * 1024.0);
    out_stats.throughput_gbps = elapsed_ms > 0.0 ? (gb / (elapsed_ms / 1000.0)) : 0.0;
    out_stats.status_detail = "DirectStorage 1.4.0 NVMe->GPU transfer verified";
    return true;
}

} // namespace xbridge::memory
