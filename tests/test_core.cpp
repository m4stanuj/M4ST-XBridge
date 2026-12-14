#include "adaptive/controller.hpp"
#include "memory/vram_budget.hpp"
#include "profiler/telemetry.hpp"

#include <cmath>
#include <cstdlib>
#include <iostream>

namespace {

#define XB_CHECK(cond)                                                                             \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::cerr << "CHECK FAILED at " << __FILE__ << ":" << __LINE__ << ": " << #cond << "\n"; \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (0)

bool approx(double a, double b, double eps = 1e-3) {
    return std::abs(a - b) <= eps;
}

void test_telemetry_metrics() {
    xbridge::profiler::TelemetryCollector col;
    for (int i = 0; i < 99; ++i) {
        col.record_frame({ static_cast<uint64_t>(i), 10.0, 1.0, 0.5, 1.0, 100, 500.0 });
    }
    // 1 slowest frame at 50.0 ms -> 1% low is 1000 / 50 = 20.0 FPS.
    col.record_frame({ 99, 50.0, 1.0, 0.5, 1.0, 100, 500.0 });

    const auto m = col.compute_metrics();
    XB_CHECK(m.count == 100);
    XB_CHECK(approx(m.avg_frame_ms, 10.4));
    XB_CHECK(approx(m.avg_rendered_fps, 1000.0 / 10.4));
    XB_CHECK(approx(m.one_percent_low_fps, 20.0));
    XB_CHECK(approx(m.max_frame_ms, 50.0));
}

void test_vram_budget_pressure() {
    xbridge::memory::VramBudgetController ctrl;
    // OS budget 4000 MB -> effective safe budget = 3400 MB
    const auto nominal = ctrl.evaluate(4000.0, 2000.0);
    XB_CHECK(nominal.pressure == xbridge::memory::MemoryPressure::Nominal);

    const auto elevated = ctrl.evaluate(4000.0, 2600.0);
    XB_CHECK(elevated.pressure == xbridge::memory::MemoryPressure::Elevated);

    const auto critical = ctrl.evaluate(4000.0, 3100.0);
    XB_CHECK(critical.pressure == xbridge::memory::MemoryPressure::Critical);

    const auto over = ctrl.evaluate(4000.0, 3500.0);
    XB_CHECK(over.pressure == xbridge::memory::MemoryPressure::OverBudget);
    XB_CHECK(approx(ctrl.recommended_streaming_headroom_mb(4000.0, 3500.0), 0.0));
}

void test_adaptive_drs_convergence() {
    xbridge::adaptive::AdaptiveQualityController drs({}, 1.0);
    // Feed high frame times (50ms -> 20 FPS, target is 33.33ms -> 30 FPS)
    for (int i = 0; i < 40; ++i) {
        drs.update(50.0, xbridge::memory::MemoryPressure::Nominal);
    }
    XB_CHECK(drs.current_scale() < 1.0);
    XB_CHECK(drs.current_scale() >= 0.5);

    // Feed low frame times (12ms) with nominal VRAM -> should scale back up toward 1.0
    const double lowered = drs.current_scale();
    for (int i = 0; i < 40; ++i) {
        drs.update(12.0, xbridge::memory::MemoryPressure::Nominal);
    }
    XB_CHECK(drs.current_scale() > lowered);
    XB_CHECK(drs.current_scale() <= 1.0);
}

} // namespace

int main() {
    test_telemetry_metrics();
    test_vram_budget_pressure();
    test_adaptive_drs_convergence();
    std::cout << "All M4ST-XBridge core unit tests passed.\n";
    return 0;
}
