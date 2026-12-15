#pragma once

#include "xbridge/types.hpp"

#include <string>

namespace xbridge::renderer {

// Phase II realistic 3D open-world workload runner:
// - Indexed urban geometry + moving traffic & crowd simulation
// - GPU frustum culling & ExecuteIndirect compaction
// - Transient resource aliasing via D3D12MA::CreateAliasingResource
// - Sampler Feedback Tier 1.0 + Reserved/Tiled resource + LRU residency streaming
// - DirectStorage 1.4.0 async asset streaming (None / GDeflate GPU / GDeflate CPU)
// - Optional DXR Tier 1.1 inline RayQuery sun shadows
// - Adaptive Tier 2 VRS Shading Rate Image (8x8 RDNA 2 tiles)
// - FSR 3.1.6 / 4.1.2 upscaling + FSR 3.1.6 Frame Generation + ADL hardware telemetry
class OpenWorldRunner {
public:
    bool run(const BenchmarkConfig& config, const std::string& shader_dir, BenchmarkSummary& out_summary, std::string& out_error);
};

} // namespace xbridge::renderer
