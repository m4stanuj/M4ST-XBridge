#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace xbridge {

struct AdapterInfo {
    uint32_t index = 0;
    uint32_t vendor_id = 0;
    uint32_t device_id = 0;
    uint64_t luid = 0;
    std::string description;
    uint64_t dedicated_vram_bytes = 0;
    uint64_t shared_system_bytes = 0;
    bool is_software = false;
    bool is_amd = false;
    bool is_discrete = false;
};

struct FeatureSupport {
    std::string max_shader_model;
    bool wave_ops = false;
    uint32_t wave_lane_count_min = 0;
    uint32_t wave_lane_count_max = 0;
    int raytracing_tier = 0;
    int mesh_shader_tier = 0;
    int sampler_feedback_tier = 0;
    int variable_shading_rate_tier = 0;
    int render_passes_tier = 0;
    bool uma = false;
    bool cache_coherent_uma = false;
    bool tearing_supported = false;
};

struct MemorySnapshot {
    double local_budget_mb = 0.0;
    double local_usage_mb = 0.0;
    double non_local_budget_mb = 0.0;
    double non_local_usage_mb = 0.0;
    double process_working_set_mb = 0.0;
    double process_private_mb = 0.0;
};

struct FrameSample {
    uint64_t frame_index = 0;
    double frame_ms = 0.0;
    double cpu_record_ms = 0.0;
    double gpu_wait_ms = 0.0;
    double render_scale = 1.0;
    uint32_t draw_calls = 0;
    double local_vram_mb = 0.0;
};

struct BenchmarkConfig {
    std::string scene = "synthetic"; // "synthetic" or "openworld"
    uint32_t output_width = 1920;
    uint32_t output_height = 1080;
    double render_scale = 1.0;
    uint32_t frames = 180;
    uint32_t warmup_frames = 20;
    uint32_t draw_calls = 600;
    uint32_t alu_iterations = 24;
    uint32_t extra_vram_mb = 0;
    uint32_t openworld_instances = 8192;
    uint32_t working_set_mb = 512;
    double camera_speed = 1.0;
    bool windowed = false;
    bool adaptive_drs = false;
    bool predictive_ctrl = false;
    bool use_pso_cache = true;
    int32_t adapter_override = -1;
    std::string compute_mode = "none"; // "none", "serial", "async"
    uint32_t compute_iterations = 256;
    uint32_t directstorage_bench_mb = 0;
    std::string upscaler_mode = "cas"; // "cas", "fsr3", "fsr4"
    bool frame_gen = false;
    std::string vrs_rate = "1x1"; // "1x1", "1x2", "2x1", "2x2", "adaptive-sri"
    bool use_indirect_draws = false;
    bool gpu_cull = false;
    bool transient_alias = false;
    bool dxr_shadows = false;
    std::string mip_streaming = "adaptive"; // "naive", "adaptive", "sampler-feedback"
    std::string decomp_mode = "gdeflate-gpu"; // "none", "gdeflate-gpu", "gdeflate-cpu"
    std::string output_json_path;
    std::string output_csv_path;
};

struct BenchmarkSummary {
    AdapterInfo adapter;
    FeatureSupport features;
    BenchmarkConfig config;
    uint32_t render_width = 0;
    uint32_t render_height = 0;
    double final_render_scale = 1.0;
    uint32_t measured_frames = 0;
    double total_elapsed_sec = 0.0;
    double avg_rendered_fps = 0.0;
    double one_percent_low_fps = 0.0;
    double avg_frame_ms = 0.0;
    double min_frame_ms = 0.0;
    double max_frame_ms = 0.0;
    double p95_frame_ms = 0.0;
    double p99_frame_ms = 0.0;
    double avg_cpu_record_ms = 0.0;
    double avg_gpu_wait_ms = 0.0;
    double shader_load_ms = 0.0;
    double pso_create_ms = 0.0;
    bool pso_cache_hit = false;
    double peak_local_vram_mb = 0.0;
    double local_vram_budget_mb = 0.0;
    double peak_non_local_vram_mb = 0.0;
    double peak_process_ram_mb = 0.0;
    double transient_vram_saved_mb = 0.0;
    uint32_t deduplicated_psos = 0;
    uint32_t active_draws_avg = 0;
    bool frame_generation_active = false;
    double avg_displayed_fps = 0.0;
    double directstorage_gbps = 0.0;
    double directstorage_ms = 0.0;
    double avg_gpu_edge_temp_c = 0.0;
    double peak_gpu_hotspot_temp_c = 0.0;
    double avg_gpu_clock_mhz = 0.0;
    double avg_mem_clock_mhz = 0.0;
    double avg_gpu_power_w = 0.0;
    std::string upscaler_version = "CAS";
    std::string framegen_version = "none";
};

} // namespace xbridge
