#include "upscaling/upscaler.hpp"

namespace xbridge::upscaling {

const char* mode_name(UpscalerMode mode) {
    switch (mode) {
    case UpscalerMode::Bilinear: return "Bilinear";
    case UpscalerMode::ContrastAdaptiveSharpen: return "ContrastAdaptiveSharpen";
    case UpscalerMode::FidelityFX_FSR_Slot: return "FidelityFX_FSR_Slot";
    default: return "Unknown";
    }
}

} // namespace xbridge::upscaling
