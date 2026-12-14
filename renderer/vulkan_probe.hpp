#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace xbridge::renderer {

struct VulkanDeviceSummary {
    uint32_t vendor_id = 0;
    uint32_t device_id = 0;
    uint32_t device_type = 0; // 1=iGPU, 2=dGPU
    uint32_t api_major = 0;
    uint32_t api_minor = 0;
    uint32_t api_patch = 0;
    std::string device_name;
};

struct VulkanProbeResult {
    bool loader_found = false;
    uint32_t instance_major = 0;
    uint32_t instance_minor = 0;
    uint32_t instance_patch = 0;
    std::vector<VulkanDeviceSummary> devices;
    std::string note;
};

VulkanProbeResult probe_vulkan_runtime();

} // namespace xbridge::renderer
