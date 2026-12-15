#include "adaptive/predictive_controller.hpp"

#include <algorithm>
#include <cmath>

namespace xbridge::adaptive {

PredictiveController::PredictiveController(double target_frame_ms, double initial_scale)
    : target_frame_ms_(target_frame_ms)
    , scale_(std::clamp(initial_scale, 0.50, 1.00)) {}

PredictiveDecision PredictiveController::update(const PredictiveInput& in) {
    if (ema_ms_ <= 0.0) {
        ema_ms_ = in.last_frame_ms;
        prev_ema_ms_ = in.last_frame_ms;
        prev_vram_mb_ = in.local_vram_usage_mb;
    } else {
        prev_ema_ms_ = ema_ms_;
        ema_ms_ = 0.25 * in.last_frame_ms + 0.75 * ema_ms_;
    }

    const double dt_slope = std::max(0.0, ema_ms_ - prev_ema_ms_);
    const double vram_slope = std::max(0.0, in.local_vram_usage_mb - prev_vram_mb_);
    prev_vram_mb_ = in.local_vram_usage_mb;

    // Predict next frame latency including derivative, camera motion burst, and PCIe streaming pressure.
    const double predicted_ms = ema_ms_ + dt_slope * 1.5 + in.camera_speed_norm * 2.5 + (in.streaming_pending_mb * 0.04);
    const double projected_vram = in.local_vram_usage_mb + vram_slope * 2.0 + in.streaming_pending_mb;
    const double safe_vram_limit = in.local_vram_budget_mb * 0.85;

    PredictiveDecision out{};
    out.predicted_frame_ms = predicted_ms;

    // Tier 1 response: Prefer Content-Adaptive SRI VRS before cutting native edge resolution.
    if (predicted_ms > target_frame_ms_ * 1.15) {
        out.vrs_preset = VrsPreset::AdaptiveSri;
    } else if (predicted_ms > target_frame_ms_ * 0.92 || in.camera_speed_norm > 0.4) {
        out.vrs_preset = VrsPreset::AdaptiveSri;
    } else {
        out.vrs_preset = VrsPreset::Rate1x1;
    }

    // Tier 2 response: Adjust mip LOD bias proactively on VRAM growth.
    if (in.pressure == memory::MemoryPressure::OverBudget || projected_vram > safe_vram_limit) {
        out.mip_lod_bias = 1.5f;
    } else if (in.pressure == memory::MemoryPressure::Critical || projected_vram > safe_vram_limit * 0.92) {
        out.mip_lod_bias = 0.75f;
    } else {
        out.mip_lod_bias = 0.0f;
    }

    // Tier 3 response: Scale internal resolution with hysteresis & cooldown.
    ++cooldown_;
    if (cooldown_ >= 6) {
        double next_scale = scale_;
        if (in.pressure == memory::MemoryPressure::OverBudget) {
            next_scale -= 0.10;
        } else if (predicted_ms > target_frame_ms_ + 1.5) {
            next_scale -= (predicted_ms > target_frame_ms_ + 8.0) ? 0.08 : 0.04;
        } else if (predicted_ms < target_frame_ms_ - 4.0 && in.pressure == memory::MemoryPressure::Nominal) {
            next_scale += 0.04;
        }
        next_scale = std::clamp(std::round(next_scale * 100.0) / 100.0, 0.50, 1.00);
        if (std::abs(next_scale - scale_) >= 0.01) {
            scale_ = next_scale;
            cooldown_ = 0;
        }
    }

    out.render_scale = scale_;
    return out;
}

} // namespace xbridge::adaptive
