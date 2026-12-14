#pragma once

#include "memory/vram_budget.hpp"

namespace xbridge::adaptive {

struct AdaptiveConfig {
    double target_frame_ms = 33.333; // 30 rendered FPS target
    double min_render_scale = 0.50;
    double max_render_scale = 1.00;
    double scale_step = 0.05;
    double hysteresis_ms = 2.0;
    double ema_alpha = 0.20;
    uint32_t cooldown_frames = 8;
};

class AdaptiveQualityController {
public:
    explicit AdaptiveQualityController(AdaptiveConfig cfg = {}, double initial_scale = 1.0);

    // Returns updated render_scale after observing frame_ms and VRAM pressure.
    double update(double frame_ms, memory::MemoryPressure pressure);

    [[nodiscard]] double current_scale() const noexcept { return current_scale_; }
    [[nodiscard]] double smoothed_frame_ms() const noexcept { return smoothed_frame_ms_; }

private:
    AdaptiveConfig cfg_;
    double current_scale_ = 1.0;
    double smoothed_frame_ms_ = 0.0;
    uint32_t frames_since_change_ = 0;
};

} // namespace xbridge::adaptive
