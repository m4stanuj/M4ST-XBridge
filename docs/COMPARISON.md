# L13 Head-to-Head Runtime & Optimization Comparison (AMD Radeon RX 6500M)

**Workload:** `1920x1080` output, `800 draws/frame`, `650 ALU iterations` (`2026-12-14`, `agents/autotuner.py`).  
**Constraint:** Windows OS local VRAM budget on RX 6500M = `3444.03 MB` (`85%` safe limit = `2927.43 MB`).

| Configuration | Internal Scale | App Rendered FPS | 1% Low FPS | Measured Displayed FPS | Peak Local VRAM (MB) | Verdict |
| :--- | :---: | ---: | ---: | ---: | ---: | :--- |
| **Native 1080p Baseline (CAS)** | `1.00` | `20.703` | `20.404` | `20.703` *(no FG)* | `34.27` | Below 30 FPS floor |
| **CAS Quality (`0.77`)** | `0.77` | `33.971` | `28.930` | `33.971` *(no FG)* | `34.27` | Spatial sharpen only; passes 30 FPS |
| **FSR `3.1.6` Quality (`0.77`)** | `0.77` | `30.154` | `28.451` | `30.154` *(no FG)* | `253.22` | Temporal AA upscaling; passes 30 FPS |
| **FSR `4.1.2` INT8 Quality (`0.77`)** | `0.77` | `29.252` | `28.666` | `29.252` *(no FG)* | `205.46` | **Rejected** (`29.3 < 30.0` rendered FPS) |
| **FSR `3.1.6` Performance-Quality (`0.67`)** | `0.67` | `38.769` | `35.386` | `38.769` *(no FG)* | `189.22` | High margin above 30 FPS |
| **FSR `3.1.6` + FG `3.1.6` (`0.67`)** | `0.67` | **`35.942`** | **`34.730`** | **`71.60`** *(PresentMon ETW)* | `453.39` | **Selected (`score 1519.66`)** — hits `>=30` rendered & `>=60` displayed |

## Key Engineering Takeaways for RX 6500M (Navi 24)
1. **FSR `3.1.6` vs FSR `4.1.2` INT8:** On RDNA 2 without FP8 WMMA, FSR `4.1.2` INT8 adds `+2.05 ms` compute cost per frame at `0.67` scale (`8.96 ms` vs `6.91 ms`), pushing borderline `0.77` workloads below `30 FPS`. `autotuner.py` automatically rejects it and selects FSR `3.1.6`.
2. **FSR `3.1.6` Analytical FG Cost:** Enabling FG reduces rendered FPS by ~`2.8–5.6 FPS` (`38.77 -> 35.94 FPS` at `650 ALU`; `46.48 -> 40.91 FPS` at `550 ALU`) and adds `+234.9–264.2 MB` VRAM, so it is gated on having `>= 33 FPS` pre-FG rendered headroom and `>= 260 MB` VRAM headroom.
3. **Shader Register Pressure (`gfx1034` via RGA 2.15):** Custom compute (`async_compute.hlsl`) uses `8 SGPRs` / `11 VGPRs` with `0 spills`, enabling `+5.35%` 1% low improvement via dedicated `COMPUTE` queue overlap.
4. **Discrete dGPU vs Integrated APU (`1080p`, `600 draws, 128 ALU`):** `AMD Radeon RX 6500M` delivered **`102.54 FPS`** (`9.75 ms` avg) vs `AMD Radeon(TM) Graphics` Cezanne iGPU at **`33.74 FPS`** (`29.64 ms` avg) — a **`3.04x`** throughput advantage validating strict discrete adapter selection.
