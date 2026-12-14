# EVOLUTION LOG

## 2026-12-14 — Session 1 Bootstrap & Empirical Grounding
1. **Parallel Audit Optimization:** Dispatched 3 concurrent subagents (`Xbox Compat & Shader`, `D3D12 Memory & Streaming`, `AMD RDNA2 & Profiling`) while installing `CMake 4.4.4` + `Ninja 1.13.2` and scaffolding `M4ST-XBridge`. Eliminated ~5 minutes of serial research latency and prevented cloning 2 DMCA-blocked repos (`XCL`, `californiaAlmonds/OpenScarlett`).
2. **Release-Build Test Verification Catch:** Caught `NDEBUG` stripping `assert()` in Release mode via `/W4` warning `C4189` and replaced with `XB_CHECK` so CTest executes real assertions in Release.
3. **PSO Disk Cache Verification:** Added `ID3D12PipelineLibrary` serialization, reducing PSO creation time from `35.10 ms` (cold) to `0.41 ms` (warm cache hit).
4. **D3D12MemoryAllocator Upgrade:** Replaced raw `CreateCommittedResource` calls with `D3D12MA::Allocator` (`v3.3.1`) TLSF sub-allocation.
5. **DirectStorage Chunk Sizing Catch:** Diagnosed `0x89240008` (`E_DSTORAGE_REQUEST_TOO_LARGE`) from `32 MB` chunks exceeding our `12 MB` RX 6500M staging cap; bounded chunks to `min(4 MB, staging_mb/2)` and achieved `2.17 GB/s`.
6. **Sparse Checkout for Large LFS SDKs:** Replaced stalled GitHub archive download of `FidelityFX-SDK v2.4.0` with `git clone --depth 1 --filter=blob:none --sparse` (stripping `post-checkout` LFS hook), pulling `Kits/FidelityFX/` cleanly in 32 seconds.
7. **PresentMon v2.6.1 Empirical Grounding:** Integrated `PresentMon 2.6.1 --v2_metrics` ETW capture and verified both the `-5.58 FPS` FG compute cost (`46.48 -> 40.91` rendered) and `+234.9 MB` VRAM cost (`218.5 -> 453.4 MB`) alongside `81.64 FPS` ETW displayed output.
8. **RGA `2.15` `gfx1034` Shader Register Verification:** Downloaded portable RGA 2.15 and verified `0` SGPR/VGPR spills (`11` VGPRs compute, `28` VGPRs pixel) on Navi 24 (`gfx1034`).
9. **Closed-Loop L11 Autotuning & L12 Soak:** Implemented multi-objective autotuner (`agents/autotuner.py`) that rejected sub-30-FPS `fsr4_77pct` and selected `fsr3_67pct_fg` (`35.942` rendered / `71.60` displayed FPS), followed by a 1500-frame zero-leak soak (`0.0 MB` VRAM drift).
10. **L15 Universal RDNA Auto-Profiling & Hardware Xbox PSO Proof:** Verified `sk_pso_translate` output compiles cleanly via `ID3D12Device2::CreatePipelineState` on RX 6500M (`160 B -> 136 B`) and validated universal RDNA classification across RX 6500M (`102.54 FPS`) and Cezanne APU (`33.74 FPS`).
