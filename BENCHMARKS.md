# BENCHMARKS — AMD Radeon RX 6500M (MSI Bravo 15)

**Hardware Verified (`xbridge_bench.exe --probe`):**
- **CPU:** AMD Ryzen 7 5800H with Radeon Graphics (8C/16T)
- **Primary dGPU:** AMD Radeon RX 6500M (`Vendor=0x1002`, `Device=0x743f`, `4051 MB` Dedicated VRAM, `3444.03 MB` OS Local Budget, `SM 6.7`, Wave Ops `32-64`, `DXR Tier 1.1`, `Mesh Tier 1.0`, `Sampler Feedback Tier 1.0`, `VRS Tier 2`, `Allow Tearing = yes`)
- **FidelityFX SDK `v2.4.0` Providers Enumerated on RX 6500M:** Upscalers `[4.1.2] [3.1.6] [2.3.4]`, FrameGen `[3.1.6]`
- **System RAM:** `15.38 GB`

> **Rendered FPS** is always recorded separately from **Displayed (Frame-Generated) FPS** using QPC frame pacing (`xbridge_bench`) and independent **PresentMon v2.6.1 ETW** traces.

## 1. FidelityFX FSR 3.1.6 & Frame Generation + PresentMon ETW (`1920x1080` Windowed, `scale=0.67`, `800 draws`, `550 ALU`)

| Mode | App Rendered FPS (QPC) | 1% Low Rendered FPS | Avg Render Frame (ms) | PresentMon ETW Displayed FPS | ETW Frame Interval (ms) | Displayed / Captured Frames | Peak Local VRAM (MB) |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **FSR `3.1.6` Upscaling (FG OFF)** | **46.484** | **41.555** | 21.513 | **46.68** | 21.422 | `138 / 138` | 218.465 |
| **FSR `3.1.6` + FG `3.1.6` (FG ON)** | **40.909** (`-5.58`) | **34.573** | 24.444 | **81.64** (`+74.9%`) | 12.204 | `277 / 278` | **453.387** (`+234.9`) |

## 2. FSR `3.1.6` vs FSR `4.1.2` INT8 Upscaling (`1286x724 -> 1080p` Headless, `800 draws`, `128 ALU`)

| Upscaler | Avg Rendered FPS | 1% Low FPS | Avg Frame (ms) | Peak Local VRAM (MB) | Peak RAM (MB) |
| :--- | ---: | ---: | ---: | ---: | ---: |
| **FSR `3.1.6` (Analytical)** | **144.65** | **139.18** | **6.91** | 189.22 | 89.54 |
| **FSR `4.1.2` (INT8 ML)** | 111.57 | 106.57 | 8.96 (`+2.05 ms`) | **141.46** | 108.80 |

## 3. DirectStorage `1.4.0` & Async Compute (`RX 6500M`)

| Benchmark | Config | Measured Throughput / FPS | 1% Low FPS | Latency / Notes |
| :--- | :--- | ---: | ---: | :--- |
| **DirectStorage `1.4.0` NVMe -> VRAM** | `64 MB`, `12 MB` staging, `4 MB` chunks | **2.17 GB/s** | — | `28.78 ms` transfer |
| **Serial Compute (`600 draws, 128 ALU, 4096 cs`)** | Direct Queue only | 84.85 FPS | 72.15 FPS | `11.79 ms` avg (`13.86 ms` max) |
| **Async Compute (`600 draws, 128 ALU, 4096 cs`)** | Dedicated `COMPUTE` Queue | **86.07 FPS** | **76.01 FPS** (`+5.35%`) | `11.62 ms` avg (`13.16 ms` max) |

## 4. Core Baselines & Adaptive DRS (`D3D12MA v3.3.1`, FG OFF)

| Scenario | Resolution / Scale | Avg Rendered FPS | 1% Low FPS | Avg Frame (ms) | Peak Local VRAM (MB) |
| :--- | :--- | ---: | ---: | ---: | ---: |
| **Heavy Native Baseline (`800 draws, 600 ALU`)** | `1920x1080` (`1.00`) | 22.958 | 22.718 | 43.558 | 34.273 |
| **Heavy + Adaptive DRS (`target=30 FPS`)** | `1920x1080` -> `0.85` | **30.983** (`+34.96%`) | **27.933** (`+22.96%`) | **32.276** | 34.273 |
| **VRAM Pressure Guard (`+3000 MB` D3D12MA, `256 ALU`, `60` frames)** | `1920x1080` -> `0.50` | 132.101 | — | — | **3042.273 / 3444.031** |

