#include "adaptive/controller.hpp"

#include <algorithm>
#include <cmath>

namespace xbridge::adaptive {

AdaptiveQualityController::AdaptiveQualityController(AdaptiveConfig cfg, double initial_scale)
    : cfg_(cfg)
    , current_scale_(std::clamp(initial_scale, cfg.min_render_scale, cfg.max_render_scale)) {}

double AdaptiveQualityController::update(double frame_ms, memory::MemoryPressure pressure) {
    if (smoothed_frame_ms_ <= 0.0) {
        smoothed_frame_ms_ = frame_ms;
    } else {
        smoothed_frame_ms_ = cfg_.ema_alpha * frame_ms + (1.0 - cfg_.ema_alpha) * smoothed_frame_ms_;
    }

    ++frames_since_change_;
    if (frames_since_change_ < cfg_.cooldown_frames) {
        return current_scale_;
    }

    double next_scale = current_scale_;
    const double upper_bound_ms = cfg_.target_frame_ms + cfg_.hysteresis_ms;
    const double lower_bound_ms = cfg_.target_frame_ms - cfg_.hysteresis_ms * 1.5;

    if (pressure == memory::MemoryPressure::OverBudget || pressure == memory::MemoryPressure::Critical) {
        next_scale -= cfg_.scale_step * 2.0;
    } else if (smoothed_frame_ms_ > upper_bound_ms) {
        const double overshoot = smoothed_frame_ms_ - cfg_.target_frame_ms;
        const double step = overshoot > 10.0 ? cfg_.scale_step * 2.0 : cfg_.scale_step;
        next_scale -= step;
    } else if (smoothed_frame_ms_ < lower_bound_ms && pressure == memory::MemoryPressure::Nominal) {
        next_scale += cfg_.scale_step;
    }

    next_scale = std::clamp(next_scale, cfg_.min_render_scale, cfg_.max_render_scale);
    // Quantize to 0.01 increments for clean render target dimensions.
    next_scale = std::round(next_scale * 100.0) / 100.0;

    if (std::abs(next_scale - current_scale_) >= 0.005) {
        current_scale_ = next_scale;
        frames_since_change_ = 0;
    }
    return current_scale_;
}

} // namespace xbridge::adaptive
