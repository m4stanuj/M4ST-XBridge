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
