# EXPERIMENTS LOG

## EXP-001: `ID3D12PipelineLibrary` PSO Disk Cache
- **Hypothesis:** Serializing D3D12 graphics PSOs eliminates driver/DXIL JIT overhead across launches.
- **Result (RX 6500M):** Initial cold PSO creation `35.10 ms` -> warm cache hit `0.41 ms`.
- **Verdict:** **RETAINED.**

## EXP-002: Adaptive DRS (`target=30 FPS`, `800 draws, 600 ALU`)
- **Hypothesis:** EMA-smoothed DRS + CAS sharpening recovers `>= 30 FPS` from a `~23 FPS` 1080p baseline.
- **Result:** Native `22.958 FPS` -> Adaptive DRS (`0.85` scale) **`30.983 FPS`** (`+34.96%`), `1% low 27.933 FPS` (`+22.96%`).
- **Verdict:** **RETAINED.**

## EXP-003: 4 GB VRAM Residency Pressure Guard (`+3000 MB`)
- **Result:** Peak VRAM `3042.273 MB / 3444.031 MB`; `VramBudgetController` flagged `OverBudget` and clamped scale to `0.50`.
- **Verdict:** **RETAINED.**

## EXP-004: DirectStorage `1.4.0` Staging Budget Tuning (`12 MB` Staging, `4 MB` Chunks)
- **Hypothesis:** Clamping `SetStagingBufferSize(12 MB)` preserves 4 GB VRAM while sustaining >2 GB/s NVMe-to-VRAM streaming.
- **Result:** Initial `32 MB` chunks failed with `0x89240008` (`E_DSTORAGE_REQUEST_TOO_LARGE`); clamping to `4 MB` chunks succeeded with **`64 MB` in `28.78 ms` (`2.17 GB/s`)**.
- **Verdict:** **RETAINED.**

## EXP-005: Async Compute Queue Overlap (`600 draws, 128 ALU, 4096 cs`)
- **Result:** Dedicated `D3D12_COMMAND_LIST_TYPE_COMPUTE` queue improved 1% low from `72.15 FPS` to **`76.01 FPS` (`+5.35%`)** and trimmed max frame time `13.86 ms -> 13.16 ms`.
- **Verdict:** **RETAINED.**

## EXP-006: FSR `3.1.6` vs FSR `4.1.2` INT8 Upscaling on RX 6500M (`1286x724 -> 1080p`)
- **Result:** FSR `3.1.6` ran at **`144.65 FPS` (`6.91 ms`)**, whereas FSR `4.1.2` INT8 ML ran at `111.57 FPS` (`8.96 ms`, `+2.05 ms` compute cost, `-47.75 MB` VRAM).
- **Verdict:** Default to **FSR `3.1.6`** for frame-time-constrained RX 6500M profiles; expose FSR `4.1.2` as quality opt-in when frame-time headroom exists.

## EXP-007: FSR `3.1.6` Analytical Frame Generation + PresentMon ETW Verification
- **Result (`800 draws, 550 ALU, 0.67 scale`):** FG OFF rendered `46.484 FPS` (`46.68 FPS` ETW displayed, `218.465 MB` VRAM); FG ON rendered `40.909 FPS` (`-5.58 FPS` FG compute tax, `453.387 MB` VRAM) while delivering **`81.64 FPS` ETW displayed** (`277/278` displayed frames).
- **Verdict:** **RETAINED** with mandatory VRAM headroom check (`>= 260 MB` free before enabling FG on 4 GB Navi 24).

## EXP-008: L11 Autonomous Multi-Knob Sweep (`800 draws, 650 ALU`)
- **Result:** Autotuner evaluated 5 configurations against `20.703 FPS` 1080p baseline, automatically rejected `fsr4_77pct` (`29.252 < 30.0` rendered FPS), and selected `fsr3_67pct_fg`: **`35.942 FPS` rendered** (`34.730 FPS` 1% low), **`71.60 FPS` ETW displayed**, `453.387 MB` VRAM.
- **Verdict:** **RETAINED** and exported to `profiles/rx6500m_tuned.json`.

