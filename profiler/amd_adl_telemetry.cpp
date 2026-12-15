#include "profiler/amd_adl_telemetry.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdlib>
#include <cstring>
#include <vector>

namespace xbridge::profiler {

namespace {

constexpr int ADL_OK = 0;
constexpr int ADL_MAX_PATH = 256;
constexpr int ADL_PMLOG_MAX_SENSORS = 256;

constexpr int PMLOG_CLK_GFXCLK = 1;
constexpr int PMLOG_CLK_MEMCLK = 2;
constexpr int PMLOG_TEMPERATURE_EDGE = 8;
constexpr int PMLOG_ASIC_POWER = 23;
constexpr int PMLOG_TEMPERATURE_HOTSPOT = 27;
constexpr int PMLOG_BOARD_POWER = 73;

struct AdlAdapterInfo {
    int iSize;
    int iAdapterIndex;
    char strUDID[ADL_MAX_PATH];
    int iBusNumber;
    int iDeviceNumber;
    int iFunctionNumber;
    int iVendorID;
    char strAdapterName[ADL_MAX_PATH];
    char strDisplayName[ADL_MAX_PATH];
    int iPresent;
    int iExist;
    char strDriverPath[ADL_MAX_PATH];
    char strDriverPathExt[ADL_MAX_PATH];
    char strPNPString[ADL_MAX_PATH];
    int iOSDisplayIndex;
};

struct AdlSingleSensorData {
    int supported;
    int value;
};

struct AdlPMLogDataOutput {
    int size;
    AdlSingleSensorData sensors[ADL_PMLOG_MAX_SENSORS];
};

using ADL_MAIN_MALLOC_CALLBACK = void*(__stdcall*)(int);
using ADL_CONTEXT_HANDLE = void*;
using PFN_ADL2_Main_Control_Create = int(__stdcall*)(ADL_MAIN_MALLOC_CALLBACK, int, ADL_CONTEXT_HANDLE*);
using PFN_ADL2_Main_Control_Destroy = int(__stdcall*)(ADL_CONTEXT_HANDLE);
using PFN_ADL2_Adapter_NumberOfAdapters_Get = int(__stdcall*)(ADL_CONTEXT_HANDLE, int*);
using PFN_ADL2_Adapter_AdapterInfo_Get = int(__stdcall*)(ADL_CONTEXT_HANDLE, AdlAdapterInfo*, int);
using PFN_ADL2_New_QueryPMLogData_Get = int(__stdcall*)(ADL_CONTEXT_HANDLE, int, AdlPMLogDataOutput*);

void* __stdcall adl_malloc(int iSize) {
    return std::malloc(static_cast<size_t>(iSize));
}

} // namespace

struct AmdAdlTelemetry::Impl {
    HMODULE dll = nullptr;
    ADL_CONTEXT_HANDLE ctx = nullptr;
    int target_adapter_idx = -1;
    std::string adapter_name;
    PFN_ADL2_Main_Control_Destroy destroy_fn = nullptr;
    PFN_ADL2_New_QueryPMLogData_Get pmlog_fn = nullptr;
};

AmdAdlTelemetry::~AmdAdlTelemetry() {
    shutdown();
}

bool AmdAdlTelemetry::init(const std::string& preferred_gpu_substring) {
    shutdown();
    HMODULE dll = LoadLibraryA("atiadlxx.dll");
    if (!dll) return false;

    auto create_fn = reinterpret_cast<PFN_ADL2_Main_Control_Create>(GetProcAddress(dll, "ADL2_Main_Control_Create"));
    auto destroy_fn = reinterpret_cast<PFN_ADL2_Main_Control_Destroy>(GetProcAddress(dll, "ADL2_Main_Control_Destroy"));
    auto num_fn = reinterpret_cast<PFN_ADL2_Adapter_NumberOfAdapters_Get>(GetProcAddress(dll, "ADL2_Adapter_NumberOfAdapters_Get"));
    auto info_fn = reinterpret_cast<PFN_ADL2_Adapter_AdapterInfo_Get>(GetProcAddress(dll, "ADL2_Adapter_AdapterInfo_Get"));
    auto pmlog_fn = reinterpret_cast<PFN_ADL2_New_QueryPMLogData_Get>(GetProcAddress(dll, "ADL2_New_QueryPMLogData_Get"));

    if (!create_fn || !destroy_fn || !num_fn || !info_fn || !pmlog_fn) {
        FreeLibrary(dll);
        return false;
    }

    ADL_CONTEXT_HANDLE ctx = nullptr;
    if (create_fn(adl_malloc, 1, &ctx) != ADL_OK || !ctx) {
        FreeLibrary(dll);
        return false;
    }

    int count = 0;
    if (num_fn(ctx, &count) != ADL_OK || count <= 0) {
        destroy_fn(ctx);
        FreeLibrary(dll);
        return false;
    }

    std::vector<AdlAdapterInfo> infos(static_cast<size_t>(count));
    std::memset(infos.data(), 0, infos.size() * sizeof(AdlAdapterInfo));
    if (info_fn(ctx, infos.data(), static_cast<int>(infos.size() * sizeof(AdlAdapterInfo))) != ADL_OK) {
        destroy_fn(ctx);
        FreeLibrary(dll);
        return false;
    }

    int chosen_idx = -1;
    std::string chosen_name;
    for (const auto& info : infos) {
        if (info.iVendorID != 0x1002 && info.iVendorID != 1002) continue;
        std::string name(info.strAdapterName);
        if (!preferred_gpu_substring.empty() && name.find(preferred_gpu_substring) != std::string::npos) {
            chosen_idx = info.iAdapterIndex;
            chosen_name = name;
            break;
        }
        if (chosen_idx < 0) {
            chosen_idx = info.iAdapterIndex;
            chosen_name = name;
        }
    }

    if (chosen_idx < 0) {
        destroy_fn(ctx);
        FreeLibrary(dll);
        return false;
    }

    auto* p = new Impl();
    p->dll = dll;
    p->ctx = ctx;
    p->target_adapter_idx = chosen_idx;
    p->adapter_name = std::move(chosen_name);
    p->destroy_fn = destroy_fn;
    p->pmlog_fn = pmlog_fn;
    impl_ = p;
    return true;
}

void AmdAdlTelemetry::shutdown() {
    if (!impl_) return;
    if (impl_->ctx && impl_->destroy_fn) {
        impl_->destroy_fn(impl_->ctx);
    }
    if (impl_->dll) {
        FreeLibrary(impl_->dll);
    }
    delete impl_;
    impl_ = nullptr;
}

bool AmdAdlTelemetry::is_available() const noexcept {
    return impl_ != nullptr && impl_->ctx != nullptr;
}

GpuSensorSample AmdAdlTelemetry::sample() const {
    GpuSensorSample s{};
    if (!is_available()) return s;

    AdlPMLogDataOutput out{};
    out.size = sizeof(out);
    if (impl_->pmlog_fn(impl_->ctx, impl_->target_adapter_idx, &out) != ADL_OK) {
        return s;
    }

    s.valid = true;
    s.adapter_name = impl_->adapter_name;
    if (out.sensors[PMLOG_TEMPERATURE_EDGE].supported) {
        s.edge_temp_c = static_cast<double>(out.sensors[PMLOG_TEMPERATURE_EDGE].value);
    }
    if (out.sensors[PMLOG_TEMPERATURE_HOTSPOT].supported) {
        s.hotspot_temp_c = static_cast<double>(out.sensors[PMLOG_TEMPERATURE_HOTSPOT].value);
    }
    if (out.sensors[PMLOG_CLK_GFXCLK].supported) {
        s.gfx_clock_mhz = out.sensors[PMLOG_CLK_GFXCLK].value;
    }
    if (out.sensors[PMLOG_CLK_MEMCLK].supported) {
        s.mem_clock_mhz = out.sensors[PMLOG_CLK_MEMCLK].value;
    }
    if (out.sensors[PMLOG_ASIC_POWER].supported) {
        s.asic_power_w = static_cast<double>(out.sensors[PMLOG_ASIC_POWER].value);
    }
    if (out.sensors[PMLOG_BOARD_POWER].supported) {
        s.board_power_w = static_cast<double>(out.sensors[PMLOG_BOARD_POWER].value);
    }
    return s;
}

} // namespace xbridge::profiler
