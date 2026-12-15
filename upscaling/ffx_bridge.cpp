#include "upscaling/ffx_bridge.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <ffx_api.h>
#include <ffx_api_loader.h>
#include <ffx_api_types.h>
#include <dx12/ffx_api_dx12.h>
#include <ffx_upscale.h>
#include <ffx_framegeneration.h>
#include <dx12/ffx_api_framegeneration_dx12.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <sstream>

namespace xbridge::upscaling {

namespace {
std::string ffx_err_str(const char* what, ffxReturnCode_t rc) {
    std::ostringstream oss;
    oss << what << " failed with FfxReturnCode=" << rc;
    return oss.str();
}
} // namespace

struct FfxBridge::Impl {
    HMODULE loader_mod = nullptr;
    ffxFunctions fns{};
    ffxContext upscale_ctx = nullptr;
    ffxContext swapchain_ctx = nullptr;
    ffxContext fg_ctx = nullptr;
    uint32_t upscale_output_w = 1920;
    uint32_t upscale_output_h = 1080;
    uint32_t fg_display_w = 1920;
    uint32_t fg_display_h = 1080;
    FfxApiEffectMemoryUsage upscale_mem{};
};

// Trampoline wrapper storing both fns and fg_ctx so callback never touches header.pNext.
struct FgCallbackCtx {
    ffxFunctions* fns = nullptr;
    ffxContext* fg_ctx = nullptr;
};

static FgCallbackCtx g_fg_cb_ctx{};

static ffxReturnCode_t fg_dispatch_trampoline(ffxDispatchDescFrameGeneration* params, void* pUserCtx) {
    auto* ctx = static_cast<FgCallbackCtx*>(pUserCtx);
    if (!ctx || !ctx->fns || !ctx->fns->Dispatch || !ctx->fg_ctx) {
        return FFX_API_RETURN_ERROR;
    }
    return ctx->fns->Dispatch(ctx->fg_ctx, &params->header);
}

FfxBridge::~FfxBridge() {
    destroy_upscaler();
    if (impl_) {
        if (impl_->fg_ctx && impl_->fns.DestroyContext) {
            impl_->fns.DestroyContext(&impl_->fg_ctx, nullptr);
        }
        if (impl_->swapchain_ctx && impl_->fns.DestroyContext) {
            impl_->fns.DestroyContext(&impl_->swapchain_ctx, nullptr);
        }
        if (impl_->loader_mod) {
            FreeLibrary(impl_->loader_mod);
        }
        delete impl_;
        impl_ = nullptr;
    }
}

bool FfxBridge::load_dll(const std::string& dll_dir, std::string& out_error) {
    if (impl_ && impl_->loader_mod) return true;
    if (!impl_) impl_ = new Impl();

    const std::filesystem::path loader_path = std::filesystem::path(dll_dir) / "amd_fidelityfx_loader_dx12.dll";
    HMODULE mod = LoadLibraryW(loader_path.wstring().c_str());
    if (!mod) {
        mod = LoadLibraryW(L"amd_fidelityfx_loader_dx12.dll");
    }
    if (!mod) {
        out_error = "Failed to load amd_fidelityfx_loader_dx12.dll from " + dll_dir;
        return false;
    }

    ffxLoadFunctions(&impl_->fns, mod);
    if (!impl_->fns.CreateContext || !impl_->fns.DestroyContext || !impl_->fns.Dispatch || !impl_->fns.Query || !impl_->fns.Configure) {
        FreeLibrary(mod);
        out_error = "Failed to resolve ffx* entry points in amd_fidelityfx_loader_dx12.dll";
        return false;
    }
    impl_->loader_mod = mod;
    return true;
}

bool FfxBridge::is_loaded() const noexcept {
    return impl_ && impl_->loader_mod != nullptr;
}

std::vector<FfxVersionEntry> FfxBridge::query_upscale_versions(ID3D12Device* device) const {
    std::vector<FfxVersionEntry> out;
    if (!is_loaded() || !device) return out;

    uint64_t count = 0;
    ffxQueryDescGetVersions q{};
    q.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    q.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    q.device = device;
    q.outputCount = &count;
    if (impl_->fns.Query(nullptr, &q.header) != FFX_API_RETURN_OK || count == 0) {
        return out;
    }

    std::vector<uint64_t> ids(count);
    std::vector<const char*> names(count);
    q.versionIds = ids.data();
    q.versionNames = names.data();
    if (impl_->fns.Query(nullptr, &q.header) == FFX_API_RETURN_OK) {
        for (uint64_t i = 0; i < count; ++i) {
            out.push_back({ ids[i], names[i] ? std::string(names[i]) : std::string("unknown") });
        }
    }
    return out;
}

std::vector<FfxVersionEntry> FfxBridge::query_framegen_versions(ID3D12Device* device) const {
    std::vector<FfxVersionEntry> out;
    if (!is_loaded() || !device) return out;

    uint64_t count = 0;
    ffxQueryDescGetVersions q{};
    q.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    q.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
    q.device = device;
    q.outputCount = &count;
    if (impl_->fns.Query(nullptr, &q.header) != FFX_API_RETURN_OK || count == 0) {
        return out;
    }

    std::vector<uint64_t> ids(count);
    std::vector<const char*> names(count);
    q.versionIds = ids.data();
    q.versionNames = names.data();
    if (impl_->fns.Query(nullptr, &q.header) == FFX_API_RETURN_OK) {
        for (uint64_t i = 0; i < count; ++i) {
            out.push_back({ ids[i], names[i] ? std::string(names[i]) : std::string("unknown") });
        }
    }
    return out;
}

bool FfxBridge::init_upscaler(
    ID3D12Device* device,
    const FfxUpscalerConfig& cfg,
    std::string& out_selected_version,
    std::string& out_error) {

    destroy_upscaler();
    if (!is_loaded() || !device) {
        out_error = "FfxBridge not loaded or invalid device.";
        return false;
    }

    const auto versions = query_upscale_versions(device);
    uint64_t override_id = 0;
    bool use_override = false;
    if (cfg.choice == FfxUpscalerChoice::Fsr3 || cfg.choice == FfxUpscalerChoice::Fsr4) {
        const char* prefix = (cfg.choice == FfxUpscalerChoice::Fsr3) ? "3." : "4.";
        for (const auto& v : versions) {
            if (v.name.rfind(prefix, 0) == 0) {
                override_id = v.id;
                use_override = true;
                out_selected_version = v.name;
                break;
            }
        }
    }

    ffxCreateBackendDX12Desc backend{};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    backend.device = device;

    ffxCreateContextDescUpscaleVersion ver{};
    ver.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
    ver.version = FFX_UPSCALER_VERSION;
    ver.header.pNext = &backend.header;

    ffxOverrideVersion ovr{};
    ovr.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
    ovr.versionId = override_id;
    ovr.header.pNext = &ver.header;

    ffxCreateContextDescUpscale desc{};
    desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    desc.flags = FFX_UPSCALE_ENABLE_AUTO_EXPOSURE | FFX_UPSCALE_ENABLE_DYNAMIC_RESOLUTION;
    desc.maxRenderSize = { cfg.max_render_width, cfg.max_render_height };
    desc.maxUpscaleSize = { cfg.output_width, cfg.output_height };
    desc.header.pNext = use_override ? &ovr.header : &ver.header;

    ffxReturnCode_t rc = impl_->fns.CreateContext(&impl_->upscale_ctx, &desc.header, nullptr);
    if (rc != FFX_API_RETURN_OK) {
        out_error = ffx_err_str("ffxCreateContext(Upscale)", rc);
        return false;
    }

    ffxQueryGetProviderVersion pv{};
    pv.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    if (impl_->fns.Query(&impl_->upscale_ctx, &pv.header) == FFX_API_RETURN_OK && pv.versionName) {
        out_selected_version = pv.versionName;
    }

    impl_->upscale_output_w = cfg.output_width;
    impl_->upscale_output_h = cfg.output_height;
    return true;
}

bool FfxBridge::dispatch_upscale(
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
    uint32_t frame_index) {

    if (!is_loaded() || !impl_->upscale_ctx || !cmd || !color || !depth || !motion_vectors || !output) {
        return false;
    }

    int32_t phase_count = 8;
    ffxQueryDescUpscaleGetJitterPhaseCount jp{};
    jp.header.type = FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTERPHASECOUNT;
    jp.renderWidth = render_w;
    jp.displayWidth = output_w;
    jp.pOutPhaseCount = &phase_count;
    impl_->fns.Query(&impl_->upscale_ctx, &jp.header);

    float jx = 0.0f, jy = 0.0f;
    ffxQueryDescUpscaleGetJitterOffset jo{};
    jo.header.type = FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTEROFFSET;
    jo.index = static_cast<int32_t>(frame_index % static_cast<uint32_t>(std::max(1, phase_count)));
    jo.phaseCount = phase_count;
    jo.pOutX = &jx;
    jo.pOutY = &jy;
    impl_->fns.Query(&impl_->upscale_ctx, &jo.header);

    ffxDispatchDescUpscale disp{};
    disp.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
    disp.commandList = cmd;
    disp.color = ffxApiGetResourceDX12(color, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    disp.depth = ffxApiGetResourceDX12(depth, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    disp.motionVectors = ffxApiGetResourceDX12(motion_vectors, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    disp.output = ffxApiGetResourceDX12(output, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    disp.jitterOffset = { -jx, -jy };
    disp.motionVectorScale = { static_cast<float>(render_w), static_cast<float>(render_h) };
    disp.renderSize = { render_w, render_h };
    disp.upscaleSize = { output_w, output_h };
    disp.enableSharpening = sharpness > 0.0f;
    disp.sharpness = std::clamp(sharpness, 0.0f, 1.0f);
    disp.frameTimeDelta = std::max(0.1f, frame_time_ms);
    disp.preExposure = 1.0f;
    disp.reset = reset;
    disp.cameraNear = 0.1f;
    disp.cameraFar = 1000.0f;
    disp.cameraFovAngleVertical = 1.04719755f; // 60 deg
    disp.viewSpaceToMetersFactor = 1.0f;
    disp.flags = FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB;

    return impl_->fns.Dispatch(&impl_->upscale_ctx, &disp.header) == FFX_API_RETURN_OK;
}

void FfxBridge::destroy_upscaler() {
    if (impl_ && impl_->upscale_ctx && impl_->fns.DestroyContext) {
        impl_->fns.DestroyContext(&impl_->upscale_ctx, nullptr);
        impl_->upscale_ctx = nullptr;
    }
}

bool FfxBridge::init_framegen_swapchain(
    HWND hwnd,
    DXGI_SWAP_CHAIN_DESC1* sc_desc,
    IDXGIFactory* factory,
    ID3D12CommandQueue* game_queue,
    IDXGISwapChain4** out_swapchain,
    std::string& out_error) {

    if (!is_loaded() || !hwnd || !sc_desc || !factory || !game_queue || !out_swapchain) {
        out_error = "Invalid arguments for init_framegen_swapchain.";
        return false;
    }

    ffxCreateContextDescFrameGenerationSwapChainVersionDX12 ver{};
    ver.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_DX12;
    ver.version = FFX_FRAMEGENERATION_SWAPCHAIN_DX12_VERSION;

    ffxCreateContextDescFrameGenerationSwapChainForHwndDX12 desc{};
    desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_FOR_HWND_DX12;
    desc.header.pNext = &ver.header;
    desc.hwnd = hwnd;
    desc.desc = sc_desc;
    desc.fullscreenDesc = nullptr;
    desc.dxgiFactory = factory;
    desc.gameQueue = game_queue;
    desc.swapchain = out_swapchain;

    const ffxReturnCode_t rc = impl_->fns.CreateContext(&impl_->swapchain_ctx, &desc.header, nullptr);
    if (rc != FFX_API_RETURN_OK) {
        out_error = ffx_err_str("ffxCreateContext(FGSwapChain)", rc);
        return false;
    }
    return true;
}

bool FfxBridge::init_framegen(
    ID3D12Device* device,
    const FfxFrameGenConfig& cfg,
    std::string& out_selected_version,
    std::string& out_error) {

    if (!is_loaded() || !device) {
        out_error = "FfxBridge not loaded or invalid device.";
        return false;
    }

    // RX 6500M (RDNA 2) supports FSR 3.1.x analytical FG, NOT FSR 4.0.x ML FG (RX 9000+ only).
    const auto versions = query_framegen_versions(device);
    uint64_t override_id = 0;
    bool use_override = false;
    for (const auto& v : versions) {
        if (v.name.rfind("3.", 0) == 0) {
            override_id = v.id;
            use_override = true;
            out_selected_version = v.name;
            break;
        }
    }

    ffxCreateBackendDX12Desc backend{};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    backend.device = device;

    ffxCreateContextDescFrameGenerationVersion ver{};
    ver.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION;
    ver.version = FFX_FRAMEGENERATION_VERSION;
    ver.header.pNext = &backend.header;

    ffxOverrideVersion ovr{};
    ovr.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
    ovr.versionId = override_id;
    ovr.header.pNext = &ver.header;

    ffxCreateContextDescFrameGeneration desc{};
    desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
    desc.flags = 0;
    desc.displaySize = { cfg.display_width, cfg.display_height };
    desc.maxRenderSize = { cfg.max_render_width, cfg.max_render_height };
    desc.backBufferFormat = ffxApiGetSurfaceFormatDX12(cfg.backbuffer_format);
    desc.header.pNext = use_override ? &ovr.header : &ver.header;

    const ffxReturnCode_t rc = impl_->fns.CreateContext(&impl_->fg_ctx, &desc.header, nullptr);
    if (rc != FFX_API_RETURN_OK) {
        out_error = ffx_err_str("ffxCreateContext(FrameGeneration)", rc);
        return false;
    }

    ffxQueryGetProviderVersion pv{};
    pv.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    if (impl_->fns.Query(&impl_->fg_ctx, &pv.header) == FFX_API_RETURN_OK && pv.versionName) {
        out_selected_version = pv.versionName;
    }

    impl_->fg_display_w = cfg.display_width;
    impl_->fg_display_h = cfg.display_height;
    g_fg_cb_ctx.fns = &impl_->fns;
    g_fg_cb_ctx.fg_ctx = &impl_->fg_ctx;
    return true;
}

bool FfxBridge::configure_and_prepare_framegen(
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
    const FfxCameraBasis* camera) {

    if (!is_loaded() || !impl_->fg_ctx || !swapchain || !cmd || !depth || !motion_vectors) {
        return false;
    }

    ffxConfigureDescFrameGeneration cfg{};
    cfg.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
    cfg.swapChain = swapchain;
    cfg.frameGenerationEnabled = fg_enabled;
    cfg.allowAsyncWorkloads = false;
    cfg.frameGenerationCallback = fg_dispatch_trampoline;
    cfg.frameGenerationCallbackUserContext = &g_fg_cb_ctx;
    cfg.generationRect = { 0, 0, static_cast<int32_t>(impl_->fg_display_w), static_cast<int32_t>(impl_->fg_display_h) };
    cfg.frameID = frame_id;

    if (impl_->fns.Configure(&impl_->fg_ctx, &cfg.header) != FFX_API_RETURN_OK) {
        return false;
    }

    const FfxCameraBasis default_cam{};
    const FfxCameraBasis& cam = camera ? *camera : default_cam;

    ffxDispatchDescFrameGenerationPrepareV2 prep{};
    prep.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
    prep.frameID = frame_id;
    prep.commandList = cmd;
    prep.renderSize = { render_w, render_h };
    prep.motionVectorScale = { static_cast<float>(render_w), static_cast<float>(render_h) };
    prep.frameTimeDelta = std::max(0.1f, frame_time_ms);
    prep.reset = reset;
    prep.cameraNear = 0.1f;
    prep.cameraFar = 1000.0f;
    prep.cameraFovAngleVertical = 1.04719755f;
    prep.viewSpaceToMetersFactor = 1.0f;
    prep.depth = ffxApiGetResourceDX12(depth, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    prep.motionVectors = ffxApiGetResourceDX12(motion_vectors, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    for (int i = 0; i < 3; ++i) {
        prep.cameraPosition[i] = cam.position[i];
        prep.cameraUp[i] = cam.up[i];
        prep.cameraRight[i] = cam.right[i];
        prep.cameraForward[i] = cam.forward[i];
    }

    return impl_->fns.Dispatch(&impl_->fg_ctx, &prep.header) == FFX_API_RETURN_OK;
}

void FfxBridge::destroy_framegen(IDXGISwapChain4* swapchain) {
    if (!impl_) return;
    if (impl_->fg_ctx && impl_->fns.Configure && swapchain) {
        ffxConfigureDescFrameGeneration cfg{};
        cfg.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
        cfg.swapChain = swapchain;
        cfg.frameGenerationEnabled = false;
        impl_->fns.Configure(&impl_->fg_ctx, &cfg.header);
    }
    if (impl_->fg_ctx && impl_->fns.DestroyContext) {
        impl_->fns.DestroyContext(&impl_->fg_ctx, nullptr);
        impl_->fg_ctx = nullptr;
    }
    if (impl_->swapchain_ctx && impl_->fns.DestroyContext) {
        impl_->fns.DestroyContext(&impl_->swapchain_ctx, nullptr);
        impl_->swapchain_ctx = nullptr;
    }
}

} // namespace xbridge::upscaling
