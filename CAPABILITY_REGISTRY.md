# CAPABILITY REGISTRY

Last Updated: 2026-12-14  
Target Hardware: **MSI Bravo 15** — AMD Ryzen 7 5800H (8C/16T) | AMD Radeon RX 6500M (Navi 24, RDNA 2, 4051 MB Dedicated VRAM) | 15.38 GB RAM | Windows 11 x64

---

## 1. Local Toolchain & Hardware Capabilities (Empirically Verified)

| Capability | Status | Verified Detail |
| :--- | :--- | :--- |
| **MSVC C++20 Compiler** | READY | `cl.exe` `19.52.37032.0` (VS 18 / 2026 Community `14.52.37025`) |
| **CMake & Ninja** | READY | `cmake` `4.4.4`, `ninja` `1.13.2` |
| **Windows 10/11 SDK** | READY | `10.0.22621.0` (`d3d12.h`, `dxgi1_6.h`, `dxc.exe`, `dxcompiler.dll`, `dxil.dll`) |
| **RX 6500M DirectX 12** | READY | `Vendor=0x1002`, `Device=0x743f`, `SM 6.7`, Wave Ops `32-64`, `DXR Tier 1.1`, `Mesh Tier 1.0`, `Sampler Feedback Tier 1.0`, `VRS Tier 2`, `Allow Tearing = yes` |
| **DXGI VRAM Budget** | READY | Dedicated `4051 MB`, OS Local Budget `3444.0 MB`, Non-Local `7226.7 MB` |
| **Python Automation** | READY | Python venv (`m4st_peak_arsenal\.venv`), `uv`, `gh` CLI (`m4stanuj`) |
| **PIX / PresentMon / RGP / RGA** | NOT_INSTALLED | Not yet installed locally (`PIX: False`, `PresentMon: not found`). Can be installed via winget/GPUOpen when needed for deep ETW/ISA capture. |
| **Vulkan SDK (`VULKAN_SDK`)** | NOT_INSTALLED | `vulkaninfo.exe` present in `System32`; full Vulkan SDK headers/glslc not installed yet (deferred until Vulkan backend phase). |

---

## 2. Internal M4ST-XBridge Subsystems

| Subsystem | Module | Status | Key Implemented Capabilities |
| :--- | :--- | :--- | :--- |
| **XBridge Runtime** | `runtime/` (`xbridge_runtime`) | ACTIVE (L2) | DXGI 1.6 high-performance discrete adapter selection (`RX 6500M`), D3D12 feature tier & memory probing |
| **XBridge Shader** | `shader/` (`xbridge_shader`) | ACTIVE (L2/L6) | Build-time `dxc.exe` SM 6.0 DXIL compilation, FNV-1a bytecode hashing, `ID3D12PipelineLibrary` PSO disk cache (`35.10 ms` -> `0.41 ms`) |
| **XBridge Memory** | `memory/` (`xbridge_memory`) | ACTIVE (L4) | `VramBudgetController` (4 GB safe budget ratio `0.85`, Nominal/Elevated/Critical/OverBudget pressure classification) + D3D12MA integration in progress |
| **XBridge Render** | `renderer/` (`xbridge_renderer`) | ACTIVE (L2) | Multi-pass D3D12 engine (dynamic internal render target + CAS upscale blit to 1080p), headless & windowed `IDXGISwapChain4` (`FLIP_DISCARD` + `ALLOW_TEARING`) |
| **XBridge Upscaling** | `upscaling/` (`xbridge_upscaling`) | ACTIVE (L2) | Contrast-Adaptive Sharpening (`RCAS`-style) upscaler pass + FidelityFX FSR 3.1.6 slot |
| **XBridge Adaptive** | `adaptive/` (`xbridge_adaptive`) | ACTIVE (L10-proto) | EMA-smoothed Dynamic Resolution Scaling (`0.50..1.00`) targeting `33.33 ms` (30 FPS) with hysteresis + VRAM pressure clamping |
| **XBridge Observer** | `profiler/` (`xbridge_profiler`) | ACTIVE (L3) | QPC frame pacing, avg/min/max/p95/p99 frame times, true 1% low FPS, DXGI local/non-local VRAM & process RAM, JSON/CSV export, explicit rendered vs displayed FPS separation |
| **XBridge Evolution** | `agents/` | ACTIVE (L11-proto) | `benchmark_runner.py` automated baseline-vs-candidate experiment runner and regression delta reporting |
