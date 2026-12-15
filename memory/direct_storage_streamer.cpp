#include "memory/direct_storage_streamer.hpp"
#include "profiler/telemetry.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dstorage.h>

#include <algorithm>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace xbridge::memory {

struct DirectStorageStreamer::Impl {
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    Microsoft::WRL::ComPtr<IDStorageFactory1> factory;
    Microsoft::WRL::ComPtr<IDStorageQueue2> queue;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    HANDLE fence_event = nullptr;
    uint64_t next_fence = 1;
    uint32_t staging_mb = 12;
    bool gdeflate = false;
    bool cpu_forced = false;
    std::unordered_map<std::string, Microsoft::WRL::ComPtr<IDStorageFile>> file_cache;
};

DirectStorageStreamer::~DirectStorageStreamer() {
    shutdown();
}

bool DirectStorageStreamer::compress_gdeflate(
    const void* src,
    size_t src_bytes,
    std::vector<uint8_t>& out_compressed) {
    if (!src || src_bytes == 0) return false;
    Microsoft::WRL::ComPtr<IDStorageCompressionCodec> codec;
    if (FAILED(DStorageCreateCompressionCodec(DSTORAGE_COMPRESSION_FORMAT_GDEFLATE, 0, IID_PPV_ARGS(&codec)))) {
        return false;
    }
    const size_t bound = codec->CompressBufferBound(src_bytes);
    out_compressed.resize(bound);
    size_t actual_sz = 0;
    if (FAILED(codec->CompressBuffer(
            src, src_bytes, DSTORAGE_COMPRESSION_DEFAULT,
            out_compressed.data(), out_compressed.size(), &actual_sz))) {
        out_compressed.clear();
        return false;
    }
    out_compressed.resize(actual_sz);
    return true;
}

