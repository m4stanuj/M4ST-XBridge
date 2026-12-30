#include "adaptive/controller.hpp"
#include "adaptive/predictive_controller.hpp"
#include "memory/direct_storage_streamer.hpp"
#include "memory/residency_manager.hpp"
#include "memory/transient_allocator.hpp"
#include "xbridge_vram_guard.hpp"
#include "memory/vram_budget.hpp"
#include "profiler/amd_adl_telemetry.hpp"
#include "profiler/telemetry.hpp"
#include "runtime/capability_probe.hpp"
#include "runtime/gdk_shim.hpp"
#include "runtime/rdna_profiles.hpp"
#include "runtime/scarlett_compat/sk_pso.h"
#include "runtime/scarlett_compat/sk_topology.h"
#include "shader/shader_cache.hpp"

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

void test_scarlett_pso_and_topology_translation() {
    // Verify Xbox QUADLIST (19) -> PC TRIANGLELIST (4) + index draw planner
    const sk_topology_map m = sk_topology_map_xs(SK_XS_TOPOLOGY_QUADLIST);
    XB_CHECK(m.pc_topology == SK_PC_TOPOLOGY_TRIANGLELIST);
    XB_CHECK(m.kind == SK_TOPOLOGY_QUAD_LIST);

    sk_topology_draw draws[SK_TOPOLOGY_MAX_DRAWS]{};
    const int n = sk_topology_plan_draws(m.kind, 8, draws, SK_TOPOLOGY_MAX_DRAWS);
    XB_CHECK(n == 1);
    XB_CHECK(draws[0].index_count == 12); // 2 quads * 6 indices

    // Verify Xbox PSO subobject stream translation (AS=23 -> 24, MS=24 -> 25, CACHED_PSO=19 dropped, VS/PS replaced)
    uint8_t console_stream[128]{};
    uint32_t off = 0;
    auto push_subobj = [&](uint32_t type, uint32_t payload_at, uint32_t payload_bytes, uint64_t val0, uint64_t val1) {
        std::memcpy(console_stream + off, &type, 4);
        if (payload_bytes >= 8) std::memcpy(console_stream + off + payload_at, &val0, 8);
        if (payload_bytes >= 16) std::memcpy(console_stream + off + payload_at + 8, &val1, 8);
        off = (off + payload_at + payload_bytes + 7u) & ~7u;
    };

    const uint8_t fake_vs[16] = { 1, 2, 3, 4 };
    const uint8_t fake_ps[16] = { 5, 6, 7, 8 };
    int fake_rs = 42;
    push_subobj(0, 8, 8, 0x1111, 0);               // Root signature
    push_subobj(1, 8, 16, 0x2222, 64);             // VS
    push_subobj(2, 8, 16, 0x3333, 64);             // PS
    push_subobj(19, 8, 16, 0x4444, 128);           // CACHED_PSO (should be dropped)
    push_subobj(23, 8, 16, 0, 0);                  // Empty AS (should renumber 23 -> 24)

    sk_pso_resolvers res{};
    res.root_signature = &fake_rs;
    res.vs = fake_vs;
    res.vs_bytes = sizeof(fake_vs);
    res.ps = fake_ps;
    res.ps_bytes = sizeof(fake_ps);

    uint8_t pc_stream[SK_PSO_OUT_CAPACITY]{};
    size_t out_len = 0;
    sk_pso_report report{};
    XB_CHECK(sk_pso_translate(console_stream, off, &res, pc_stream, sizeof(pc_stream), &out_len, &report));
    XB_CHECK(report.complete == 1);
    XB_CHECK(report.replaced == 3);
    XB_CHECK(report.dropped == 1);
    XB_CHECK(report.renumbered == 1);
    XB_CHECK(report.blocked == 0);
}

