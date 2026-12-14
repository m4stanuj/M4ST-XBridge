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
| **FSR `3.1.6` (Analytical)** | **144.65** | **139.18** | **6.91** | 189.21 | 89.54 |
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
| **VRAM Pressure Guard (`+3000 MB` D3D12MA)** | `1920x1080` -> `0.50` | 132.101 | — | — | **3042.273 / 3444.031** |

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
  - `[0] AMD Radeon RX 6500M` (`AMD_RDNA2_LowVRAM_4GB`): **`102.54 FPS`** (`9.75 ms` avg, `96.13 FPS` 1% low, `34.27 MB` VRAM) — **`3.04x` faster** than APU iGPU.
  - `[1] AMD Radeon(TM) Graphics` (`AMD_APU_SharedVRAM`, Cezanne): **`33.74 FPS`** (`29.64 ms` avg, `32.17 FPS` 1% low, `53.32 MB` / `7698.01 MB` shared budget).

## 7. RDNA 2 Variable Rate Shading (VRS Tier 2) & `ExecuteIndirect` Batching (`2026-12-14`)

| Optimization Experiment (`1920x1080` Native `1.00`) | Baseline FPS / 1% Low | Optimized FPS / 1% Low | Speedup | Notes |
| :--- | ---: | ---: | ---: | :--- |
| **VRS `1x2` (`800 draws, 600 ALU`)** | `22.42` / `22.01` (`1x1`) | **`41.77` / `41.46`** | **`+86.3%`** (`1.86x`) | Native 1080p edge resolution via `RSSetShadingRate` |
| **VRS `2x2` (`800 draws, 600 ALU`)** | `22.42` / `22.01` (`1x1`) | **`75.53` / `74.46`** | **`+236.9%`** (`3.37x`) | `13.24 ms` avg frame time at native 1080p |
| **`ExecuteIndirect` (`4000 draws, 16 ALU`)** | `485.13` / `418.57` (CPU loop) | **`617.67` / `567.99`** | **`+27.3%` avg / `+35.7%` 1% low** | Single `ExecuteIndirect` call vs 4,000 CPU draw calls |