## 5. L11 Autotuner & L12 1500-Frame Stability Soak + RGA `gfx1034` ISA (`2026-12-14`)
- **L11 Multi-Knob Winner (`800 draws, 650 ALU`, [rx6500m_tuned.json](profiles/rx6500m_tuned.json)):**
  - Baseline `1080p`: `20.703 FPS` rendered (`20.404 FPS` 1% low) -> Selected `fsr3_67pct_fg`: **`35.942 FPS` rendered** (`34.730 FPS` 1% low), **`71.60 FPS` PresentMon ETW displayed**, `453.387 MB` VRAM. (`fsr4_77pct` rejected at `29.252 FPS < 30.0`.)
- **L12 1500-Frame Soak (`FSR 3.1.6 + Adaptive DRS + DirectStorage 32 MB`, `800 draws, 256 ALU`):**
  - `1500` frames: `44.433 FPS` avg, `42.975 FPS` 1% low, `23.097 ms` p99, `221.215 MB` peak VRAM, **`0.0 MB` VRAM drift**, `0.307 ms` frame-time drift.
- **RGA `2.15` `gfx1034` (RX 6500M) Shader Stats:**
  - `async_compute.hlsl`: `8 SGPRs`, `11 VGPRs`, `0 spills`, `620 B` ISA.
  - `stress_scene.hlsl` (`VS` / `PS`): `28 SGPRs / 14 VGPRs` (`968 B`) and `4 SGPRs / 28 VGPRs` (`808 B`), `0 spills`.

## 6. L15 Cross-Adapter & Live Hardware Xbox-PSO Verification (`2026-12-14`)
- **Live Hardware Xbox-to-PC PSO Compile (`--verify-xbox-pso` on RX 6500M):** `160 B -> 136 B` (`replaced=4, kept=1, renumbered=1, dropped=1, blocked=0`), `ID3D12Device2::CreatePipelineState` **SUCCEEDED**.
- **Cross-Adapter Comparison (`1920x1080`, `1.00` scale, `600 draws, 128 ALU`, CAS):**
  - `[0] AMD Radeon RX 6500M` (`AMD_RDNA2_LowVRAM_4GB`): **`102.537 FPS`** (`9.753 ms` avg, `96.134 FPS` 1% low, `34.273 MB` VRAM) — **`3.04x` faster** than APU iGPU.
  - `[1] AMD Radeon(TM) Graphics` (`AMD_APU_SharedVRAM`, Cezanne): **`33.740 FPS`** (`29.638 ms` avg, `32.174 FPS` 1% low, `53.324 MB` / `7698.012 MB` shared budget).

## 7. RDNA 2 Variable Rate Shading (VRS Tier 2) & `ExecuteIndirect` Batching (`2026-12-14`)

| Optimization Experiment (`1920x1080` Native `1.00`) | Baseline FPS / 1% Low | Optimized FPS / 1% Low | Speedup | Notes |
| :--- | ---: | ---: | ---: | :--- |
| **VRS `1x2` (`800 draws, 600 ALU`)** | `22.417` / `22.01` (`1x1`) | **`41.775` / `41.46`** | **`+86.4%`** (`1.86x`) | Native 1080p edge resolution via `RSSetShadingRate` |
| **VRS `2x2` (`800 draws, 600 ALU`)** | `22.417` / `22.01` (`1x1`) | **`75.528` / `74.458`** | **`+236.9%`** (`3.37x`) | `13.24 ms` avg frame time at native 1080p |
| **`ExecuteIndirect` (`4000 draws, 16 ALU`)** | `485.13` / `418.568` (CPU loop) | **`617.668` / `567.988`** | **`+27.3%` avg / `+35.7%` 1% low** | Single `ExecuteIndirect` call vs 4,000 CPU draw calls |

---

## 9. Phase II: Open-World 3D Optimization Matrix (MSI Bravo 15 — RX 6500M)

**Fixed Workload (`benchmarks/results/phase2_factorial_summary.json`):** `1920x1080` output, `8,192` procedural city/traffic/crowd instances, `3600 MB` working set (`>3444.03 MB` OS local budget), `camera_speed=2.0`, `alu=700`, `compute_iters=512`, `64` BC7 texture slices, `90` measured frames (+`20` warmup).

