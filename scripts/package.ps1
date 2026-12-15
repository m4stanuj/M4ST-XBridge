param(
    [string]$OutDir = ""
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
$BuildDir = Join-Path $Root "build\release"
if (-not $OutDir) {
    $OutDir = Join-Path $Root "dist\M4ST-XBridge-win64-rx6500m"
}

if (-not (Test-Path (Join-Path $BuildDir "xbridge_bench.exe"))) {
    throw "Release build not found. Run scripts/build.ps1 -Config Release first."
}

if (Test-Path $OutDir) {
    Remove-Item -Recurse -Force $OutDir
}
New-Item -ItemType Directory -Force $OutDir | Out-Null
New-Item -ItemType Directory -Force (Join-Path $OutDir "shaders") | Out-Null
New-Item -ItemType Directory -Force (Join-Path $OutDir "profiles") | Out-Null
New-Item -ItemType Directory -Force (Join-Path $OutDir "docs") | Out-Null

# Binaries & runtime DLLs
Copy-Item (Join-Path $BuildDir "xbridge_bench.exe") $OutDir
Get-ChildItem $BuildDir -Filter "*.dll" | Copy-Item -Destination $OutDir
Get-ChildItem (Join-Path $BuildDir "shaders") -Filter "*.cso" | Copy-Item -Destination (Join-Path $OutDir "shaders")

# Profiles, license, docs
Copy-Item (Join-Path $Root "profiles\*.json") (Join-Path $OutDir "profiles")
Copy-Item (Join-Path $Root "LICENSE") $OutDir
Copy-Item (Join-Path $Root "README.md") $OutDir
Copy-Item (Join-Path $Root "BENCHMARKS.md") (Join-Path $OutDir "docs")
Copy-Item (Join-Path $Root "ARCHITECTURE.md") (Join-Path $OutDir "docs")
Copy-Item (Join-Path $Root "SECURITY.md") (Join-Path $OutDir "docs")
Copy-Item (Join-Path $Root "docs\PHASE2_REPORT.md") (Join-Path $OutDir "docs")
Copy-Item (Join-Path $Root "docs\COMPARISON.md") (Join-Path $OutDir "docs")

Write-Host "Packaged release bundle at: $OutDir"
Get-ChildItem $OutDir -Recurse -File | Select-Object FullName, Length
