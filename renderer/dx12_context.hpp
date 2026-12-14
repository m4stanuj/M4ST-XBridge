#pragma once

#include "xbridge/types.hpp"

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <string>

namespace xbridge::renderer {

class Dx12BenchmarkRunner {
public:
    bool run(const BenchmarkConfig& config, const std::string& shader_dir, BenchmarkSummary& out_summary, std::string& out_error);
};

} // namespace xbridge::renderer
