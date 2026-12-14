# M4ST XBridge — System Architecture

## 1. Design Principles
- **Modular C++20 Libraries:** Clean separation across `runtime`, `shader`, `memory`, `renderer`, `upscaling`, `adaptive`, and `profiler` so each subsystem is independently testable via CTest.
- **Discrete RX 6500M First:** On dual-GPU laptops (Ryzen 7 5800H Cezanne iGPU + RX 6500M Navi 24 dGPU), `runtime::select_best_adapter` enforces `DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE` + discrete VRAM verification (`>= 1024 MB`) so workloads never silently run on the 496 MB iGPU.
- **4 GB VRAM Ceiling Awareness:** Windows reports ~3,444 MB OS local budget (`DXGI_MEMORY_SEGMENT_GROUP_LOCAL`) out of 4,051 MB physical VRAM. `VramBudgetController` enforces an `85%` safe envelope (`~2,927 MB`) and triggers adaptive scale/residency reduction before PCIe 4.0 x4 spillover occurs.

## 2. Subsystem Dependency Graph

```
src/main.cpp (xbridge_bench)
  └── xbridge_renderer (D3D12 command lists, swapchain/offscreen, frame pacing)
        ├── xbridge_runtime   (DXGI 1.6 adapter selection, D3D12 feature tiers)
        ├── xbridge_shader    (SM 6.0 DXIL .cso loader, FNV-1a, ID3D12PipelineLibrary cache)
        ├── xbridge_memory    (VramBudgetController + D3D12MemoryAllocator v3.3.1)
        ├── xbridge_adaptive  (EMA DRS + VRAM pressure controller)
        ├── xbridge_upscaling (CAS pass / FidelityFX FSR 3.1.6 slot)
        └── xbridge_profiler  (QPC frame metrics, 1% low, RAM/VRAM, JSON/CSV)
```

## 3. Data Flow Per Frame
1. Wait on triple-buffered frame fence (`kFrameCount = 3`).
2. Check if `AdaptiveQualityController` updated `render_scale`; if dimensions changed, drain GPU and resize `internal_rt` via `D3D12MA::Allocator`.
3. **Pass 1 (Internal Render):** Render scene into `internal_rt` (`render_w x render_h`).
4. **Pass 2 (Upscale/Sharpen):** Transition `internal_rt` to `PIXEL_SHADER_RESOURCE`; run `upscale_blit` CAS pass onto `1920x1080` output target.
5. Present (`DXGI_PRESENT_ALLOW_TEARING` when windowed) or fence-sync (headless benchmark).
6. Sample `IDXGIAdapter4::QueryVideoMemoryInfo` + `GetProcessMemoryInfo` and feed `VramBudgetController` -> `AdaptiveQualityController`.
