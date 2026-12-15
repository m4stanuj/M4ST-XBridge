# M4ST XBridge Phase II: Hardware Limit Optimization Report

**Date:** 2026-12-15  
**Target Laptop:** MSI Bravo 15 — AMD Ryzen 7 5800H (Zen 3, 8C/16T) | AMD Radeon RX 6500M (`0x1002:0x743f`, Navi 24 RDNA 2, 16 CUs, 64-bit GDDR6, 16 MB Infinity Cache, `4051.8 MB` physical VRAM, `3444.03 MB` OS DXGI local budget, PCIe 3.0 x4 link) | `15.38 GB` System RAM | Windows 11 x64  
**Branch:** `phase2-hardware-opt`

---

## 1. Phase II Subsystems Implemented & Verified

1. **`OpenWorldRunner` (`renderer/open_world_runner.{hpp,cpp}`):** Multi-pass DirectX 12 SM 6.5 engine simulating `8,192` procedural 3D instances (city slab, urban skyscrapers, moving avenue traffic, sidewalk pedestrians), 8 dynamic orbiting point lights, `Texture2DArray<BC7_UNORM>` (`64` slices x `256x256` mipmapped), Z-prepass (`D3D12_DSV_FLAG_READ_ONLY_DEPTH`), real `prev_uv - cur_uv` motion vectors, and moving `FfxCameraBasis` (`position`, `up`, `right`, `forward`) fed to FidelityFX FSR `3.1.6` and FG `3.1.6`.
2. **GPU-Driven Rendering (`shader/hlsl/open_world_cull.hlsl`):** 6-plane frustum culling + `RWByteAddressBuffer` atomic compaction driving `ExecuteIndirect` (`D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT` + `DRAW_INDEXED`). Cut active draws from `8,192 -> 3,983` (`-51.4%`) and CPU command recording from `0.709 ms -> 0.137 ms` (`-80.7%`).
3. **Transient Resource Aliasing (`memory/transient_allocator.{hpp,cpp}`):** Interval-coloring heap sharing via `D3D12MA::AllocateMemory` + `CreateAliasingResource` + explicit `D3D12_RESOURCE_BARRIER_TYPE_ALIASING` across `OW_ComputeScratch`, `OW_DxrShadowMask`, and `OW_PostScratch`, saving **`10.938 MB`** per render graph cleanly.
4. **4 GB VRAM Streaming & Residency (`memory/residency_manager.{hpp,cpp}`, `memory/direct_storage_streamer.{hpp,cpp}`):**
   - `Texture2DArray` paired with **Sampler Feedback Tier 1.0** (`FeedbackTexture2DArray<SAMPLER_FEEDBACK_MIN_MIP>` + stochastic 1-in-64 discard + `ResolveSubresourceRegion` `D3D12_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK`).
   - `CreateReservedResource` (`1024x1024` BC7 `64 KB` tiles) mapped via `UpdateTileMappings`.
   - **`LruResidencyManager`** upgraded with non-blocking **`ID3D12Device3::EnqueueMakeResident`** and 8-frame hysteresis, reducing `3600 MB` over-budget working-set peak local VRAM from **`3714.35 MB`** (over `3444.03 MB` OS cap) down to **`2586.59 MB`** (headless) / **`2761.85–2997.28 MB`** (windowed + FG) while eliminating synchronous `159.61 ms` WDDM paging spikes (`1% low 6.27 -> 26.24 FPS`).
   - **`DirectStorage 1.4.0`** (`GDeflate GPU`, `GDeflate CPU` via `DisableGpuDecompression = TRUE`, and uncompressed `None`) with non-blocking ring backpressure (`4` x `4 MB` slots), raising stacked `p2_F3` DXR 1% low from `6.05 -> 55.41 FPS`.
5. **RDNA 2 Adaptive Tier 2 VRS (`shader/hlsl/open_world_vrs_sri.hlsl`):** `8x8` tile `R8_UINT` Shading Rate Image (`1x1`, `1x2`, `2x1`, `2x2` — respecting `AdditionalShadingRatesSupported=FALSE`), delivering **`+228.29%`** FPS alone (`10.61 -> 34.81 FPS`) at native 1080p under pixel-bound load.
6. **DXR Tier 1.1 Inline RayQuery Shadows (`shader/hlsl/open_world_dxr.hlsl`):** `8x4` threadgroup `RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH>` over static unit-cube BLAS + dynamic 1024-instance TLAS rebuild (`PREFER_FAST_BUILD`). Under heavy `alu=1600` canyon overdraw, Z-prepass + DXR outran forward no-Z-prepass (`36.47 FPS` / `71.25 Displayed` vs `32.11 FPS` / `61.76 Displayed`) by eliminating occluded shading!
7. **Predictive Controller, Permutation Dedup, & Non-Admin AMD ADL (`adaptive/predictive_controller.*`, `shader/shader_cache.*`, `profiler/amd_adl_telemetry.*`):** Derivative frame-time + camera speed + streaming queue depth adaptation, 12 deduplicated PSOs, and live `atiadlxx.dll` GPU clock/temp/power polling.

