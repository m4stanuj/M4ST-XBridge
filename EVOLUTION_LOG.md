# EVOLUTION LOG

## 2026-12-14 — Session 1 Bootstrap & Empirical Grounding
1. **Parallel Audit Optimization:** Dispatched 3 concurrent subagents (`Xbox Compat & Shader`, `D3D12 Memory & Streaming`, `AMD RDNA2 & Profiling`) while installing `CMake 4.4.4` + `Ninja 1.13.2` and scaffolding `M4ST-XBridge`. Eliminated ~5 minutes of serial research latency and prevented cloning 2 DMCA-blocked repos (`XCL`, `californiaAlmonds/OpenScarlett`).
2. **Release-Build Test Verification Catch:** Caught `NDEBUG` stripping `assert()` in Release mode via `/W4` warning `C4189` and replaced with `XB_CHECK` so CTest executes real assertions in Release.
3. **PSO Disk Cache Verification:** Added `ID3D12PipelineLibrary` serialization, reducing PSO creation time from `35.10 ms` (cold) to `0.41 ms` (warm cache hit).
4. **D3D12MemoryAllocator Upgrade:** Replaced raw `CreateCommittedResource` calls with `D3D12MA::Allocator` (`v3.3.1`) TLSF sub-allocation.
