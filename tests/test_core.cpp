#include "adaptive/controller.hpp"
#include "memory/residency_manager.hpp"
#include "memory/vram_budget.hpp"
#include "profiler/telemetry.hpp"
#include "runtime/gdk_shim.hpp"

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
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

void test_lru_residency_manager() {
    xbridge::memory::LruResidencyManager mgr(nullptr);
    const uint64_t pinned = mgr.register_resource(nullptr, 1000, xbridge::memory::ResidencyPriority::PinnedHigh, "rt_main");
    const uint64_t cold_tex = mgr.register_resource(nullptr, 600, xbridge::memory::ResidencyPriority::StreamingLow, "tex_cold");
    const uint64_t warm_tex = mgr.register_resource(nullptr, 600, xbridge::memory::ResidencyPriority::Standard, "tex_warm");

    mgr.mark_used(pinned, 10, 10);
    mgr.mark_used(cold_tex, 2, 2);
    mgr.mark_used(warm_tex, 9, 9);

    // Total resident = 2200; enforce 1600 with completed_fence = 10 -> should evict cold_tex (600 bytes) first!
    const uint64_t evicted = mgr.enforce_budget(1600, 10);
    XB_CHECK(evicted == 600);
    XB_CHECK(mgr.stats().resident_bytes == 1600);
    XB_CHECK(mgr.stats().total_evictions == 1);

    // Bring cold_tex back resident
    XB_CHECK(mgr.ensure_resident(cold_tex, 11, 11));
    XB_CHECK(mgr.stats().resident_bytes == 2200);
    XB_CHECK(mgr.stats().total_make_residents == 1);
}

void test_gdk_shim_task_queue_and_async() {
    using namespace xbridge::runtime::gdk;
    XTaskQueueHandle q = nullptr;
    XB_CHECK(create_task_queue(QueueDispatchMode::ThreadPool, QueueDispatchMode::Manual, &q));
    XB_CHECK(q != nullptr);

    std::atomic<bool> callback_ran{ false };
    XAsyncBlock block{};
    block.queue = q;
    block.context = &callback_ran;
    block.callback = [](XAsyncBlock* a) {
        static_cast<std::atomic<bool>*>(a->context)->store(true);
    };

    XB_CHECK(async_run(&block, [](std::vector<uint8_t>& out) -> int32_t {
        const uint32_t val = 0xCAFEBABE;
        out.resize(sizeof(val));
        std::memcpy(out.data(), &val, sizeof(val));
        return 0;
    }));

    XB_CHECK(async_get_status(&block, true) == 0);
    // Drain manual completion port
    const uint32_t drained = dispatch_manual_queue(q, true);
    XB_CHECK(drained == 1);
    XB_CHECK(callback_ran.load());

    uint32_t got = 0;
    size_t written = 0;
    XB_CHECK(async_get_result(&block, &got, sizeof(got), &written));
    XB_CHECK(written == sizeof(got));
    XB_CHECK(got == 0xCAFEBABE);

    void* p = xmem_alloc(256, 64);
    XB_CHECK(p != nullptr);
    XB_CHECK((reinterpret_cast<uintptr_t>(p) % 64) == 0);
    XB_CHECK(xmem_query_stats().active_allocations >= 1);
    xmem_free(p);

    close_task_queue(q);
}

} // namespace

int main() {
    test_telemetry_metrics();
    test_vram_budget_pressure();
    test_adaptive_drs_convergence();
    test_lru_residency_manager();
    test_gdk_shim_task_queue_and_async();
    std::cout << "All M4ST-XBridge core unit tests passed.\n";
    return 0;
}