---

## 2. Controlled Factorial A/B Results (`1920x1080`, `8192` Instances, `3600 MB` Working Set, `alu=700`, `camera-speed=2.0`)

Measured with identical scene workload across 90 measured frames (+20 warmup) on RX 6500M (`benchmarks/results/phase2_factorial_summary.json`):

| Config | Mode | Render Scale | Avg Rendered FPS | 1% Low FPS | Avg Frame (ms) | CPU Rec (ms) | Peak Local VRAM (MB) | Non-Local (MB) | Key Takeaway |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| `p2_A_baseline_native` | Headless | `1.00` | `10.60` | `9.72` | `94.37` | `0.709` | **`3714.35`** (Over!) | `82.91` | Over `3444 MB` budget; 8192 CPU draws |
| `p2_B_gpu_cull_only` | Headless | `1.00` | `10.71` (`+1.0%`) | `9.83` | `93.41` | **`0.137`** | `3714.35` | `82.91` | Draws cut `8192->3983`, CPU `-80.7%`; pixel-bound |
| `p2_C_residency_gdeflate_alias` | Headless | `1.00` | `10.63` (`+0.3%`) | `9.69` | `94.09` | `0.837` | **`2586.59`** | `86.51` | **`-1127.8 MB` VRAM saved** (`10.94 MB` aliased) |
| `p2_D_vrs_adaptive_sri_only` | Headless | `1.00` | **`34.79`** (`+228.3%`) | `32.48` | `28.75` | `0.667` | `3714.35` | `82.91` | Tier 2 `8x8` SRI clears 30 FPS at native 1080p |
| `p2_E_gpu_cull_plus_async` | Headless | `1.00` | `10.75` (`+1.3%`) | `9.88` | `93.05` | `0.226` | `3714.41` | `83.98` | Async `COMPUTE` queue hides 512-iter workload |
| `p2_F1_stack_gdeflate_gpu` | Headless | `0.67` | **`61.10`** (`+475.7%`) | `57.32` | `16.37` | `0.197` | `2741.60` | `90.78` | Full Phase II stack (FSR3 + VRS + Cull + LRU) |
| `p2_F2_stack_gdeflate_cpu` | Headless | `0.67` | `61.04` (`+475.1%`) | `56.63` | `16.38` | `0.220` | `2717.35` | `87.68` | CPU GDeflate parity once ring backpressure is async |
| `p2_F3_stack_dxr_shadows` | Headless | `0.67` | **`58.19`** (`+448.3%`) | `55.41` | `17.18` | `0.418` | `2741.86` | `98.78` | DXR 1.1 RT shadows cost `-2.91 FPS` (`-4.8%`) |
| `p2_G_win_opt_no_fg` | Windowed | `0.67` | **`61.40`** | `58.25` | `16.29` | `0.240` | `2761.85` | `138.09` | DXGI `PresentCount`: **`60.57` Displayed FPS** |
| `p2_H_win_opt_with_fg` | Windowed | `0.67` | **`50.14`** | `47.11` | `19.94` | `0.224` | `2997.27` | `154.57` | DXGI `PresentCount`: **`96.39` Displayed FPS** |
| `p2_I_win_dxr_with_fg` | Windowed | `0.67` | **`42.64`** | `13.30` | `23.45` | `0.428` | `2997.28` | `162.57` | DXGI `PresentCount`: **`82.24` Displayed FPS** (`max=75.19ms`) |

> **Telemetry Transparency Note:** In this un-elevated shell (`Administrators: Group used for deny only`), `presentmon.exe` emitted an elevation warning and did not record ETW target rows; therefore windowed Displayed FPS above is measured directly in-process via Windows `IDXGISwapChain4::GetFrameStatistics` (`PresentCount`) and `GetLastPresentCount` rather than ETW compositor timestamps.

---

