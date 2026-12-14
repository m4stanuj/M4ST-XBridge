# M4ST XBridge — Development Roadmap

## Aspirational Performance Target (Stretch Goal, Not Guaranteed)
- **Output:** 1920x1080
- **Rendered:** 30 FPS
- **Displayed (with supported FSR 3.1.6 FG / AFMF 2):** ~60 FPS
- **Constraint:** Maintain stable VRAM residency within the RX 6500M's ~3,444 MB OS local budget without PCIe x4 thrashing.

## Milestones (L0–L15)
- [x] **L0 — Development environment ready:** Verified VS 18 (`cl.exe` 19.52), CMake 4.4.4, Ninja 1.13.2, Windows SDK `10.0.22621.0` (`dxc.exe`, `d3d12.h`, `dxgi1_6.h`), RX 6500M & Ryzen 7 5800H.
- [x] **L1 — Repository security and license audit:** Audited 16 upstream projects; rejected `XCL`, `californiaAlmonds/OpenScarlett` (DMCA 451), `ScarlettX` (unlicensed), `vkd3d-proton` (LGPL/Linux); isolated copyleft (`OpenEra`, `XValkyrie`, `OpenCommunityEdition/OpenScarlett`, `OptiScaler`).
- [x] **L2 — DirectX 12 test application running:** Multi-pass C++20 D3D12 engine (`xbridge_bench`) verified on RX 6500M in both headless offscreen and windowed `IDXGISwapChain4` (`FLIP_DISCARD` + `ALLOW_TEARING`).
- [x] **L3 — GPU telemetry and baseline benchmarks:** QPC frame pacing, 1% low / p95 / p99 frame times, DXGI VRAM budget/usage, process RAM, JSON/CSV export.
- [x] **L4 — VRAM allocator and residency management (In Progress — Core Integrated):** `D3D12MemoryAllocator` v3.3.1 TLSF sub-allocator + `VramBudgetController` integrated; next: `D3DX12Residency` LRU paging + `UploadRingBuffer`.
- [ ] **L5 — Texture streaming engine:** Integrate `DirectStorage` NuGet (async NVMe-to-VRAM + GDeflate GPU decompression with 8–16 MB staging cap).
- [ ] **L6 — Shader translation and caching:** Expand `ID3D12PipelineLibrary` PSO disk cache (`35.10 ms` -> `0.41 ms` verified) + RGA offline `gfx1034` VGPR/ISA analysis + clean-room DXBC/shader-lift prototype.
- [ ] **L7 — Authorized Xbox compatibility samples:** Clean-room GDK runtime shim boundary + `Xbox-GDK-Samples` bring-up harness.
- [ ] **L8 — FSR integration:** Integrate AMD FidelityFX SDK `v2.4.0` FSR 3.1.6 upscaling (and benchmark FSR 4.1.2 INT8 fallback vs FSR 3.1.6 on RX 6500M).
- [ ] **L9 — Frame generation integration:** Integrate FSR 3.1.6/3.1.7 analytical FG + PresentMon v2 `PM_METRIC_APPLICATION_FPS` vs `PM_METRIC_DISPLAYED_FPS` telemetry.
- [ ] **L10 — Adaptive quality controller:** Upgrade `AdaptiveQualityController` with GPU-busy & VRAM-residency-aware multi-knob scaling (DRS + LOD bias + shadow/effect tier).
- [ ] **L11 — Autonomous optimization loop:** Automated experiment sweeps, checkpointing, and regression rollback in `agents/`.
- [ ] **L12 — Long-duration stability testing:** 30+ minute thermal, VRAM fragmentation, and soak tests on MSI Bravo 15.
- [ ] **L13 — Performance comparison with existing runtimes:** Reproducible head-to-head comparison on authorized workloads.
- [ ] **L14 — RX 6500M optimized release:** Tuned `rx6500m.json` profile & reproducible release packaging.
- [ ] **L15 — Universal AMD RDNA compatibility research:** Generalize profiles across RDNA 1/2/3/4 mobile & desktop GPUs.
