# RESEARCH INDEX

All upstream repositories and technologies audited for M4ST-XBridge (verified 2026-12-14).

## 1. D3D12 Memory, Asset Streaming & Translation

| Project | URL | License | Verdict | Key Technical Findings |
| :--- | :--- | :--- | :--- | :--- |
| **D3D12MemoryAllocator (v3.3.1)** | https://github.com/GPUOpen-LibrariesAndSDKs/D3D12MemoryAllocator | MIT | **ADOPT** | TLSF sub-allocation, custom capped pools, tight alignment, DXGI budget tracking. Limit `GPU_UPLOAD` ReBAR usage over RX 6500M PCIe x4 link. |
| **DirectX-Graphics-Samples (`D3DX12Residency`)** | https://github.com/microsoft/DirectX-Graphics-Samples | MIT | **ADOPT (`D3DX12Residency`)** | Turnkey LRU `MakeResident`/`Evict` + OS trim notifications for 4 GB VRAM ceiling; pair with `DirectX-Headers`. |
| **DirectStorage** | https://github.com/microsoft/DirectStorage | MIT (headers) / MS Binary (DLLs) | **ADOPT (NuGet)** | Async NVMe-to-VRAM + GDeflate GPU decompression. Tune `SetStagingBufferSize(8-16MB)` + `CreateQueue1()` to save 4 GB VRAM. |
| **SamplerFeedbackStreaming** | https://github.com/GameTechDev/SamplerFeedbackStreaming | MIT | **REFERENCE_ONLY** | Archived/discontinued; non-Intel `UpdateTileMappings` fragmentation stalls. |
| **vkd3d-proton** | https://github.com/HansKristian-Work/vkd3d-proton | LGPL-2.1-or-later | **REJECT (Core)** | Targets Linux/Wine/RADV; unnecessary Vulkan translation overhead on native Windows 11 D3D12. |

## 2. AMD RDNA 2 Upscaling, Frame Generation & Profiling

| Project | URL | License | Verdict | Key Technical Findings |
| :--- | :--- | :--- | :--- | :--- |
| **AMD FidelityFX SDK (`v2.4.0`)** | https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK | MIT (framework) / AMD Binary (DLLs) | **ADOPT** | FSR 3.1.6 upscaling & FSR 3.1.6/3.1.7 FG fully supported on RX 6500M (~230-255 MB 1080p VRAM cost). FSR 4.1.2 INT8 upscaling supported on RX 6000; FSR 4.0.2 ML FG requires RX 9000+ (unsupported on RDNA 2). |
| **PresentMon** | https://github.com/GameTechDev/PresentMon | MIT | **ADOPT** | Separates `PM_METRIC_APPLICATION_FPS` (rendered) from `PM_METRIC_DISPLAYED_FPS` (generated), `PM_METRIC_FRAME_TYPE`, and `PM_METRIC_GPU_BUSY`. |
| **GPUOpen RGP / RMV / RGA / ISA Spec** | https://github.com/GPUOpen-Tools | MIT | **ADOPT (Tools)** | Headless capture (`RadeonDeveloperPanelCLI`) and offline DX12 RDNA2 ISA/VGPR analysis (`rga -s dx12`). |
| **OptiScaler** | https://github.com/optiscaler/OptiScaler | GPL-3.0 | **REFERENCE_ONLY** | GPL-3.0 proxy DLL; anti-cheat unsafe; not embedded in MIT core. |

## 3. Compatibility Layer & Test Suite Audit

| Project | URL | License | Verdict | Key Technical Findings |
| :--- | :--- | :--- | :--- | :--- |
| **Xbox-GDK-Samples** | https://github.com/microsoft/Xbox-GDK-Samples | MIT | **ADOPT (Tests)** | Official Microsoft clean-room bring-up & API conformance target suite. |
| **scarlett-kit** | https://github.com/tickernelz/scarlett-kit | MIT (+Apache-2.0) | **NEEDS_DEEPER_INSPECTION** | Clean `xbox_side/` vs `pc_side/` split; currently Wine/vkd3d-proton Makefile build requiring user GDKX headers. |
| **OpenEra** | https://github.com/PlutonusDev/OpenEra | GPL-3.0 | **REFERENCE_ONLY** | Exemplary clean-room recording-stand-in policy; GPL-3.0 copyleft prevents MIT embedding. |
| **XValkyrie** | https://github.com/sammwyy/xvalkyrie | GPL-3.0 | **REFERENCE_ONLY** | Dual Durango+Scarlett reference; GPL-3.0 copyleft prevents MIT embedding. |
| **OpenScarlett (OpenCommunityEdition)** | https://github.com/OpenCommunityEdition/OpenScarlett | AGPL-3.0-or-later | **REFERENCE_ONLY** | AGPL-3.0 copyleft + disassembly provenance in docs. |
| **ScarlettX** | https://github.com/Freminet/ScarlettX | UNLICENSED | **REJECT** | No `LICENSE` file; stalled. |
| **XCL** | https://github.com/xcl-dev/xcl | GPL-3.0-or-later | **REJECT** | DMCA-blocked (`HTTP 451`) + tainted provenance. |
| **OpenScarlett (californiaAlmonds)** | https://github.com/californiaAlmonds/OpenScarlett | MIT | **REJECT** | DMCA-blocked (`HTTP 451`) + tainted provenance. |
