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
)
target_include_directories(xbridge_profiler PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(xbridge_profiler PUBLIC psapi)

add_library(xbridge_memory STATIC
    memory/vram_budget.cpp
    memory/vram_budget.hpp
)
target_include_directories(xbridge_memory PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)

add_library(xbridge_adaptive STATIC
    adaptive/controller.cpp
    adaptive/controller.hpp
)
target_include_directories(xbridge_adaptive PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(xbridge_adaptive PUBLIC xbridge_memory)

add_library(xbridge_upscaling STATIC
    upscaling/upscaler.cpp
    upscaling/upscaler.hpp
)
target_include_directories(xbridge_upscaling PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)

add_library(xbridge_shader STATIC
    shader/shader_cache.cpp
    shader/shader_cache.hpp
)
target_include_directories(xbridge_shader PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)

add_library(xbridge_runtime STATIC
    runtime/capability_probe.cpp
    runtime/capability_probe.hpp
)
target_include_directories(xbridge_runtime PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(xbridge_runtime PUBLIC xbridge_profiler d3d12 dxgi dxguid)

add_library(xbridge_renderer STATIC
    renderer/dx12_context.cpp
    renderer/dx12_context.hpp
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

add_custom_target(xbridge_shaders ALL DEPENDS ${XBRIDGE_COMPILED_SHADERS})

add_executable(xbridge_bench src/main.cpp)
add_dependencies(xbridge_bench xbridge_shaders)
target_link_libraries(xbridge_bench PRIVATE xbridge_renderer)

enable_testing()
add_executable(xbridge_tests tests/test_core.cpp)
target_link_libraries(xbridge_tests PRIVATE xbridge_profiler xbridge_memory xbridge_adaptive)
add_test(NAME xbridge_core_unit_tests COMMAND xbridge_tests)