bool DirectStorageStreamer::init(
    ID3D12Device* device,
    uint32_t staging_buffer_mb,
    bool enable_gdeflate,
    bool disable_gpu_decompression) {
    shutdown();
    if (!device) return false;

    if (disable_gpu_decompression) {
        DSTORAGE_CONFIGURATION cfg{};
        cfg.DisableGpuDecompression = TRUE;
        DStorageSetConfiguration(&cfg);
    }

    auto* p = new Impl();
    p->device = device;
    p->staging_mb = staging_buffer_mb;
    p->gdeflate = enable_gdeflate;
    p->cpu_forced = disable_gpu_decompression;

    Microsoft::WRL::ComPtr<IDStorageFactory> base_factory;
    if (FAILED(DStorageGetFactory(IID_PPV_ARGS(&base_factory)))) {
        delete p;
        return false;
    }

    base_factory->SetStagingBufferSize(staging_buffer_mb * 1024U * 1024U);

    Microsoft::WRL::ComPtr<IDStorageQueue> base_q;
    if (SUCCEEDED(base_factory.As(&p->factory))) {
        DSTORAGE_QUEUE_DESC1 qd{};
        qd.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
        qd.Capacity = DSTORAGE_MAX_QUEUE_CAPACITY;
        qd.Priority = DSTORAGE_PRIORITY_NORMAL;
        qd.Name = enable_gdeflate ? "XBridge_GDeflateQueue" : "XBridge_FileQueue";
        qd.Device = device;
        qd.CompressionFormat = enable_gdeflate ? DSTORAGE_COMPRESSION_FORMAT_GDEFLATE : DSTORAGE_COMPRESSION_FORMAT_NONE;
        qd.UsesGaclShuffleTransform = FALSE;
        if (FAILED(p->factory->CreateQueue1(&qd, IID_PPV_ARGS(&base_q)))) {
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
        if (FAILED(base_factory->CreateQueue(&qd, IID_PPV_ARGS(&base_q)))) {
            delete p;
            return false;
        }
    }

    if (FAILED(base_q.As(&p->queue))) {
        delete p;
        return false;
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
    impl_->file_cache.clear();
    if (impl_->fence_event) {
        CloseHandle(impl_->fence_event);
        impl_->fence_event = nullptr;
    }
    delete impl_;
    impl_ = nullptr;
}

bool DirectStorageStreamer::enqueue_async_read(
    const std::string& file_path,
    uint64_t file_offset,
    uint32_t file_read_bytes,
    ID3D12Resource* dst_buffer,
    uint64_t dst_offset,
    uint32_t uncompressed_bytes,
    bool compressed_gdeflate,
    uint64_t& out_fence_val,
    std::string& out_error) {

    if (!impl_ || !impl_->queue || !dst_buffer || file_read_bytes == 0 || uncompressed_bytes == 0) {
        out_error = "DirectStorageStreamer invalid async read args.";
        return false;
    }

    Microsoft::WRL::ComPtr<IDStorageFile> ds_file;
    auto it = impl_->file_cache.find(file_path);
    if (it != impl_->file_cache.end()) {
        ds_file = it->second;
    } else {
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
        HRESULT hr = base_factory->OpenFile(wpath.c_str(), IID_PPV_ARGS(&ds_file));
        if (FAILED(hr)) {
            std::ostringstream oss;
            oss << "DirectStorage OpenFile failed: 0x" << std::hex << static_cast<uint32_t>(hr);
            out_error = oss.str();
            return false;
        }
        impl_->file_cache.emplace(file_path, ds_file);
    }

    if (compressed_gdeflate) {
        // Compressed requests must map 1:1 to a compressed block <= staging capacity.
        DSTORAGE_REQUEST req{};
        req.Options.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
        req.Options.DestinationType = DSTORAGE_REQUEST_DESTINATION_BUFFER;
        req.Options.CompressionFormat = DSTORAGE_COMPRESSION_FORMAT_GDEFLATE;
        req.Source.File.Source = ds_file.Get();
        req.Source.File.Offset = file_offset;
        req.Source.File.Size = file_read_bytes;
        req.Destination.Buffer.Resource = dst_buffer;
        req.Destination.Buffer.Offset = dst_offset;
        req.Destination.Buffer.Size = uncompressed_bytes;
        req.UncompressedSize = uncompressed_bytes;
        impl_->queue->EnqueueRequest(&req);
    } else {
        const uint32_t half_staging = std::max<uint32_t>(1U, impl_->staging_mb / 2U) * 1024U * 1024U;
        const uint32_t kMaxChunk = std::min<uint32_t>(4U * 1024U * 1024U, half_staging);
        uint64_t remaining = file_read_bytes;
        uint64_t cur_off = 0;
        while (remaining > 0) {
            const uint32_t chunk = static_cast<uint32_t>(remaining > kMaxChunk ? kMaxChunk : remaining);
            DSTORAGE_REQUEST req{};
            req.Options.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
            req.Options.DestinationType = DSTORAGE_REQUEST_DESTINATION_BUFFER;
            req.Options.CompressionFormat = DSTORAGE_COMPRESSION_FORMAT_NONE;
            req.Source.File.Source = ds_file.Get();
            req.Source.File.Offset = file_offset + cur_off;
            req.Source.File.Size = chunk;
            req.Destination.Buffer.Resource = dst_buffer;
            req.Destination.Buffer.Offset = dst_offset + cur_off;
            req.Destination.Buffer.Size = chunk;
            req.UncompressedSize = chunk;
            impl_->queue->EnqueueRequest(&req);
            cur_off += chunk;
            remaining -= chunk;
        }
    }

    out_fence_val = impl_->next_fence++;
    impl_->queue->EnqueueSignal(impl_->fence.Get(), out_fence_val);
    impl_->queue->Submit();
    return true;
}

bool DirectStorageStreamer::is_complete(uint64_t fence_val) const {
    if (!impl_ || !impl_->fence) return true;
    return impl_->fence->GetCompletedValue() >= fence_val;
}

void DirectStorageStreamer::wait_fence(uint64_t fence_val) const {
    if (!impl_ || !impl_->fence || !impl_->fence_event) return;
    if (impl_->fence->GetCompletedValue() < fence_val) {
        impl_->fence->SetEventOnCompletion(fence_val, impl_->fence_event);
        WaitForSingleObject(impl_->fence_event, INFINITE);
    }
}

bool DirectStorageStreamer::stream_file_to_buffer(
    const std::string& file_path,
    ID3D12Resource* dst_buffer,
    uint64_t dst_offset,
    uint32_t file_read_bytes,
    uint32_t uncompressed_bytes,
    bool compressed_gdeflate,
    DirectStorageStats& out_stats,
    std::string& out_error) {

    out_stats = DirectStorageStats{};
    const double t0 = profiler::qpc_now_ms();
    uint64_t fv = 0;
    if (!enqueue_async_read(
            file_path, 0, file_read_bytes, dst_buffer, dst_offset,
            uncompressed_bytes, compressed_gdeflate, fv, out_error)) {
        return false;
    }
    wait_fence(fv);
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
    out_stats.gdeflate_enabled = compressed_gdeflate;
    out_stats.cpu_fallback_forced = impl_->cpu_forced;
    out_stats.staging_buffer_mb = impl_->staging_mb;
    out_stats.compressed_bytes = file_read_bytes;
    out_stats.uncompressed_bytes = uncompressed_bytes;
    out_stats.elapsed_ms = elapsed_ms;
    const double uncomp_gb = static_cast<double>(uncompressed_bytes) / (1024.0 * 1024.0 * 1024.0);
    const double wire_gb = static_cast<double>(file_read_bytes) / (1024.0 * 1024.0 * 1024.0);
    out_stats.effective_gbps = elapsed_ms > 0.0 ? (uncomp_gb / (elapsed_ms / 1000.0)) : 0.0;
    out_stats.wire_gbps = elapsed_ms > 0.0 ? (wire_gb / (elapsed_ms / 1000.0)) : 0.0;
    out_stats.status_detail = compressed_gdeflate
        ? (impl_->cpu_forced ? "DirectStorage GDeflate CPU-Decomp" : "DirectStorage GDeflate GPU-Decomp")
        : "DirectStorage Uncompressed";
    return true;
}

} // namespace xbridge::memory
