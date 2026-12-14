# ARCHITECTURE & ENGINEERING DECISIONS LOG

## ADR-001: Native Windows 11 D3D12 Core Over vkd3d-proton
- **Date:** 2026-12-14
- **Decision:** Build M4ST-XBridge natively on Windows 11 DirectX 12 (`d3d12.h`, `dxgi1_6.h`) and **reject** `vkd3d-proton` for the core runtime.
- **Rationale:** `vkd3d-proton` is LGPL-2.1-or-later and targets Linux/Wine/RADV; native Windows builds are explicitly untested by upstream and add unnecessary DXIL->SPIR-V translation overhead on RX 6500M.

## ADR-002: Clean-Room MIT Licensing & Strict Rejection of Tainted/Copyleft Repos
- **Date:** 2026-12-14
- **Decision:** Keep M4ST-XBridge MIT-licensed. Permanently reject `xcl-dev/xcl` and `californiaAlmonds/OpenScarlett` (DMCA 451 / tainted provenance) and `Freminet/ScarlettX` (unlicensed). Restrict `OpenEra`, `XValkyrie`, `OpenCommunityEdition/OpenScarlett`, and `OptiScaler` to reference-only due to GPL/AGPL copyleft.
- **Rationale:** Preserves legal cleanliness, reproducibility, and permissive downstream integration.

## ADR-003: Discrete GPU Selection (`DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE`)
- **Date:** 2026-12-14
- **Decision:** Explicitly prefer discrete GPUs (`DedicatedVideoMemory >= 1024 MB`) over integrated graphics in `runtime::select_best_adapter`.
- **Rationale:** On MSI Bravo 15, the Ryzen 7 5800H Cezanne iGPU has only 496 MB dedicated VRAM; selecting `AMD Radeon RX 6500M` (`4051 MB`) ensures all benchmarks and allocations hit Navi 24 hardware.

## ADR-004: FidelityFX FSR 3.1.6 (Upscaling + FG) Over FSR 4 ML FG for RX 6500M
- **Date:** 2026-12-14
- **Decision:** Target FidelityFX SDK `v2.4.0` FSR 3.1.6 analytical upscaling & frame generation for RX 6500M (with optional experimental FSR 4.1.2 INT8 upscaling comparison), and do not target FSR 4.0.2 ML Frame Generation.
- **Rationale:** FidelityFX SDK `v2.4.0` documentation restricts FSR 4 ML Frame Generation (`4.0.2`) to RX 9000 Series (RDNA 4)+. On 4 GB RX 6500M, FSR 3.1.6 FG (~230–255 MB 1080p combined VRAM overhead) must be paired with strict VRAM budgeting and PresentMon rendered-vs-displayed tracking.

## ADR-005: Skip `GameTechDev/SamplerFeedbackStreaming` Verbatim Integration
- **Date:** 2026-12-14
- **Decision:** Use `D3D12MemoryAllocator` + `D3DX12Residency` + `DirectStorage` for streaming instead of adopting `SamplerFeedbackStreaming`.
- **Rationale:** Upstream repo is archived/discontinued, requires custom `.XET` container conversion, and documents `UpdateTileMappings` heap-fragmentation stalls on non-Intel GPUs.
