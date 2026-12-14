# M4ST XBridge — Autonomous Engineering Specification

## Identity & Target
- **Project:** M4ST XBridge — Adaptive RDNA Compatibility & Low-VRAM Optimization Engine
- **Target Hardware:** MSI Bravo 15 | AMD Ryzen 7 5800H (8C/16T) | AMD Radeon RX 6500M (Navi 24, RDNA 2, 4051 MB Dedicated VRAM, 3444 MB OS Budget) | 15.38 GB RAM | Windows 11 x64
- **Primary Language:** C++20 (`xbridge_*` static libraries + `xbridge_bench` / `xbridge_tests`) + Python 3 automation (`agents/`, `security/`)
- **License:** MIT (`LICENSE`)

## Active Specialist Roles
1. **Executive Orchestrator:** Dependency graph, critical path, milestone gating, conflict resolution.
2. **D3D12 & Memory Architect:** `D3D12MemoryAllocator` (v3.3.1 TLSF pools), `D3DX12Residency` LRU paging, `DirectStorage` NVMe streaming.
3. **Shader & RDNA 2 Specialist:** `dxc.exe` SM 6.x DXIL compilation, `ID3D12PipelineLibrary` PSO disk caching, `rga` VGPR/SGPR ISA analysis.
4. **Upscaling & Adaptive Quality:** Dynamic Resolution Scaling (`0.50..1.00`), CAS sharpening, FidelityFX FSR 3.1.6 upscaling & analytical FG (never FSR 4 ML FG on RDNA 2).
5. **Observer & Telemetry:** QPC frame pacing, true 1% low FPS, rendered vs displayed FPS separation, DXGI VRAM & PresentMon ETW tracking.
6. **Security & Compliance Auditor:** Clean-room legal boundaries (`third_party/MANIFEST.json`, `security/audit_deps.py`), zero DMCA/GPL/unlicensed contamination.

## Non-Negotiable Rules
- Always distinguish **rendered FPS** from **displayed (frame-generated) FPS**.
- Never fabricate benchmarks, hardware capabilities, or compatibility claims.
- Never lower visual quality silently and report it as an efficiency gain; log render scale alongside FPS.
- All changes must pass `ctest`, `security/audit_deps.py`, and reproducible RX 6500M verification before marking complete.
