#pragma once

#include <d3d12.h>
#include <dxgi1_6.h>

#include <cstdint>
#include <string>
#include <vector>

namespace xbridge::upscaling {

enum class FfxUpscalerChoice {
    None = 0,
    Auto = 1,
    Fsr3 = 2,
    Fsr4 = 3,
};

struct FfxVersionEntry {
    uint64_t id = 0;
    std::string name;
};

struct FfxUpscalerConfig {
    uint32_t max_render_width = 1920;
    uint32_t max_render_height = 1080;
    uint32_t output_width = 1920;
    uint32_t output_height = 1080;
    FfxUpscalerChoice choice = FfxUpscalerChoice::Fsr3;
};

struct FfxFrameGenConfig {
    uint32_t max_render_width = 1920;
    uint32_t max_render_height = 1080;
    uint32_t display_width = 1920;
    uint32_t display_height = 1080;
    DXGI_FORMAT backbuffer_format = DXGI_FORMAT_R8G8B8A8_UNORM;
};

struct FfxCameraBasis {
    float position[3] = { 0.0f, 0.0f, -5.0f };
    float up[3] = { 0.0f, 1.0f, 0.0f };
    float right[3] = { 1.0f, 0.0f, 0.0f };
    float forward[3] = { 0.0f, 0.0f, 1.0f };
};

class FfxBridge {
public:
    FfxBridge() = default;
    ~FfxBridge();

    FfxBridge(const FfxBridge&) = delete;
    FfxBridge& operator=(const FfxBridge&) = delete;

    bool load_dll(const std::string& dll_dir, std::string& out_error);
    [[nodiscard]] bool is_loaded() const noexcept;

    std::vector<FfxVersionEntry> query_upscale_versions(ID3D12Device* device) const;
    std::vector<FfxVersionEntry> query_framegen_versions(ID3D12Device* device) const;

    bool init_upscaler(ID3D12Device* device, const FfxUpscalerConfig& cfg, std::string& out_selected_version, std::string& out_error);
    bool dispatch_upscale(
        ID3D12GraphicsCommandList* cmd,
        ID3D12Resource* color,
        ID3D12Resource* depth,
        ID3D12Resource* motion_vectors,
        ID3D12Resource* output,
        uint32_t render_w,
        uint32_t render_h,
        uint32_t output_w,
        uint32_t output_h,
        float frame_time_ms,
        float sharpness,
        bool reset,
        uint32_t frame_index);
    void destroy_upscaler();

    bool init_framegen_swapchain(
        HWND hwnd,
        DXGI_SWAP_CHAIN_DESC1* sc_desc,
        IDXGIFactory* factory,
        ID3D12CommandQueue* game_queue,
        IDXGISwapChain4** out_swapchain,
        std::string& out_error);

    bool init_framegen(
        ID3D12Device* device,
        const FfxFrameGenConfig& cfg,
        std::string& out_selected_version,
        std::string& out_error);

    bool configure_and_prepare_framegen(
        IDXGISwapChain4* swapchain,
        ID3D12GraphicsCommandList* cmd,
        ID3D12Resource* depth,
        ID3D12Resource* motion_vectors,
        uint32_t render_w,
        uint32_t render_h,
        float frame_time_ms,
        uint64_t frame_id,
        bool fg_enabled,
        bool reset,
        const FfxCameraBasis* camera = nullptr);

    void destroy_framegen(IDXGISwapChain4* swapchain);

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace xbridge::upscaling
