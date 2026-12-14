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

$Cmake = "C:\Program Files\CMake\bin\cmake.exe"
$NinjaDir = "C:\Users\m4st\AppData\Local\Microsoft\WinGet\Packages\Ninja-build.Ninja_Microsoft.Winget.Source_8wekyb3d8bbwe"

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