void test_universal_rdna_profile_classifier() {
    using namespace xbridge::runtime;
    xbridge::AdapterInfo rx6500m{};
    rx6500m.vendor_id = 0x1002;
    rx6500m.device_id = 0x743f;
    rx6500m.is_amd = true;
    rx6500m.is_discrete = true;
    rx6500m.dedicated_vram_bytes = 4051ULL * 1024ULL * 1024ULL;
    xbridge::FeatureSupport fs_rdna2{};
    fs_rdna2.raytracing_tier = 11;
    fs_rdna2.mesh_shader_tier = 10;

    const auto p6500 = classify_adapter_profile(rx6500m, fs_rdna2);
    XB_CHECK(p6500.tier == HardwareTier::AmdRdna2LowVram);
    XB_CHECK(p6500.directstorage_staging_mb == 12);
    XB_CHECK(!p6500.ml_fg_supported);
    XB_CHECK(p6500.analytical_fg_supported);

    xbridge::AdapterInfo apu{};
    apu.vendor_id = 0x1002;
    apu.device_id = 0x1638;
    apu.is_amd = true;
    apu.is_discrete = false;
    apu.dedicated_vram_bytes = 496ULL * 1024ULL * 1024ULL;
    xbridge::FeatureSupport fs_apu{};
    fs_apu.uma = true;
    const auto papu = classify_adapter_profile(apu, fs_apu);
    XB_CHECK(papu.tier == HardwareTier::AmdApuSharedVram);
    XB_CHECK(papu.directstorage_staging_mb == 8);
    XB_CHECK(!papu.async_compute_recommended);

    xbridge::AdapterInfo rdna4{};
    rdna4.vendor_id = 0x1002;
    rdna4.device_id = 0x7550;
    rdna4.is_amd = true;
    rdna4.is_discrete = true;
    rdna4.dedicated_vram_bytes = 16384ULL * 1024ULL * 1024ULL;
    const auto prdna4 = classify_adapter_profile(rdna4, fs_rdna2);
    XB_CHECK(prdna4.tier == HardwareTier::AmdRdna4);
    XB_CHECK(prdna4.ml_fg_supported);
}

void test_shader_dedup_and_predictive_ctrl() {
    xbridge::shader::ShaderPermutationRegistry reg;
    bool dedup = false;
    xbridge::shader::PermutationKey k1{ 0x111, 0x222, 0, 28, 1 };
    const uint64_t h1 = reg.register_or_reuse(k1, "open_world_base", dedup);
    XB_CHECK(!dedup);
    const uint64_t h2 = reg.register_or_reuse(k1, "open_world_dup", dedup);
    XB_CHECK(dedup && h1 == h2);
    XB_CHECK(reg.stats().unique_permutations == 1 && reg.stats().deduplicated_hits == 1);

    xbridge::adaptive::PredictiveController pctrl(33.333, 1.0);
    xbridge::adaptive::PredictiveInput pin{};
    pin.last_frame_ms = 40.0;
    pin.camera_speed_norm = 0.8;
    pin.streaming_pending_mb = 64.0;
    pin.local_vram_usage_mb = 3100.0;
    pin.local_vram_budget_mb = 3444.0;
    pin.pressure = xbridge::memory::MemoryPressure::Critical;
    const auto dec = pctrl.update(pin);
    XB_CHECK(dec.vrs_preset == xbridge::adaptive::VrsPreset::AdaptiveSri);
    XB_CHECK(dec.mip_lod_bias > 0.0f);

    xbridge::profiler::AmdAdlTelemetry adl;
    if (adl.init("6500M")) {
        const auto s = adl.sample();
        std::cout << "[ADL Probe] " << s.adapter_name
                  << " | Edge=" << s.edge_temp_c << "C"
                  << " Hotspot=" << s.hotspot_temp_c << "C"
                  << " GFX=" << s.gfx_clock_mhz << "MHz"
                  << " MEM=" << s.mem_clock_mhz << "MHz"
                  << " Power=" << s.asic_power_w << "W\n";
    }
}

} // namespace

