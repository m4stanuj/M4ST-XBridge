#include "profiler/telemetry.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <numeric>
#include <sstream>

namespace xbridge::profiler {

namespace {
double qpc_freq_inv_ms() {
    static const double inv = []() {
        LARGE_INTEGER freq{};
        QueryPerformanceFrequency(&freq);
        return freq.QuadPart > 0 ? 1000.0 / static_cast<double>(freq.QuadPart) : 0.0;
    }();
    return inv;
}

std::string json_escape(const std::string& s) {
    std::ostringstream oss;
    for (unsigned char c : s) {
        switch (c) {
        case '"': oss << "\\\""; break;
        case '\\': oss << "\\\\"; break;
        case '\b': oss << "\\b"; break;
        case '\f': oss << "\\f"; break;
        case '\n': oss << "\\n"; break;
        case '\r': oss << "\\r"; break;
        case '\t': oss << "\\t"; break;
        default:
            if (c < 0x20) {
                oss << "\\u" << std::hex << std::setw(4) << std::setfill('0') << static_cast<int>(c);
            } else {
                oss << static_cast<char>(c);
            }
            break;
        }
    }
    return oss.str();
}
} // namespace

double qpc_now_ms() {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart) * qpc_freq_inv_ms();
}

MemorySnapshot query_process_memory() {
    MemorySnapshot snap{};
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        constexpr double kToMB = 1.0 / (1024.0 * 1024.0);
        snap.process_working_set_mb = static_cast<double>(pmc.WorkingSetSize) * kToMB;
        snap.process_private_mb = static_cast<double>(pmc.PrivateUsage) * kToMB;
    }
    return snap;
}

void TelemetryCollector::reserve(size_t count) {
    samples_.reserve(count);
}

void TelemetryCollector::record_frame(const FrameSample& sample) {
    samples_.push_back(sample);
}

void TelemetryCollector::clear() {
    samples_.clear();
}

FrameMetricsResult TelemetryCollector::compute_metrics() const {
    FrameMetricsResult res{};
    if (samples_.empty()) {
        return res;
    }

    std::vector<double> times;
    times.reserve(samples_.size());
    double sum = 0.0;
    for (const auto& s : samples_) {
        const double t = std::max(s.frame_ms, 0.0001);
        times.push_back(t);
        sum += t;
    }

    std::sort(times.begin(), times.end());
    const size_t n = times.size();
    res.count = static_cast<uint32_t>(n);
    res.total_ms = sum;
    res.avg_frame_ms = sum / static_cast<double>(n);
    res.min_frame_ms = times.front();
    res.max_frame_ms = times.back();

    auto pct = [&](double p) -> double {
        const size_t idx = std::min(n - 1, static_cast<size_t>(std::floor(p * static_cast<double>(n - 1))));
        return times[idx];
    };
    res.p95_frame_ms = pct(0.95);
    res.p99_frame_ms = pct(0.99);
    res.avg_rendered_fps = res.avg_frame_ms > 0.0 ? (1000.0 / res.avg_frame_ms) : 0.0;

    // Standard 1% low: average of the slowest 1% frames (at least 1 frame).
    const size_t slow_count = std::max<size_t>(1, static_cast<size_t>(std::ceil(static_cast<double>(n) * 0.01)));
    double slow_sum = 0.0;
    for (size_t i = n - slow_count; i < n; ++i) {
        slow_sum += times[i];
    }
    const double avg_slow_ms = slow_sum / static_cast<double>(slow_count);
    res.one_percent_low_fps = avg_slow_ms > 0.0 ? (1000.0 / avg_slow_ms) : 0.0;
    return res;
}

