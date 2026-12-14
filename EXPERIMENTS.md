# EXPERIMENTS LOG

## EXP-001: `ID3D12PipelineLibrary` PSO Disk Cache
- **Hypothesis:** Serializing compiled D3D12 graphics PSOs via `ID3D12PipelineLibrary` eliminates driver/DXIL JIT overhead on subsequent launches.
- **Result (RX 6500M):** First cold PSO creation took `35.10 ms`; warm cache load took `0.41 ms` (`cache_hit=yes`). (Note: after OS shader cache warmed, cold process creation dropped to `0.58 ms` vs `0.48 ms` warm).
- **Verdict:** **RETAINED.**

## EXP-002: Adaptive Dynamic Resolution Scaling (DRS) on Heavy ALU Workload (`800 draws, 600 ALU`)
- **Hypothesis:** EMA-smoothed DRS (`target=33.33 ms`, `scale_step=0.05`, `min=0.50`) + CAS sharpening pass will recover >= 30 rendered FPS from a ~23 FPS native 1080p baseline without excessive scale oscillation.
- **Result (RX 6500M, D3D12MA-backed):**
  - Native `1080p` (`1.00`): `22.958 FPS` avg (`43.558 ms`), `22.718 FPS` 1% low.
  - Adaptive DRS (converged to `0.85`): `30.983 FPS` avg (`32.276 ms`, `+34.96%`), `27.933 FPS` 1% low (`+22.96%`), `p99=32.749 ms`.
- **Visual Tradeoff Note:** Render resolution scaled from `1920x1080` to `1632x918` (`0.85`) with CAS sharpening; logged explicitly rather than claiming an ISO-resolution speedup.
- **Verdict:** **RETAINED** as adaptive quality fallback.

## EXP-003: 4 GB VRAM Residency Pressure Guard (`--vram-alloc-mb 3000`)
- **Hypothesis:** When local VRAM allocation exceeds `85%` of Windows' `3444.03 MB` local budget (`~2927.4 MB`), `VramBudgetController` transitions to `OverBudget` and forces `AdaptiveQualityController` to step down aggressively toward `0.50`.
- **Result (RX 6500M, D3D12MA-backed):** Peak local VRAM reached `3042.273 MB / 3444.031 MB`; controller deterministically stepped scale down to `0.50`.
- **Verdict:** **RETAINED.** Next step: integrate `D3DX12Residency` LRU paging so non-critical mip/buffer heaps evict gracefully instead of relying solely on DRS.
