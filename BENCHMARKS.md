# BENCHMARKS — AMD Radeon RX 6500M (MSI Bravo 15)

**Hardware Verified (`xbridge_bench.exe --probe`):**
- **CPU:** AMD Ryzen 7 5800H with Radeon Graphics (8C/16T)
- **Primary dGPU:** AMD Radeon RX 6500M (`Vendor=0x1002`, `Device=0x743f`, `4051 MB` Dedicated VRAM, `3444.03 MB` OS Local Budget, `SM 6.7`, Wave Ops `32-64`, `DXR Tier 1.1`, `Mesh Tier 1.0`, `Sampler Feedback Tier 1.0`, `VRS Tier 2`, `Allow Tearing = yes`)
- **System RAM:** `15.38 GB`

> All measurements below record **Rendered FPS** separately from **Displayed (Frame-Generated) FPS**. Frame Generation is **OFF** (`frame_generation_active: false`) in all baseline runs below.

## 1. D3D12MA v3.3.1-Backed Reproducible Runs (`2026-12-14`)

| Scenario | Resolution / Scale | Avg Rendered FPS | 1% Low FPS | Avg Frame (ms) | p99 Frame (ms) | Peak Local VRAM (MB) | Peak RAM (MB) | Displayed FPS (FG Off) |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **Moderate Stress (`800 draws, 128 ALU`, Cold PSO)** | `1920x1080` (`1.00`) | 102.48 | 100.17 | 9.76 | 9.97 | 34.27 | 44.34 | 102.48 |
| **Moderate Stress (`800 draws, 128 ALU`, Warm PSO)** | `1920x1080` (`1.00`) | 101.76 | 97.45 | 9.83 | 10.20 | 34.27 | 44.25 | 101.76 |
| **Heavy Stress Baseline (`800 draws, 600 ALU`)** | `1920x1080` (`1.00`) | 22.958 | 22.718 | 43.558 | 43.869 | 34.273 | 44.211 | 22.958 |
| **Heavy Stress + Adaptive DRS (`target=30 FPS`)** | `1920x1080` -> `0.85` | **30.983** | **27.933** | **32.276** | **32.749** | 34.273 | 44.207 | 30.983 |
| **VRAM Pressure Test (`+3000 MB` D3D12MA DEFAULT)** | `1920x1080` -> `0.50` | 132.101 | — | — | — | **3042.273** | — | 132.101 |

## 2. Pre-D3D12MA Comparison Notes (Earlier Baseline Runs)
- **Windowed `IDXGISwapChain4` Smoke (`1280x720`, `400 draws, 64 ALU`, `ALLOW_TEARING`):** `452.32 FPS` avg, `358.35 FPS` 1% low, `2.21 ms` avg frame time, `21.27 MB` VRAM.
- **Cold PSO vs Warm `ID3D12PipelineLibrary` Disk Cache (First Cold Run):** `35.10 ms` cold PSO creation -> `0.41 ms` warm cache hit (~85x speedup).
- **Fixed `67%` Render Scale (`1286x724 -> 1080p CAS`, `800 draws, 128 ALU`):** `208.48 FPS` avg vs `102.98 FPS` native (`2.02x` throughput).
