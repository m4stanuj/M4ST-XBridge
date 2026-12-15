#pragma once

#include <cstdint>
#include <string>

namespace xbridge::profiler {

struct GpuSensorSample {
    bool valid = false;
    double edge_temp_c = 0.0;
    double hotspot_temp_c = 0.0;
    int32_t gfx_clock_mhz = 0;
    int32_t mem_clock_mhz = 0;
    double asic_power_w = 0.0;
    double board_power_w = 0.0;
    std::string adapter_name;
};

// Non-privileged AMD ADL (atiadlxx.dll) PMLog hardware sensor reader.
class AmdAdlTelemetry {
public:
    AmdAdlTelemetry() = default;
    ~AmdAdlTelemetry();

    AmdAdlTelemetry(const AmdAdlTelemetry&) = delete;
    AmdAdlTelemetry& operator=(const AmdAdlTelemetry&) = delete;

    bool init(const std::string& preferred_gpu_substring = "6500M");
    void shutdown();

    [[nodiscard]] bool is_available() const noexcept;
    [[nodiscard]] GpuSensorSample sample() const;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace xbridge::profiler
