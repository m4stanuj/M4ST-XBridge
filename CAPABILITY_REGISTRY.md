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
| **PresentMon Console** | READY | `PresentMon 2.6.1` (`Intel.PresentMon.Console`) installed & verified with `--v2_metrics` ETW capture |
| **D3D12MemoryAllocator** | READY | `v3.3.1` (`effc7ad`) integrated via CMake `FetchContent` |
| **DirectStorage** | READY | `Microsoft.Direct3D.DirectStorage 1.4.0` NuGet integrated (`2.17 GB/s` NVMe->VRAM verified) |
| **AMD FidelityFX SDK** | READY | `v2.4.0` (`Kits/FidelityFX`) — RX 6500M enumerates Upscalers `[4.1.2] [3.1.6] [2.3.4]` & FrameGen `[3.1.6]` |
| **RX 6500M DirectX 12** | READY | `Vendor=0x1002`, `Device=0x743f`, `SM 6.7`, Wave Ops `32-64`, `DXR 1.1`, `Mesh 1.0`, `Sampler Feedback 1.0`, `VRS 2`, `Allow Tearing = yes` |
| **Radeon GPU Analyzer (RGA)** | READY | `rga.exe 2.15.0.30` portable in `build\release\_deps\rga-2.15` (`gfx1034` Navi 24 ISA verified) |
| **PIX** | NOT_INSTALLED | Optional external GUI analyzer (`Microsoft.PIX 2612.02` available via `winget`) |

---

## 2. Internal M4ST-XBridge Subsystems

| Subsystem | Module | Status | Key Implemented Capabilities |
| :--- | :--- | :--- | :--- |
| **XBridge Runtime** | `runtime/` (`xbridge_runtime`) | ACTIVE (L7/L15) | RX 6500M adapter selection, D3D12 feature probe, `rdna_profiles` (`APU`/`RDNA1–4`), clean-room `gdk_shim`, `sk_pso_translate` (`ID3D12Device2` hardware-verified) |
| **XBridge Shader** | `shader/` (`xbridge_shader`) | ACTIVE (L6/P2) | `dxc.exe` SM 6.0/6.5 DXIL (`stress_scene`, `open_world_{cull,vrs_sri,dxr,scene}`), `ID3D12PipelineLibrary`, `ShaderPermutationRegistry` dedup |
| **XBridge Memory** | `memory/` (`xbridge_memory`) | ACTIVE (L4–L5/P2) | `D3D12MA v3.3.1`, `TransientAliasedPool`, `UploadRingBuffer`, `LruResidencyManager` (`EnqueueMakeResident`), `DirectStorageStreamer` (`GDeflate` GPU/CPU + non-blocking ring) |
| **XBridge Render** | `renderer/` (`xbridge_renderer`) | ACTIVE (L2/P2) | Multi-pass DX12 (`Dx12BenchmarkRunner` & `OpenWorldRunner`: SM 6.5 GPU Cull + `ExecuteIndirect`, Sampler Feedback, Tiled/Reserved, DXR 1.1 `RayQuery`, Tier 2 `8x8` SRI, FG) |
| **XBridge Upscaling** | `upscaling/` (`xbridge_upscaling`) | ACTIVE (L8–L9) | CAS pass + `FfxBridge` supporting **FSR `3.1.6`**, **FSR `4.1.2`**, and **FSR `3.1.6` Analytical Frame Generation** with live `FfxCameraBasis` |
| **XBridge Adaptive** | `adaptive/` (`xbridge_adaptive`) | ACTIVE (L10/P2) | EMA DRS (`0.50..1.00`) + `PredictiveController` (derivative frame-time, camera speed, streaming queue -> scale, VRS preset, mip LOD bias) |
| **XBridge Observer** | `profiler/` + `agents/presentmon_capture.py` | ACTIVE (L3/P2) | QPC 1% low, p95/p99, DXGI VRAM/non-local spillover & `PresentCount`, non-admin AMD `atiadlxx.dll` ADL telemetry, PresentMon `v2.6.1` ETW |
| **XBridge Security** | `security/audit_deps.py` | ACTIVE (L1) | Automated license & commit-pinning supply-chain validator over `third_party/MANIFEST.json` |
