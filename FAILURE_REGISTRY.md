# FAILURE REGISTRY

| ID | Date | Component | Symptom | Root Cause | Resolution & Prevention |
| :--- | :--- | :--- | :--- | :--- | :--- |
| FAIL-001 | 2026-12-14 | Build (`cmd /c`) | `No CMAKE_CXX_COMPILER could be found` when invoking `vcvars64.bat` inside multiline PowerShell here-string | Multiline `cmd /c` string dropped environment state across commands | Created `scripts/build.ps1` generating an explicit temporary `.bat` that invokes `vcvars64.bat`, adds Ninja to `PATH`, configures, and builds cleanly. |
| FAIL-002 | 2026-12-14 | Unit Tests (`tests/test_core.cpp`) | MSVC Release `warning C4189: 'lowered': local variable is initialized but not referenced` | Standard `assert(...)` compiles to a no-op under Release (`NDEBUG`), skipping test checks in Release builds | Replaced `assert` with `XB_CHECK(...)` macro active in both Debug and Release builds. |
