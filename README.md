# M4ST XBridge

**Adaptive RDNA 2 Compatibility & Low-VRAM Optimization Engine**  
Primary development target: **MSI Bravo 15** (AMD Ryzen 7 5800H, AMD Radeon RX 6500M 4 GB VRAM, 16 GB RAM, Windows 11 x64).

## Quick Start

```powershell
# Build Release (MSVC + Ninja + DXC SM 6.0)
.\scripts\build.ps1 -Config Release

# Run C++ unit tests
ctest --test-dir build\release --output-on-failure

# Run supply-chain & license audit
python .\security\audit_deps.py

# Probe RX 6500M hardware & D3D12 feature tiers
.\build\release\xbridge_bench.exe --probe

# Run the quickstart demo (task graph summary, security audit, and --probe if built)
python .\demos\quickstart_demo.py

# Run baseline vs Adaptive DRS + 3 GB VRAM pressure experiment (module invocation)
python -m agents.benchmark_runner
```

## Drop-In 4 GB VRAM Guard (`include/xbridge_vram_guard.hpp`)
Any external D3D12 engine or Xbox Series (`d3d12_xs`) compatibility layer (such as `scarlett-layer` Apache-2.0) can include the zero-dependency MIT header `include/xbridge_vram_guard.hpp` to get automatic RDNA2 4 GB profiling (`FSR_3_1_6`, `12 MB` DirectStorage staging) and per-60-frame `DXGI_QUERY_VIDEO_MEMORY_INFO` pressure detection.

**Verified Hybrid HardwareLab Run (2026-12-30 on RX 6500M):**
- `scarlett-layer` (`d3d12_xs.dll` + `xbridge_vram_guard.hpp` + 10 `gfx1034` lifter opcodes): **`78/78` CTests passed (100%)**
- Real RX 6500M `gfx1034` shader sweep: **`PS` (`106` insts) & `VS` (`126` insts) `100%` strict-lift & DXBC-compiled**
- `M4ST-XBridge` OpenWorld `3.6 GB` working-set stress: **`91.94 FPS` avg / `85.50 FPS` 1% low**, Peak VRAM **`2741.54 / 3444.03 MB`**

## Architecture & Living Docs
- [ARCHITECTURE.md](ARCHITECTURE.md) — Subsystem dependency graph & per-frame data flow
- [ROADMAP.md](ROADMAP.md) — L0–L15 milestones
- [CAPABILITY_REGISTRY.md](CAPABILITY_REGISTRY.md) — Verified local toolchain, hardware & subsystem status
- [RESEARCH_INDEX.md](RESEARCH_INDEX.md) — Upstream repository & license audits
- [BENCHMARKS.md](BENCHMARKS.md) — Empirical RX 6500M measurements (rendered vs displayed FPS separated)
- [EXPERIMENTS.md](EXPERIMENTS.md) — Hypothesis/experiment log
- [SECURITY.md](SECURITY.md) — Clean-room legal & supply-chain rules
- [DECISIONS.md](DECISIONS.md) — Architecture Decision Records
- [FAILURE_REGISTRY.md](FAILURE_REGISTRY.md) — Recorded failures & fixes
- [EVOLUTION_LOG.md](EVOLUTION_LOG.md) — Harness & workflow improvements
- [PROGRESS.md](PROGRESS.md) — Current milestone progress