## 3. Heavy Shader Cliff (`alu=1600`) & 3,000-Frame Soak Validation

- **Heavy Cliff (`alu=1600`, `3600 MB` working set):**
  - `p2_heavy_base` (1080p native naive): **`4.57 FPS`** (`218.62 ms/frame`, `3714.35 MB` VRAM).
  - `p2_heavy_opt_fg` (Predictive DRS -> `0.50` `960x544` + FSR 3.1.6 + FG): **`32.11` Rendered / `61.76` Displayed FPS**, `2997.27 MB` VRAM.
  - `p2_heavy_dxr_fg` (Same + Z-Prepass + DXR 1.1 shadows): **`36.47` Rendered / `71.25` Displayed FPS**, `1% low = 33.41 FPS`, `2997.28 MB` VRAM.
- **3,000-Frame Soak (`benchmarks/results/phase2_soak_report.json`):**
  - **Duration:** `62.557 s` (`3000` measured rendered frames at `camera-speed=2.2`, `3600 MB` streaming pool, FSR `3.1.6` + FG).
  - **Rendered / Displayed FPS:** **`48.101` Rendered FPS** (`1% low = 28.801`, `p99 = 29.129 ms`, `max = 80.284 ms`) / **`95.96` DXGI Displayed FPS**.
  - **VRAM & Stability:** Peak Local VRAM = **`2997.270 MB`** (`vram_q1_mb = 2997.27` -> `vram_q4_mb = 2997.27`, **`vram_drift_mb = 0.0`**, leak = `false`), frame-time drift = **`-1.782 ms`** (zero thermal throttling slowdown).
  - **AMD ADL Hardware Telemetry:** Avg Edge = **`63.07 °C`**, Peak Hotspot = **`88.00 °C`**, Avg GFX Clock = **`2228.40 MHz`**, Avg Mem Clock = **`1985.89 MHz`**, Avg ASIC Power = **`45.47 W`**.
- **RGA `2.15` (`gfx1034`) Shader Verification:** `0` SGPR spills and `0` VGPR spills across all 5 Phase II SM 6.5 stages (`open_world_cull.cs`: `20S/16V`, `open_world_dxr.cs`: `36S/45V`, `open_world_scene.vs`: `40S/32V`, `open_world_scene.ps`: `58S/76V`, `open_world_vrs_sri.cs`: `28S/87V`).

---

## 4. Honest Engineering Verdict: Can MSI Bravo 15 (RX 6500M) Sustain Series S-Like `1080p` @ `30` Rendered / `60` Generated FPS?

**Verdict: Conditional YES — ONLY with strict architectural bounding and FSR upscaling; NOT at native 1080p or naive asset residency.**
1. **Achievable & Sustained (`<= 30 / 60+ FPS`):** With GPU frustum culling (`ExecuteIndirect`), RDNA 2 Tier 2 Adaptive VRS (`8x8` SRI), Early Z-prepass, asynchronous `EnqueueMakeResident` LRU capping `< 3.00 GB`, non-blocking DirectStorage ring streaming, and FSR `3.1.6` Quality (`0.67`, `1288x728`) to Performance (`0.50`, `960x544`) + FSR `3.1.6` FG, the RX 6500M sustained **`48.10` rendered / `95.96` displayed FPS** over 3,000 open-world frames (`alu=700`), and still held **`36.47` rendered / `71.25` displayed FPS** under heavy `alu=1600` + DXR 1.1 shadows.
2. **Physical Hardware Boundaries Encountered:**
   - **VRAM Ceiling (`3444.03 MB` OS budget):** Enabling FG consumes `+235.4 MB` (`2761.8 -> 2997.3 MB`), leaving only `~447 MB` total margin. Exceeding `3.44 GB` without aggressive async eviction drops frame pacing into OS page migration spikes.
   - **FG Overhead on 16 CUs / 64-bit Bus:** FSR 3.1.6 FG costs `-11.26` rendered FPS (`61.40 -> 50.14 FPS`, `-18.3%`), and adding DXR + FG on this narrow 64-bit bus widens worst-case frame spikes (`1% low = 13.30 FPS` at `0.67` scale vs `33.41 FPS` once Predictive DRS drops to `0.50` scale).
   - **No Hardware VCN Encoder / PCIe 3.0 x4:** PCIe bandwidth (`~3.1 GB/s` practical) makes unthrottled VRAM spillover fatal (`94–218 ms` baseline frames), proving bounded LRU residency + async `EnqueueMakeResident` is mandatory rather than optional.
