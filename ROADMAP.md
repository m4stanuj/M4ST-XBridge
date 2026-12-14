# M4ST XBridge — Development Roadmap

## Aspirational Performance Target (Stretch Goal, Not Guaranteed)
- **Output:** 1920x1080
- **Rendered:** 30 FPS
- **Displayed (with supported FSR 3.1.6 FG / AFMF 2):** ~60 FPS
- **Constraint:** Maintain stable VRAM residency within the RX 6500M's ~3,444 MB OS local budget without PCIe x4 thrashing.

## Milestones (L0–L15)
- [x] **L0 — Development environment ready:** Verified VS 18 (`cl.exe` 19.52), CMake 4.4.4, Ninja 1.13.2, Windows SDK `10.0.22621.0`, RX 6500M & Ryzen 7 5800H.
- [x] **L1 — Repository security and license audit:** Audited 16 upstream projects; rejected `XCL`, `californiaAlmonds/OpenScarlett` (DMCA 451), `ScarlettX` (unlicensed), `vkd3d-proton` (LGPL/Linux); isolated copyleft (`OpenEra`, `XValkyrie`, `OpenCommunityEdition/OpenScarlett`, `OptiScaler`).
- [x] **L2 — DirectX 12 test application running:** Multi-pass C++20 D3D12 engine (`xbridge_bench`) verified on RX 6500M in headless & windowed `IDXGISwapChain4`.
- [x] **L3 — GPU telemetry and baseline benchmarks:** QPC frame pacing, 1% low / p95 / p99, DXGI VRAM/RAM, JSON/CSV export, PresentMon v2.6.1 ETW integration.
- [x] **L4 — VRAM allocator and residency management:** `D3D12MemoryAllocator v3.3.1`, fence-tracked `UploadRingBuffer`, `VramBudgetController`, `LruResidencyManager`, and `d3dx12Residency.h` integrated.
- [x] **L5 — Texture streaming engine:** `Microsoft.Direct3D.DirectStorage 1.4.0` integrated (`12 MB` staging, `4 MB` chunks, verified `2.17 GB/s` NVMe->RX 6500M VRAM).
- [x] **L6 — Shader translation and caching (Core Complete):** `dxc.exe` SM 6.0 DXIL build pipeline, `ID3D12PipelineLibrary` PSO disk cache (`35.10 ms -> 0.41 ms`), and `WaveActiveSum` Async Compute queue overlap (`+5.35%` 1% low).
- [x] **L7 — Authorized Xbox compatibility samples (Foundation Complete):** Clean-room `gdk_shim` (`XTaskQueue`, `XAsync`, `XMemAlloc`) implemented & tested; `scarlett-kit/graphics/pc_side/` + `Xbox-GDK-Samples` mapped cleanly.
- [x] **L8 — FSR integration:** AMD FidelityFX SDK `v2.4.0` integrated; both **FSR `3.1.6`** (`144.65 FPS`) and **FSR `4.1.2` INT8** (`111.57 FPS`) verified on RX 6500M.
- [x] **L9 — Frame generation integration:** **FSR `3.1.6` Analytical Frame Generation** + FG Swapchain integrated & verified with PresentMon v2.6.1 (`40.91 FPS` rendered -> `81.64 FPS` ETW displayed).
- [x] **L10 — Adaptive quality controller (Core Complete):** EMA DRS (`0.50..1.00`) + VRAM pressure clamp verified (`22.96 -> 30.98 FPS` on RX 6500M); next: multi-knob FSR-version & LOD switching.
- [x] **L11 — Autonomous optimization loop:** Multi-knob autotuner (`agents/autotuner.py`) evaluated 5 candidates, rejected sub-30-FPS `fsr4_77pct`, and exported tuned `rx6500m_tuned.json` (`35.942 FPS` rendered / `71.60 FPS` displayed).
- [x] **L12 — Long-duration stability testing:** 1500-frame soak (`agents/soak_test.py`) verified `0.0 MB` VRAM drift and `0.307 ms` frame-time drift (`44.433 FPS` avg / `42.975 FPS` 1% low).
- [x] **L13 — Performance comparison with existing runtimes:** Reproducible head-to-head matrix published in `docs/COMPARISON.md` (`Native 1080p` vs `CAS` vs `FSR 3.1.6` vs `FSR 4.1.2` vs `FSR 3.1.6 + FG`).
- [x] **L14 — RX 6500M optimized release:** `profiles/rx6500m_tuned.json` and portable release bundler (`scripts/package.ps1` -> `dist/M4ST-XBridge-win64-rx6500m/`).
- [x] **L15 — Universal AMD RDNA compatibility research:** Implemented `rdna_profiles` classifier (`profiles/rdna_universal.json`) across `APU` / `RDNA 1–4`, verified cross-adapter (`RX 6500M` `102.54 FPS` vs `Cezanne iGPU` `33.74 FPS`) and live GPU `sk_pso_translate` (`ID3D12Device2::CreatePipelineState` succeeded).