int main() {
    test_telemetry_metrics();
    test_vram_budget_pressure();
    test_adaptive_drs_convergence();
    test_lru_residency_manager();
    test_gdk_shim_task_queue_and_async();
    test_scarlett_pso_and_topology_translation();
    test_universal_rdna_profile_classifier();
    test_shader_dedup_and_predictive_ctrl();
    {
        // GDeflate real compression verification
        std::vector<uint8_t> raw(256 * 1024);
        for (size_t i = 0; i < raw.size(); ++i) {
            raw[i] = static_cast<uint8_t>(((i * 13u) ^ (i >> 4)) & 0x7Fu);
        }
        std::vector<uint8_t> comp;
        XB_CHECK(xbridge::memory::DirectStorageStreamer::compress_gdeflate(raw.data(), raw.size(), comp));
        XB_CHECK(!comp.empty() && comp.size() < raw.size());

        // Real GPU TransientAliasedPool verification on D3D12 device
        Microsoft::WRL::ComPtr<IDXGIFactory6> f;
        Microsoft::WRL::ComPtr<IDXGIAdapter4> ad;
        xbridge::AdapterInfo info{};
        if (xbridge::runtime::select_best_adapter(-1, f, ad, info)) {
            Microsoft::WRL::ComPtr<ID3D12Device> dev;
            if (SUCCEEDED(D3D12CreateDevice(ad.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&dev)))) {
                D3D12MA::ALLOCATOR_DESC adesc{};
                adesc.pDevice = dev.Get();
                adesc.pAdapter = ad.Get();
                Microsoft::WRL::ComPtr<D3D12MA::Allocator> alloc;
                if (SUCCEEDED(D3D12MA::CreateAllocator(&adesc, &alloc))) {
                    auto mk_desc = [](DXGI_FORMAT fmt) {
                        D3D12_RESOURCE_DESC d{};
                        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
                        d.Width = 1920;
                        d.Height = 1080;
                        d.DepthOrArraySize = 1;
                        d.MipLevels = 1;
                        d.Format = fmt;
                        d.SampleDesc.Count = 1;
                        d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
                        return d;
                    };
                    std::vector<xbridge::memory::TransientResourceSpec> specs = {
                        { "T0", mk_desc(DXGI_FORMAT_R16G16B16A16_FLOAT), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, 0, 0 },
                        { "T1", mk_desc(DXGI_FORMAT_R8_UNORM), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, 1, 2 },
                        { "T2", mk_desc(DXGI_FORMAT_R8G8B8A8_UNORM), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, 3, 3 },
                    };
                    xbridge::memory::TransientAliasedPool pool;
                    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> res;
                    xbridge::memory::TransientAliasingStats st{};
                    XB_CHECK(pool.build(dev.Get(), alloc.Get(), specs, res, st));
                    XB_CHECK(res.size() == 3 && st.saved_bytes > 0 && st.aliased_heap_bytes < st.unaliased_total_bytes);
                }
            }
        }
    }
    {
        DXGI_ADAPTER_DESC1 rx{};
        rx.VendorId = 0x1002u;
        rx.DeviceId = 0x743Fu;
        rx.DedicatedVideoMemory = 4051ULL * 1024ULL * 1024ULL;
        const auto prof = m4st::xbridge::ClassifyAdapterProfile(rx);
        XB_CHECK(std::string(prof.tier_name) == "AMD_RDNA2_LowVRAM_4GB");
        XB_CHECK(prof.directstorage_staging_mb == 12);
        XB_CHECK(std::string(prof.recommended_upscaler) == "FSR_3_1_6");

        m4st::xbridge::VramBudgetController guard;
        XB_CHECK(guard.evaluate(3444.0, 1000.0).pressure == m4st::xbridge::MemoryPressure::Nominal);
        XB_CHECK(guard.evaluate(3444.0, 2300.0).pressure == m4st::xbridge::MemoryPressure::Elevated);
        XB_CHECK(guard.evaluate(3444.0, 2750.0).pressure == m4st::xbridge::MemoryPressure::Critical);
        XB_CHECK(guard.evaluate(3444.0, 3000.0).pressure == m4st::xbridge::MemoryPressure::OverBudget);

        DXGI_ADAPTER_DESC1 nv4g{};
        nv4g.VendorId = 0x10DEu;
        nv4g.DedicatedVideoMemory = 4096ULL * 1024ULL * 1024ULL;
        XB_CHECK(std::string(m4st::xbridge::ClassifyAdapterProfile(nv4g).tier_name) == "NVIDIA_LowVRAM_4GB");

        DXGI_ADAPTER_DESC1 intel4g{};
        intel4g.VendorId = 0x8086u;
        intel4g.DedicatedVideoMemory = 4096ULL * 1024ULL * 1024ULL;
        XB_CHECK(std::string(m4st::xbridge::ClassifyAdapterProfile(intel4g).tier_name) == "Intel_Arc_LowVRAM_4GB");

        m4st::xbridge::VramGuardMonitor mon({}, 0.03);
        int transitions = 0;
        mon.set_on_pressure_change([&](auto, auto, const auto&) { ++transitions; });
        XB_CHECK(mon.update(3444.0, 2750.0).pressure == m4st::xbridge::MemoryPressure::Critical);
        XB_CHECK(mon.update(3444.0, 2600.0).pressure == m4st::xbridge::MemoryPressure::Critical); // hysteresis holds
        XB_CHECK(mon.update(3444.0, 1000.0).pressure == m4st::xbridge::MemoryPressure::Nominal);
        XB_CHECK(transitions == 2);
    }
    std::cout << "All M4ST-XBridge core unit tests passed.\n";
    return 0;
}
