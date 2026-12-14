#include "runtime/rdna_profiles.hpp"

namespace xbridge::runtime {

RdnaAutoProfile classify_adapter_profile(const AdapterInfo& adapter, const FeatureSupport& features) {
    RdnaAutoProfile p{};
    const uint64_t vram_mb = adapter.dedicated_vram_bytes / (1024ULL * 1024ULL);

    if (!adapter.is_amd) {
        p.tier = HardwareTier::NonAmdDx12;
        p.tier_name = "Generic_DX12";
        p.safe_vram_ratio = vram_mb <= 4500 ? 0.85 : 0.90;
        p.directstorage_staging_mb = vram_mb <= 4500 ? 12 : 32;
        p.recommended_upscaler = "FSR_3_1_6";
        p.analytical_fg_supported = true;
        p.ml_fg_supported = false;
        p.async_compute_recommended = true;
        p.min_render_scale = 0.50;
        return p;
    }

    // Integrated AMD APU (UMA or < 1536 MB dedicated VRAM)
    if (features.uma || !adapter.is_discrete || vram_mb < 1536) {
        p.tier = HardwareTier::AmdApuSharedVram;
        p.tier_name = "AMD_APU_SharedVRAM";
        p.safe_vram_ratio = 0.75;
        p.directstorage_staging_mb = 8;
        p.recommended_upscaler = "FSR_3_1_6";
        p.analytical_fg_supported = true;
        p.ml_fg_supported = false;
        p.async_compute_recommended = false; // Shared memory bandwidth sensitive
        p.min_render_scale = 0.50;
        return p;
    }

    // RDNA 1 (Navi 10/14, no hardware DXR or Mesh Shaders)
    if (features.raytracing_tier == 0 && features.mesh_shader_tier == 0) {
        p.tier = HardwareTier::AmdRdna1;
        p.tier_name = "AMD_RDNA1";
        p.safe_vram_ratio = vram_mb <= 4500 ? 0.85 : 0.90;
        p.directstorage_staging_mb = vram_mb <= 4500 ? 12 : 24;
        p.recommended_upscaler = "FSR_3_1_6";
        p.analytical_fg_supported = true;
        p.ml_fg_supported = false;
        p.async_compute_recommended = true;
        p.min_render_scale = 0.50;
        return p;
    }

    // RDNA 4 (Navi 4x: DeviceId >= 0x7550 heuristic when paired with DXR 1.1+ / WMMA FP8)
    if (adapter.device_id >= 0x7550) {
        p.tier = HardwareTier::AmdRdna4;
        p.tier_name = "AMD_RDNA4";
        p.safe_vram_ratio = 0.90;
        p.directstorage_staging_mb = 32;
        p.recommended_upscaler = "FSR_4_1_2";
        p.analytical_fg_supported = true;
        p.ml_fg_supported = true;
        p.async_compute_recommended = true;
        p.min_render_scale = 0.50;
        return p;
    }

    // RDNA 3 (Navi 3x: DeviceId 0x7440..0x74FF)
    if (adapter.device_id >= 0x7440 && adapter.device_id < 0x7550) {
        p.tier = HardwareTier::AmdRdna3;
        p.tier_name = "AMD_RDNA3";
        p.safe_vram_ratio = vram_mb <= 8500 ? 0.88 : 0.90;
        p.directstorage_staging_mb = 32;
        p.recommended_upscaler = "FSR_3_1_6";
        p.analytical_fg_supported = true;
        p.ml_fg_supported = false;
        p.async_compute_recommended = true;
        p.min_render_scale = 0.50;
        return p;
    }

    // RDNA 2 (Navi 2x: RX 6500M = 0x743f, Navi 21/22/23 = 0x73xx)
    if (vram_mb <= 4500) {
        p.tier = HardwareTier::AmdRdna2LowVram;
        p.tier_name = "AMD_RDNA2_LowVRAM_4GB";
        p.safe_vram_ratio = 0.85;
        p.directstorage_staging_mb = 12;
        p.recommended_upscaler = "FSR_3_1_6";
        p.analytical_fg_supported = true;
        p.ml_fg_supported = false;
        p.async_compute_recommended = true;
        p.min_render_scale = 0.50;
        return p;
    }

    p.tier = HardwareTier::AmdRdna2Desktop;
    p.tier_name = "AMD_RDNA2_HighVRAM";
    p.safe_vram_ratio = 0.90;
    p.directstorage_staging_mb = 32;
    p.recommended_upscaler = "FSR_3_1_6";
    p.analytical_fg_supported = true;
    p.ml_fg_supported = false;
    p.async_compute_recommended = true;
    p.min_render_scale = 0.59;
    return p;
}

} // namespace xbridge::runtime