bool write_summary_json(const std::string& path, const BenchmarkSummary& s) {
    if (path.empty()) return false;
    std::error_code ec;
    const auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }

    std::ofstream out(path, std::ios::trunc);
    if (!out) return false;

    out << std::fixed << std::setprecision(3);
    out << "{\n";
    out << "  \"adapter\": {\n";
    out << "    \"index\": " << s.adapter.index << ",\n";
    out << "    \"vendor_id\": " << s.adapter.vendor_id << ",\n";
    out << "    \"device_id\": " << s.adapter.device_id << ",\n";
    out << "    \"description\": \"" << json_escape(s.adapter.description) << "\",\n";
    out << "    \"dedicated_vram_mb\": " << (static_cast<double>(s.adapter.dedicated_vram_bytes) / (1024.0 * 1024.0)) << ",\n";
    out << "    \"shared_system_mb\": " << (static_cast<double>(s.adapter.shared_system_bytes) / (1024.0 * 1024.0)) << ",\n";
    out << "    \"is_amd\": " << (s.adapter.is_amd ? "true" : "false") << ",\n";
    out << "    \"is_discrete\": " << (s.adapter.is_discrete ? "true" : "false") << "\n";
    out << "  },\n";
    out << "  \"features\": {\n";
    out << "    \"max_shader_model\": \"" << json_escape(s.features.max_shader_model) << "\",\n";
    out << "    \"wave_ops\": " << (s.features.wave_ops ? "true" : "false") << ",\n";
    out << "    \"wave_lane_count_min\": " << s.features.wave_lane_count_min << ",\n";
    out << "    \"wave_lane_count_max\": " << s.features.wave_lane_count_max << ",\n";
    out << "    \"raytracing_tier\": " << s.features.raytracing_tier << ",\n";
    out << "    \"mesh_shader_tier\": " << s.features.mesh_shader_tier << ",\n";
    out << "    \"sampler_feedback_tier\": " << s.features.sampler_feedback_tier << ",\n";
    out << "    \"variable_shading_rate_tier\": " << s.features.variable_shading_rate_tier << ",\n";
    out << "    \"render_passes_tier\": " << s.features.render_passes_tier << ",\n";
    out << "    \"uma\": " << (s.features.uma ? "true" : "false") << ",\n";
    out << "    \"tearing_supported\": " << (s.features.tearing_supported ? "true" : "false") << "\n";
    out << "  },\n";
    out << "  \"workload\": {\n";
    out << "    \"scene\": \"" << json_escape(s.config.scene) << "\",\n";
    out << "    \"output_width\": " << s.config.output_width << ",\n";
    out << "    \"output_height\": " << s.config.output_height << ",\n";
    out << "    \"initial_render_scale\": " << s.config.render_scale << ",\n";
    out << "    \"final_render_scale\": " << s.final_render_scale << ",\n";
    out << "    \"render_width\": " << s.render_width << ",\n";
    out << "    \"render_height\": " << s.render_height << ",\n";
    out << "    \"draw_calls\": " << s.config.draw_calls << ",\n";
    out << "    \"alu_iterations\": " << s.config.alu_iterations << ",\n";
    out << "    \"extra_vram_mb\": " << s.config.extra_vram_mb << ",\n";
    out << "    \"openworld_instances\": " << s.config.openworld_instances << ",\n";
    out << "    \"working_set_mb\": " << s.config.working_set_mb << ",\n";
    out << "    \"camera_speed\": " << s.config.camera_speed << ",\n";
    out << "    \"upscaler_mode\": \"" << json_escape(s.config.upscaler_mode) << "\",\n";
    out << "    \"compute_mode\": \"" << json_escape(s.config.compute_mode) << "\",\n";
    out << "    \"compute_iterations\": " << s.config.compute_iterations << ",\n";
    out << "    \"vrs_rate\": \"" << json_escape(s.config.vrs_rate) << "\",\n";
    out << "    \"use_indirect_draws\": " << (s.config.use_indirect_draws ? "true" : "false") << ",\n";
    out << "    \"gpu_cull\": " << (s.config.gpu_cull ? "true" : "false") << ",\n";
    out << "    \"transient_alias\": " << (s.config.transient_alias ? "true" : "false") << ",\n";
    out << "    \"dxr_shadows\": " << (s.config.dxr_shadows ? "true" : "false") << ",\n";
    out << "    \"mip_streaming\": \"" << json_escape(s.config.mip_streaming) << "\",\n";
    out << "    \"decomp_mode\": \"" << json_escape(s.config.decomp_mode) << "\",\n";
    out << "    \"predictive_ctrl\": " << (s.config.predictive_ctrl ? "true" : "false") << ",\n";
    out << "    \"windowed\": " << (s.config.windowed ? "true" : "false") << ",\n";
    out << "    \"adaptive_drs\": " << (s.config.adaptive_drs ? "true" : "false") << ",\n";
    out << "    \"measured_frames\": " << s.measured_frames << "\n";
    out << "  },\n";
    out << "  \"metrics\": {\n";
    out << "    \"total_elapsed_sec\": " << s.total_elapsed_sec << ",\n";
    out << "    \"avg_rendered_fps\": " << s.avg_rendered_fps << ",\n";
    out << "    \"one_percent_low_fps\": " << s.one_percent_low_fps << ",\n";
    out << "    \"avg_frame_ms\": " << s.avg_frame_ms << ",\n";
    out << "    \"min_frame_ms\": " << s.min_frame_ms << ",\n";
    out << "    \"max_frame_ms\": " << s.max_frame_ms << ",\n";
    out << "    \"p95_frame_ms\": " << s.p95_frame_ms << ",\n";
    out << "    \"p99_frame_ms\": " << s.p99_frame_ms << ",\n";
    out << "    \"avg_cpu_record_ms\": " << s.avg_cpu_record_ms << ",\n";
    out << "    \"avg_gpu_wait_ms\": " << s.avg_gpu_wait_ms << ",\n";
    out << "    \"shader_load_ms\": " << s.shader_load_ms << ",\n";
    out << "    \"pso_create_ms\": " << s.pso_create_ms << ",\n";
    out << "    \"pso_cache_hit\": " << (s.pso_cache_hit ? "true" : "false") << ",\n";
    out << "    \"peak_local_vram_mb\": " << s.peak_local_vram_mb << ",\n";
    out << "    \"local_vram_budget_mb\": " << s.local_vram_budget_mb << ",\n";
    out << "    \"peak_non_local_vram_mb\": " << s.peak_non_local_vram_mb << ",\n";
    out << "    \"peak_process_ram_mb\": " << s.peak_process_ram_mb << ",\n";
    out << "    \"transient_vram_saved_mb\": " << s.transient_vram_saved_mb << ",\n";
    out << "    \"deduplicated_psos\": " << s.deduplicated_psos << ",\n";
    out << "    \"active_draws_avg\": " << s.active_draws_avg << ",\n";
    out << "    \"frame_generation_active\": " << (s.frame_generation_active ? "true" : "false") << ",\n";
    out << "    \"avg_displayed_fps\": " << s.avg_displayed_fps << ",\n";
    out << "    \"upscaler_version\": \"" << json_escape(s.upscaler_version) << "\",\n";
    out << "    \"framegen_version\": \"" << json_escape(s.framegen_version) << "\",\n";
    out << "    \"directstorage_ms\": " << s.directstorage_ms << ",\n";
    out << "    \"directstorage_gbps\": " << s.directstorage_gbps << ",\n";
    out << "    \"avg_gpu_edge_temp_c\": " << s.avg_gpu_edge_temp_c << ",\n";
    out << "    \"peak_gpu_hotspot_temp_c\": " << s.peak_gpu_hotspot_temp_c << ",\n";
    out << "    \"avg_gpu_clock_mhz\": " << s.avg_gpu_clock_mhz << ",\n";
    out << "    \"avg_mem_clock_mhz\": " << s.avg_mem_clock_mhz << ",\n";
    out << "    \"avg_gpu_power_w\": " << s.avg_gpu_power_w << "\n";
    out << "  }\n";
    out << "}\n";
    return static_cast<bool>(out);
}

bool write_samples_csv(const std::string& path, const std::vector<FrameSample>& samples) {
    if (path.empty()) return false;
    std::error_code ec;
    const auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }

    std::ofstream out(path, std::ios::trunc);
    if (!out) return false;

    out << "frame_index,frame_ms,cpu_record_ms,gpu_wait_ms,render_scale,draw_calls,local_vram_mb\n";
    out << std::fixed << std::setprecision(4);
    for (const auto& s : samples) {
        out << s.frame_index << ','
            << s.frame_ms << ','
            << s.cpu_record_ms << ','
            << s.gpu_wait_ms << ','
            << s.render_scale << ','
            << s.draw_calls << ','
            << s.local_vram_mb << '\n';
    }
    return static_cast<bool>(out);
}

} // namespace xbridge::profiler
