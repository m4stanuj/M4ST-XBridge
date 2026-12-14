# SECURITY & COMPLIANCE POLICY

## 1. Legal & Provenance Boundaries
M4ST XBridge is developed under the **MIT License** using strictly **clean-room, legally accessible public APIs, official SDKs, and authorized test workloads**.

Hard prohibitions:
1. **No DMCA-blocked, leaked, or tainted repositories:** `xcl-dev/xcl` and `californiaAlmonds/OpenScarlett` are permanently rejected (`HTTP 451` DMCA takedown + leaked retail asset/code provenance).
2. **No unlicensed third-party code:** `Freminet/ScarlettX` has no `LICENSE` file and is permanently rejected.
3. **No copyleft contamination in MIT core:** `GPL-3.0` (`OpenEra`, `XValkyrie`, `OptiScaler`), `AGPL-3.0` (`OpenCommunityEdition/OpenScarlett`), and `LGPL-2.1` (`vkd3d-proton`) are **not** linked or copied into M4ST-XBridge core targets.
4. **No leaked proprietary SDKs, retail crypto keys, or DRM bypass:** Only public Microsoft Windows SDK / DirectX / FidelityFX / PresentMon / Xbox-GDK-Samples public interfaces are used.
5. **No unsafe hardware/OS tampering:** Never modify GPU firmware, VBIOS, power limits, or disable Windows Defender / anti-cheat / OS security protections.
6. **No unverified binary execution:** Prebuilt binaries are never executed without provenance and hash verification.

## 2. Supply-Chain Controls
- All adopted upstream dependencies are pinned in `third_party/MANIFEST.json` by exact release tag and commit SHA.
- Dependency auditing script: `security/audit_deps.py` validates `MANIFEST.json` against policy (no unpinned deps, no rejected/copyleft packages in `ADOPTED` state).
- Compiler hardening: MSVC `/W4 /permissive-` + `WIN32_LEAN_AND_MEAN NOMINMAX`.
