#include "renderer/vulkan_probe.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <cstring>

namespace xbridge::renderer {

namespace {
using VkInstance = void*;
using VkPhysicalDevice = void*;
using VkResult = int32_t;
using VkFlags = uint32_t;

constexpr VkResult VK_SUCCESS_VAL = 0;
constexpr uint32_t VK_STRUCTURE_TYPE_APPLICATION_INFO = 0;
constexpr uint32_t VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO = 1;

struct VkApplicationInfoMin {
    uint32_t sType;
    const void* pNext;
    const char* pApplicationName;
    uint32_t applicationVersion;
    const char* pEngineName;
    uint32_t engineVersion;
    uint32_t apiVersion;
};

struct VkInstanceCreateInfoMin {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    const VkApplicationInfoMin* pApplicationInfo;
    uint32_t enabledLayerCount;
    const char* const* ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char* const* ppEnabledExtensionNames;
};

using PFN_vkGetInstanceProcAddr = void*(__stdcall*)(VkInstance, const char*);
using PFN_vkEnumerateInstanceVersion = VkResult(__stdcall*)(uint32_t*);
using PFN_vkCreateInstance = VkResult(__stdcall*)(const VkInstanceCreateInfoMin*, const void*, VkInstance*);
using PFN_vkDestroyInstance = void(__stdcall*)(VkInstance, const void*);
using PFN_vkEnumeratePhysicalDevices = VkResult(__stdcall*)(VkInstance, uint32_t*, VkPhysicalDevice*);
using PFN_vkGetPhysicalDeviceProperties = void(__stdcall*)(VkPhysicalDevice, void*);

uint32_t vk_make_ver(uint32_t maj, uint32_t min, uint32_t pat) {
    return (maj << 22) | (min << 12) | pat;
}
} // namespace

VulkanProbeResult probe_vulkan_runtime() {
    VulkanProbeResult res{};
    HMODULE mod = LoadLibraryA("vulkan-1.dll");
    if (!mod) {
        res.note = "vulkan-1.dll not found";
        return res;
    }
    res.loader_found = true;

    auto get_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(mod, "vkGetInstanceProcAddr"));
    if (!get_proc) {
        res.note = "vkGetInstanceProcAddr missing";
        FreeLibrary(mod);
        return res;
    }

    auto enum_ver = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(get_proc(nullptr, "vkEnumerateInstanceVersion"));
    uint32_t inst_ver = vk_make_ver(1, 0, 0);
    if (enum_ver) {
        enum_ver(&inst_ver);
    }
    res.instance_major = (inst_ver >> 22) & 0x7FU;
    res.instance_minor = (inst_ver >> 12) & 0x3FFU;
    res.instance_patch = inst_ver & 0xFFFU;

    auto create_inst = reinterpret_cast<PFN_vkCreateInstance>(get_proc(nullptr, "vkCreateInstance"));
    if (!create_inst) {
        res.note = "vkCreateInstance missing";
        FreeLibrary(mod);
        return res;
    }

    VkApplicationInfoMin app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "M4ST_XBridge";
    app.apiVersion = vk_make_ver(1, 3, 0);

    VkInstanceCreateInfoMin ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;

    VkInstance inst = nullptr;
    if (create_inst(&ici, nullptr, &inst) != VK_SUCCESS_VAL || !inst) {
        app.apiVersion = vk_make_ver(1, 0, 0);
        if (create_inst(&ici, nullptr, &inst) != VK_SUCCESS_VAL || !inst) {
            res.note = "vkCreateInstance failed";
            FreeLibrary(mod);
            return res;
        }
    }

    auto destroy_inst = reinterpret_cast<PFN_vkDestroyInstance>(get_proc(inst, "vkDestroyInstance"));
    auto enum_devs = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(get_proc(inst, "vkEnumeratePhysicalDevices"));
    auto get_props = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(get_proc(inst, "vkGetPhysicalDeviceProperties"));

    if (enum_devs && get_props) {
        uint32_t count = 0;
        if (enum_devs(inst, &count, nullptr) == VK_SUCCESS_VAL && count > 0) {
            std::vector<VkPhysicalDevice> phys(count);
            if (enum_devs(inst, &count, phys.data()) == VK_SUCCESS_VAL) {
                for (uint32_t i = 0; i < count; ++i) {
                    // VkPhysicalDeviceProperties is 824 bytes; use 2048-byte 16-aligned raw buffer to avoid ABI/padding overrun.
                    alignas(16) std::array<uint8_t, 2048> raw{};
                    get_props(phys[i], raw.data());

                    uint32_t api_ver = 0, vendor_id = 0, device_id = 0, dev_type = 0;
                    char name[256]{};
                    std::memcpy(&api_ver, raw.data() + 0, 4);
                    std::memcpy(&vendor_id, raw.data() + 8, 4);
                    std::memcpy(&device_id, raw.data() + 12, 4);
                    std::memcpy(&dev_type, raw.data() + 16, 4);
                    std::memcpy(name, raw.data() + 20, 255);

                    VulkanDeviceSummary dev{};
                    dev.vendor_id = vendor_id;
                    dev.device_id = device_id;
                    dev.device_type = dev_type;
                    dev.api_major = (api_ver >> 22) & 0x7FU;
                    dev.api_minor = (api_ver >> 12) & 0x3FFU;
                    dev.api_patch = api_ver & 0xFFFU;
                    dev.device_name = name;
                    res.devices.push_back(std::move(dev));
                }
            }
        }
    }

    if (destroy_inst) destroy_inst(inst, nullptr);
    FreeLibrary(mod);
    return res;
}

} // namespace xbridge::renderer
