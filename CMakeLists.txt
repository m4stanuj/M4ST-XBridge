cmake_minimum_required(VERSION 3.25)
project(M4ST_XBridge VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/W4 /permissive- /EHsc /MP)
    add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
endif()

include(FetchContent)
set(D3D12MA_BUILD_SAMPLE OFF CACHE BOOL "" FORCE)
set(BUILD_DOCUMENTATION OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    d3d12ma
    URL https://github.com/GPUOpen-LibrariesAndSDKs/D3D12MemoryAllocator/archive/effc7adce42a12b4fec956826baaff19d7e26b19.zip
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(d3d12ma)
if(MSVC AND TARGET D3D12MemoryAllocator)
    target_compile_options(D3D12MemoryAllocator PRIVATE /w)
endif()

# Download and extract Microsoft.Direct3D.DirectStorage 1.4.0 NuGet package
set(DSTORAGE_NUPKG_URL "https://www.nuget.org/api/v2/package/Microsoft.Direct3D.DirectStorage/1.4.0")
set(DSTORAGE_DIR "${CMAKE_CURRENT_BINARY_DIR}/_deps/directstorage-1.4.0")
set(DSTORAGE_NUPKG "${CMAKE_CURRENT_BINARY_DIR}/_deps/directstorage-1.4.0.nupkg")
if(NOT EXISTS "${DSTORAGE_DIR}/native/include/dstorage.h")
    file(MAKE_DIRECTORY "${DSTORAGE_DIR}")
    if(NOT EXISTS "${DSTORAGE_NUPKG}")
        message(STATUS "Downloading Microsoft.Direct3D.DirectStorage 1.4.0 NuGet...")
        file(DOWNLOAD "${DSTORAGE_NUPKG_URL}" "${DSTORAGE_NUPKG}" SHOW_PROGRESS STATUS DS_DL_STATUS)
        list(GET DS_DL_STATUS 0 DS_DL_CODE)
        if(NOT DS_DL_CODE EQUAL 0)
            message(FATAL_ERROR "Failed to download DirectStorage NuGet: ${DS_DL_STATUS}")
        endif()
    endif()
    file(ARCHIVE_EXTRACT INPUT "${DSTORAGE_NUPKG}" DESTINATION "${DSTORAGE_DIR}")
endif()
set(DSTORAGE_INCLUDE_DIR "${DSTORAGE_DIR}/native/include")
set(DSTORAGE_LIB "${DSTORAGE_DIR}/native/lib/x64/dstorage.lib")
set(DSTORAGE_DLL "${DSTORAGE_DIR}/native/bin/x64/dstorage.dll")
set(DSTORAGE_CORE_DLL "${DSTORAGE_DIR}/native/bin/x64/dstoragecore.dll")

# FidelityFX SDK v2.4.0 (reuse local cache or auto-fetch pinned MIT/AMD SDK commit)
set(FFX_SDK_ROOT "${CMAKE_BINARY_DIR}/_deps/fidelityfx-2.4.0/Kits/FidelityFX" CACHE PATH "Path to Kits/FidelityFX")
if(NOT EXISTS "${FFX_SDK_ROOT}/api/include/ffx_api.h")
    set(FFX_SDK_ROOT "${CMAKE_SOURCE_DIR}/build/release/_deps/fidelityfx-2.4.0/Kits/FidelityFX")
endif()
if(NOT EXISTS "${FFX_SDK_ROOT}/api/include/ffx_api.h")
    FetchContent_Declare(
        fidelityfx_sdk
        URL https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/archive/7539ae8b6568ad29ed78a753404351daf3b5cca7.zip
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_GetProperties(fidelityfx_sdk)
    if(NOT fidelityfx_sdk_POPULATED)
        message(STATUS "Downloading AMD FidelityFX SDK v2.4.0...")
        FetchContent_Populate(fidelityfx_sdk)
    endif()
    set(FFX_SDK_ROOT "${fidelityfx_sdk_SOURCE_DIR}/Kits/FidelityFX")
endif()
if(EXISTS "${FFX_SDK_ROOT}/api/include/ffx_api.h")
    message(STATUS "Using FidelityFX SDK: ${FFX_SDK_ROOT}")
    set(XBRIDGE_HAS_FFX TRUE)
else()
    message(WARNING "FidelityFX SDK not found at ${FFX_SDK_ROOT}; building without FSR3/FG DLL integration.")
    set(XBRIDGE_HAS_FFX FALSE)
endif()

# Locate DirectX Shader Compiler (dxc.exe) from Windows 10/11 SDK
find_program(DXC_EXECUTABLE
    NAMES dxc dxc.exe
    PATHS
        "$ENV{WindowsSdkDir}bin/$ENV{WindowsSDKVersion}x64"
        "C:/Program Files (x86)/Windows Kits/10/bin/10.0.22621.0/x64"
        "C:/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64"
    NO_DEFAULT_PATH
)
if(NOT DXC_EXECUTABLE)
    find_program(DXC_EXECUTABLE NAMES dxc dxc.exe)
endif()
if(NOT DXC_EXECUTABLE)
    message(FATAL_ERROR "dxc.exe not found. Ensure Windows 10/11 SDK is installed.")
endif()
message(STATUS "Using DXC: ${DXC_EXECUTABLE}")

add_library(xbridge_profiler STATIC
    profiler/telemetry.cpp
    profiler/telemetry.hpp
    profiler/amd_adl_telemetry.cpp
    profiler/amd_adl_telemetry.hpp
)
target_include_directories(xbridge_profiler PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(xbridge_profiler PUBLIC psapi)

add_library(xbridge_memory STATIC
    memory/vram_budget.cpp
    memory/vram_budget.hpp
    memory/residency_manager.cpp
    memory/residency_manager.hpp
    memory/upload_ring.cpp
    memory/upload_ring.hpp
    memory/transient_allocator.cpp
    memory/transient_allocator.hpp
    memory/direct_storage_streamer.cpp
    memory/direct_storage_streamer.hpp
)
target_include_directories(xbridge_memory PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include "${DSTORAGE_INCLUDE_DIR}")
target_link_libraries(xbridge_memory PUBLIC D3D12MemoryAllocator d3d12 "${DSTORAGE_LIB}")

add_library(xbridge_adaptive STATIC
    adaptive/controller.cpp
    adaptive/controller.hpp
    adaptive/predictive_controller.cpp
    adaptive/predictive_controller.hpp
)
target_include_directories(xbridge_adaptive PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(xbridge_adaptive PUBLIC xbridge_memory)

set(XBRIDGE_UPSCALING_SOURCES
    upscaling/upscaler.cpp
    upscaling/upscaler.hpp
)
if(XBRIDGE_HAS_FFX)
    list(APPEND XBRIDGE_UPSCALING_SOURCES
        upscaling/ffx_bridge.cpp
        upscaling/ffx_bridge.hpp
    )
endif()
add_library(xbridge_upscaling STATIC ${XBRIDGE_UPSCALING_SOURCES})
target_include_directories(xbridge_upscaling PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
if(XBRIDGE_HAS_FFX)
    target_compile_definitions(xbridge_upscaling PUBLIC XBRIDGE_HAS_FFX=1)
    target_include_directories(xbridge_upscaling PUBLIC
        "${FFX_SDK_ROOT}/api/include"
        "${FFX_SDK_ROOT}/upscalers/include"
        "${FFX_SDK_ROOT}/framegeneration/include"
    )
    target_link_libraries(xbridge_upscaling PUBLIC d3d12 dxgi)
endif()

add_library(xbridge_shader STATIC
    shader/shader_cache.cpp
    shader/shader_cache.hpp
)
target_include_directories(xbridge_shader PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)

add_library(xbridge_runtime STATIC
    runtime/capability_probe.cpp
    runtime/capability_probe.hpp
    runtime/gdk_shim.cpp
    runtime/gdk_shim.hpp
    runtime/rdna_profiles.cpp
    runtime/rdna_profiles.hpp
    runtime/scarlett_compat/sk_pso.cpp
    runtime/scarlett_compat/sk_pso.h
    runtime/scarlett_compat/sk_topology.h
)
target_include_directories(xbridge_runtime PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(xbridge_runtime PUBLIC xbridge_profiler d3d12 dxgi dxguid)

add_library(xbridge_renderer STATIC
    renderer/dx12_context.cpp
    renderer/dx12_context.hpp
    renderer/open_world_runner.cpp
    renderer/open_world_runner.hpp
    renderer/vulkan_probe.cpp
    renderer/vulkan_probe.hpp
)
target_include_directories(xbridge_renderer PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(xbridge_renderer PUBLIC
    xbridge_runtime
    xbridge_shader
    xbridge_memory
    xbridge_adaptive
    xbridge_upscaling
    xbridge_profiler
    D3D12MemoryAllocator
    d3d12
    dxgi
    dxguid
)

# Compile HLSL SM 6.0 shaders to binary output/shaders/*.cso
set(XBRIDGE_SHADER_OUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders")
file(MAKE_DIRECTORY "${XBRIDGE_SHADER_OUT_DIR}")

function(compile_hlsl_shader SOURCE_FILE ENTRY_POINT PROFILE OUTPUT_NAME)
    set(OUT_PATH "${XBRIDGE_SHADER_OUT_DIR}/${OUTPUT_NAME}")
    add_custom_command(
        OUTPUT "${OUT_PATH}"
        COMMAND "${DXC_EXECUTABLE}" -T "${PROFILE}" -E "${ENTRY_POINT}" -Fo "${OUT_PATH}" "${CMAKE_CURRENT_SOURCE_DIR}/${SOURCE_FILE}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${SOURCE_FILE}"
        COMMENT "Compiling HLSL ${SOURCE_FILE} (${PROFILE}:${ENTRY_POINT})"
        VERBATIM
    )
    list(APPEND XBRIDGE_COMPILED_SHADERS "${OUT_PATH}")
    set(XBRIDGE_COMPILED_SHADERS "${XBRIDGE_COMPILED_SHADERS}" PARENT_SCOPE)
endfunction()

compile_hlsl_shader("shader/hlsl/stress_scene.hlsl" "VSMain" "vs_6_0" "stress_scene.vs.cso")
compile_hlsl_shader("shader/hlsl/stress_scene.hlsl" "PSMain" "ps_6_0" "stress_scene.ps.cso")
compile_hlsl_shader("shader/hlsl/upscale_blit.hlsl" "VSMain" "vs_6_0" "upscale_blit.vs.cso")
compile_hlsl_shader("shader/hlsl/upscale_blit.hlsl" "PSMain" "ps_6_0" "upscale_blit.ps.cso")
compile_hlsl_shader("shader/hlsl/async_compute.hlsl" "CSMain" "cs_6_0" "async_compute.cs.cso")
compile_hlsl_shader("shader/hlsl/open_world_cull.hlsl" "CSMain" "cs_6_5" "open_world_cull.cs.cso")
compile_hlsl_shader("shader/hlsl/open_world_vrs_sri.hlsl" "CSMain" "cs_6_5" "open_world_vrs_sri.cs.cso")
compile_hlsl_shader("shader/hlsl/open_world_dxr.hlsl" "CSMain" "cs_6_5" "open_world_dxr.cs.cso")
compile_hlsl_shader("shader/hlsl/open_world_scene.hlsl" "VSMain" "vs_6_5" "open_world_scene.vs.cso")
compile_hlsl_shader("shader/hlsl/open_world_scene.hlsl" "PSMain" "ps_6_5" "open_world_scene.ps.cso")

add_custom_target(xbridge_shaders ALL DEPENDS ${XBRIDGE_COMPILED_SHADERS})

add_executable(xbridge_bench src/main.cpp)
add_dependencies(xbridge_bench xbridge_shaders)
target_link_libraries(xbridge_bench PRIVATE xbridge_renderer)
add_custom_command(TARGET xbridge_bench POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${DSTORAGE_DLL}" "$<TARGET_FILE_DIR:xbridge_bench>/dstorage.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${DSTORAGE_CORE_DLL}" "$<TARGET_FILE_DIR:xbridge_bench>/dstoragecore.dll"
)
if(XBRIDGE_HAS_FFX)
    add_custom_command(TARGET xbridge_bench POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${FFX_SDK_ROOT}/signedbin/amd_fidelityfx_loader_dx12.dll" "$<TARGET_FILE_DIR:xbridge_bench>/amd_fidelityfx_loader_dx12.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${FFX_SDK_ROOT}/signedbin/amd_fidelityfx_upscaler_dx12.dll" "$<TARGET_FILE_DIR:xbridge_bench>/amd_fidelityfx_upscaler_dx12.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${FFX_SDK_ROOT}/signedbin/amd_fidelityfx_framegeneration_dx12.dll" "$<TARGET_FILE_DIR:xbridge_bench>/amd_fidelityfx_framegeneration_dx12.dll"
    )
endif()

enable_testing()
add_executable(xbridge_tests tests/test_core.cpp)
target_link_libraries(xbridge_tests PRIVATE xbridge_profiler xbridge_memory xbridge_adaptive xbridge_runtime xbridge_shader)
add_custom_command(TARGET xbridge_tests POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${DSTORAGE_DLL}" "$<TARGET_FILE_DIR:xbridge_tests>/dstorage.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${DSTORAGE_CORE_DLL}" "$<TARGET_FILE_DIR:xbridge_tests>/dstoragecore.dll"
)
add_test(NAME xbridge_core_unit_tests COMMAND xbridge_tests)

# Header-only drop-in 4 GB VRAM Guard target for external FetchContent consumers
add_library(xbridge_vram_guard INTERFACE)
add_library(m4st::vram_guard ALIAS xbridge_vram_guard)
target_include_directories(xbridge_vram_guard INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(xbridge_vram_guard INTERFACE cxx_std_17)