## EXP-009: L12 1500-Frame Soak & VRAM Leak Check
- **Result:** `1500` frames at `44.433 FPS` avg / `42.975 FPS` 1% low (`FSR 3.1.6` + `DRS` + `DirectStorage 32 MB`) exhibited **`0.0 MB` VRAM drift** and `0.307 ms` frame-time drift.
- **Verdict:** **PASSED.**

## EXP-010: RDNA 2 Tier 2 Variable Rate Shading (`--vrs 1x2|2x2` at Native `1080p`)
- **Hypothesis:** `ID3D12GraphicsCommandList5::RSSetShadingRate` cuts pixel ALU load on `800 draws, 600 ALU` while keeping native `1920x1080` render target edges.
- **Result (RX 6500M):** `VRS 1x1` = `22.42 FPS` (`44.61 ms`) -> **`VRS 1x2` = `41.77 FPS`** (`+86.3%`) -> **`VRS 2x2` = `75.53 FPS`** (`+236.9%`).
- **Verdict:** **RETAINED** (VRS reset to `1x1` before upscale/UI pass).

## EXP-011: GPU-Driven `ExecuteIndirect` Draw-Call Batching (`4000 draws, 16 ALU`)
- **Result (RX 6500M):** Replaced 4,000-iteration CPU `DrawInstanced` loop (`485.13 FPS` avg / `418.57 FPS` 1% low) with single `ExecuteIndirect` (`617.67 FPS` avg / `567.99 FPS` 1% low — **`+27.3%` avg / `+35.7%` 1% low**).
- **Verdict:** **RETAINED.**

## EXP-012: Phase II Open-World WDDM Residency & DirectStorage Stall Elimination (`2026-12-15`)
- **Hypothesis:** Synchronous `ID3D12Device::MakeResident` + blocking `dstorage.wait_fence` on every frame causes `38–159 ms` CPU frame spikes (`1% low < 15 FPS`), which can be eliminated by `ID3D12Device3::EnqueueMakeResident` (8-frame hysteresis) + non-blocking DirectStorage ring backpressure.
- **Verification:**
  1. Async `EnqueueMakeResident`: Raised `alu=700` optimized stack from `40.94 -> 49.24 FPS` avg and **`6.27 -> 26.24 FPS`** 1% low (`max 159.61 -> 38.11 ms`).
  2. Non-blocking DirectStorage ring polling: Eliminated periodic 5-frame stalls on DXR `p2_F3_stack_dxr_shadows`, jumping from `43.89 -> 58.19 FPS` avg and **`6.05 -> 55.41 FPS`** 1% low.
- **Verdict:** **RETAINED.**

## EXP-013: Phase II Controlled Factorial A/B & Heavy Shader Overdraw Cliff (`2026-12-15`)
- **Hypothesis:** Isolated RDNA 2 gains cannot be linearly added; GPU frustum culling helps CPU overhead without speeding up pixel-ALU-bound scenes unless paired with Adaptive VRS / DRS, and Early Z-prepass offsets DXR `RayQuery` cost when shader ALU is extreme.
- **Verification (`phase2_factorial_summary.json` & `p2_heavy_*.json`):**
  - GPU Cull alone (`10.71 FPS`, CPU `0.137 ms`), Adaptive VRS SRI alone (`34.79 FPS`), Combined stack (`61.10 FPS` headless / `50.14` rendered & `96.39` displayed with FG).
  - At `alu=1600`, adding Z-Prepass + DXR 1.1 outran no-Z-prepass forward rendering (`36.47` vs `32.11 FPS` rendered; `71.25` vs `61.76` displayed).
- **Verdict:** **RETAINED (`docs/PHASE2_REPORT.md`).**
