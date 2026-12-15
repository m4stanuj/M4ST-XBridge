#pragma once

#include "memory/vram_budget.hpp"

#include <cstdint>

namespace xbridge::adaptive {

enum class VrsPreset : uint8_t {
    Rate1x1 = 0,
    Rate1x2 = 1,
    Rate2x1 = 2,
    Rate2x2 = 3,
    AdaptiveSri = 4,
};

struct PredictiveInput {
    double last_frame_ms = 16.667;
    double camera_speed_norm = 0.0;      // 0..1 normalized camera angular/linear velocity
    double streaming_pending_mb = 0.0;   // queued PCIe/DirectStorage transfer MB
    double local_vram_usage_mb = 0.0;
    double local_vram_budget_mb = 3444.0;
    memory::MemoryPressure pressure = memory::MemoryPressure::Nominal;
};

struct PredictiveDecision {
    double render_scale = 1.0;
    VrsPreset vrs_preset = VrsPreset::Rate1x1;
    float mip_lod_bias = 0.0f;
    double predicted_frame_ms = 16.667;
};

// Predictive multi-knob controller: anticipates frame-time & VRAM spikes before overshoot.
class PredictiveController {
public:
    explicit PredictiveController(double target_frame_ms = 33.333, double initial_scale = 1.0);

    PredictiveDecision update(const PredictiveInput& in);

private:
    double target_frame_ms_ = 33.333;
    double scale_ = 1.0;
    double ema_ms_ = 0.0;
    double prev_ema_ms_ = 0.0;
    double prev_vram_mb_ = 0.0;
    uint32_t cooldown_ = 0;
};

} // namespace xbridge::adaptive
