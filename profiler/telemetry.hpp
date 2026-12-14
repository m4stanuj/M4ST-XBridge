#pragma once

#include "xbridge/types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace xbridge::profiler {

struct FrameMetricsResult {
    uint32_t count = 0;
    double total_ms = 0.0;
    double avg_frame_ms = 0.0;
    double min_frame_ms = 0.0;
    double max_frame_ms = 0.0;
    double p95_frame_ms = 0.0;
    double p99_frame_ms = 0.0;
    double avg_rendered_fps = 0.0;
    double one_percent_low_fps = 0.0;
};

class TelemetryCollector {
public:
    void reserve(size_t count);
    void record_frame(const FrameSample& sample);
    void clear();

    [[nodiscard]] const std::vector<FrameSample>& samples() const noexcept { return samples_; }
    [[nodiscard]] FrameMetricsResult compute_metrics() const;

private:
    std::vector<FrameSample> samples_;
};

double qpc_now_ms();
MemorySnapshot query_process_memory();
bool write_summary_json(const std::string& path, const BenchmarkSummary& summary);
bool write_samples_csv(const std::string& path, const std::vector<FrameSample>& samples);

} // namespace xbridge::profiler
