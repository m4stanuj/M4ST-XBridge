#pragma once

#include "xbridge/types.hpp"

#include <cstdint>
#include <string>

namespace xbridge::runtime {

enum class HardwareTier {
    Unknown = 0,
    AmdApuSharedVram = 1,
    AmdRdna1 = 2,
    AmdRdna2LowVram = 3,
    AmdRdna2Desktop = 4,
    AmdRdna3 = 5,
    AmdRdna4 = 6,
    NonAmdDx12 = 7,
};

struct RdnaAutoProfile {
    HardwareTier tier = HardwareTier::Unknown;
    std::string tier_name;
    double safe_vram_ratio = 0.85;
    uint32_t directstorage_staging_mb = 12;
    std::string recommended_upscaler = "FSR_3_1_6";
    bool analytical_fg_supported = true;
    bool ml_fg_supported = false;
    bool async_compute_recommended = true;
    double min_render_scale = 0.50;
};

RdnaAutoProfile classify_adapter_profile(const AdapterInfo& adapter, const FeatureSupport& features);

} // namespace xbridge::runtime
