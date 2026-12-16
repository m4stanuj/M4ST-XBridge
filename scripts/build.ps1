param(
    [ValidateSet("Release", "Debug")]
    [string]$Config = "Release",
    [switch]$Clean
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
$BuildDir = Join-Path $Root ("build\" + $Config.ToLower())

if ($Clean -and (Test-Path $BuildDir)) {
    Remove-Item -Recurse -Force $BuildDir
}

$VsWhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $VsWhere)) {
    throw "vswhere.exe not found"
}
$VsInstall = & $VsWhere -latest -products * -property installationPath
if (-not $VsInstall) {
    throw "Visual Studio installation not found"
}
$VcVars = Join-Path $VsInstall "VC\Auxiliary\Build\vcvars64.bat"
if (-not (Test-Path $VcVars)) {
    throw "vcvars64.bat not found at $VcVars"
}

$CmakeCmd = Get-Command cmake -ErrorAction SilentlyContinue
if ($CmakeCmd) {
    $Cmake = $CmakeCmd.Source
} else {
    $Cmake = "C:\Program Files\CMake\bin\cmake.exe"
}
if (-not (Test-Path $Cmake)) {
    throw "cmake.exe not found on PATH or at $Cmake"
}

$NinjaCmd = Get-Command ninja -ErrorAction SilentlyContinue
if ($NinjaCmd) {
    $NinjaDir = Split-Path -Parent $NinjaCmd.Source
} else {
    $NinjaDir = Join-Path $env:LOCALAPPDATA "Microsoft\WinGet\Packages\Ninja-build.Ninja_Microsoft.Winget.Source_8wekyb3d8bbwe"
}
if (-not (Test-Path (Join-Path $NinjaDir "ninja.exe"))) {
    throw "ninja.exe not found on PATH or in $NinjaDir"
}

$BatFile = Join-Path $env:TEMP "xbridge_build_env.bat"
@"
@echo off
call "$VcVars"
if errorlevel 1 exit /b %errorlevel%
set "PATH=$NinjaDir;%PATH%"
"$Cmake" -S "$Root" -B "$BuildDir" -G Ninja -DCMAKE_BUILD_TYPE=$Config -DCMAKE_CXX_COMPILER=cl.exe
if errorlevel 1 exit /b %errorlevel%
"$Cmake" --build "$BuildDir" --parallel
"@ | Set-Content -Path $BatFile -Encoding ASCII

cmd /c "`"$BatFile`""
if ($LASTEXITCODE -ne 0) {
    throw "Build failed with exit code $LASTEXITCODE"
}
Write-Host "Build succeeded: $BuildDir"