| Configuration | Scale | Rendered FPS | 1% Low FPS | Displayed FPS (DXGI `PresentCount`) | Avg Frame (ms) | CPU Rec (ms) | Peak Local VRAM (MB) | Non-Local (MB) |Delta vs `p2_A` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| `p2_A_baseline_native` (Naive CPU draws + VRAM) | `1.00` | `10.60` | `9.72` | — | `94.37` | `0.709` | `3714.35` (Over!) | `82.91` | Baseline |
| `p2_B_gpu_cull_only` (`ExecuteIndirect` `8192->3983`) | `1.00` | `10.71` | `9.83` | — | `93.41` | `0.137` | `3714.35` | `82.91` | `+1.02%` |
| `p2_C_residency_gdeflate_alias` (LRU + GDeflate + Alias) | `1.00` | `10.63` | `9.69` | — | `94.09` | `0.837` | **`2586.59`** | `86.51` | `+0.29%` |
| `p2_D_vrs_adaptive_sri_only` (`8x8` RDNA 2 SRI) | `1.00` | **`34.79`** | `32.48` | — | `28.75` | `0.667` | `3714.35` | `82.91` | **`+228.29%`** |
| `p2_E_gpu_cull_plus_async` (Cull + Async Queue) | `1.00` | `10.75` | `9.88` | — | `93.05` | `0.226` | `3714.41` | `83.98` | `+1.30%` |
| `p2_F1_stack_gdeflate_gpu` (Full Stack, Headless) | `0.67` | **`61.10`** | `57.32` | — | `16.37` | `0.197` | `2741.60` | `90.78` | **`+475.70%`** |
| `p2_F2_stack_gdeflate_cpu` (Full Stack, CPU Decomp) | `0.67` | `61.04` | `56.63` | — | `16.38` | `0.220` | `2717.35` | `87.68` | `+475.10%` |
| `p2_F3_stack_dxr_shadows` (Full + DXR 1.1 `RayQuery`) | `0.67` | **`58.19`** | `55.41` | — | `17.18` | `0.418` | `2741.86` | `98.78` | `+448.27%` |
| `p2_G_win_opt_no_fg` (Windowed FSR 3.1.6, No FG) | `0.67` | **`61.40`** | `58.25` | `60.57` | `16.29` | `0.240` | `2761.85` | `138.09` | — |
| `p2_H_win_opt_with_fg` (Windowed FSR 3.1.6 + FG 3.1.6) | `0.67` | **`50.14`** | `47.11` | **`96.39`** | `19.94` | `0.224` | `2997.27` | `154.57` | — |
| `p2_I_win_dxr_with_fg` (Windowed DXR 1.1 + FSR3 + FG) | `0.67` | **`42.64`** | `13.30` | **`82.24`** | `23.45` | `0.428` | `2997.28` | `162.57` | — |

- **Heavy Cliff (`alu=1600`, `p2_heavy_*.json`):** Naive native `1080p` dropped to **`4.57 FPS`** (`218.62 ms`); Predictive DRS (`0.50`) + FSR `3.1.6` + FG held **`32.11` rendered / `61.76` displayed FPS** without Z-prepass (`1517 MHz`), and **`36.47` rendered / `71.25` displayed FPS** (`1% low = 33.41 FPS`, `1982 MHz`) with Z-prepass + DXR `RayQuery` shadows eliminating overdraw.
- **3,000-Frame Open-World Soak (`phase2_soak_report.json`):** `62.557 s`, **`48.101` rendered / `95.96` DXGI displayed FPS**, `1% low = 28.801 FPS`, `2997.270 MB` VRAM (`0.0 MB` Q1–Q4 drift), `-1.782 ms` frame-time drift, ADL `63.07 °C` avg edge (`88 °C` peak hotspot), `2228.40 MHz` GFX, `1985.89 MHz` MEM, `45.47 W`.
- **RGA `2.15` (`gfx1034`) Shader ISA Verification:** `0` SGPR spills and `0` VGPR spills across all 5 Phase II SM 6.5 stages (`open_world_cull.cs`, `open_world_vrs_sri.cs`, `open_world_dxr.cs`, `open_world_scene.vs`, `open_world_scene.ps`). See `docs/PHASE2_REPORT.md` for full analysis and Series S sustainability verdict.
