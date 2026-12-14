#pragma once

#include <cstdint>
#include <string>

namespace xbridge::upscaling {

enum class UpscalerMode {
    Bilinear = 0,
    ContrastAdaptiveSharpen = 1,
    FidelityFX_FSR_Slot = 2,
};

struct UpscaleParams {
    uint32_t render_width = 1920;
    uint32_t render_height = 1080;
    uint32_t output_width = 1920;
    uint32_t output_height = 1080;
    float sharpness = 0.35f;
    UpscalerMode mode = UpscalerMode::ContrastAdaptiveSharpen;
};

const char* mode_name(UpscalerMode mode);

} // namespace xbridge::upscaling
