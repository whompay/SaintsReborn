# SDK v0.15 port, stage 4: build the bare title with the renderer bridge's
# project side (see CMakeLists.txt) in build\sdk015-gpu. Needs the SDK from
# build_sdk.ps1. Codegen runs when build\sdk015-gpu has none yet (or -Codegen).
# Usage: powershell -File tools\sdk015\bare_gpu\build.ps1 -Game <folder with default.xex> [-Codegen]
param(
    [Parameter(Mandatory = $true)][string]$Game,
    [switch]$Codegen
)

. (Join-Path $PSScriptRoot "..\env.ps1")
# One heavy job at a time on this PC (test games measure frame rates): wait while a game or a
# build runs before starting.
$waited = $false
while (Get-Process -Name saintsrow, saintsrow_compat, ninja, clang, "clang++", lld-link -ErrorAction SilentlyContinue) {
    if (-not $waited) { Write-Host "waiting for another game / build to finish..."; $waited = $true }
    Start-Sleep -Seconds 15
}
$ErrorActionPreference = "Continue"  # native tools write warnings to stderr
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$Install = Join-Path $Root "build\rexglue-sdk-v015-install"
$Proj = Join-Path $Root "build\sdk015-gpu"
$Rexglue = Join-Path $Install "bin\rexglue.exe"
if (-not (Test-Path $Rexglue)) { throw "SDK not installed; run build_sdk.ps1 first" }
$Xex = Join-Path (Resolve-Path $Game).Path "default.xex"
if (-not (Test-Path $Xex)) { throw "default.xex not found in $Game" }

# Project copy: the bare title, then this folder, then the bridge's project files.
$src = Join-Path $Proj "src"
New-Item -ItemType Directory -Force $src | Out-Null
Copy-Item -Force (Join-Path $PSScriptRoot "CMakeLists.txt") $Proj
Copy-Item -Force (Join-Path $PSScriptRoot "..\bare\src\*") $src
Copy-Item -Force (Join-Path $PSScriptRoot "src\*") $src
$projectSrc = Join-Path $Root "project\src"
foreach ($f in "native_renderer_bridge.cpp", "native_renderer_bridge.h", "native_capture_full.inc",
               "native_m3.inc", "physical_ext.h", "saintsrow_config.h") {
    Copy-Item -Force (Join-Path $projectSrc $f) $src
}

# Manifest: as stage1.ps1 makes it (v0.15 output layout, this game path, no
# *_14_address keys).
$manifest = Get-Content -Raw (Join-Path $Root "project\saintsrow_manifest.toml")
$xexToml = $Xex.Replace("\", "/")
$manifest = $manifest -replace '(?m)^sdk_version = .*$', 'sdk_version = "0.15.0"'
$manifest = $manifest -replace '(?m)^file_path = .*$', "file_path = `"$xexToml`""
$manifest = $manifest -replace '(?m)^out_directory_path = .*$', 'out_directory_path = "generated/default"'
$manifest = $manifest -replace '(?m)^(# ABI register save/restore helpers|(save|rest)(gprlr|fpr|vmx)_(14|64)_address = .*)\r?\n', ''
$manifestPath = Join-Path $Proj "saintsrow_manifest.toml"
$oldManifest = if (Test-Path $manifestPath) { [IO.File]::ReadAllText($manifestPath) } else { "" }
[IO.File]::WriteAllText($manifestPath, $manifest)  # UTF-8, no BOM

Push-Location $Proj
try {
    if ($Codegen -or $manifest -ne $oldManifest -or -not (Test-Path (Join-Path $Proj "generated\default\saintsrow_init.h"))) {
        $t0 = Get-Date
        & $Rexglue codegen $manifestPath 2>&1 | ForEach-Object { "$_" } | Tee-Object -FilePath (Join-Path $Proj "codegen.log")
        if ($LASTEXITCODE -ne 0) { throw "codegen failed (exit $LASTEXITCODE)" }
        Write-Host ("codegen: {0:n0} s" -f ((Get-Date) - $t0).TotalSeconds)
    }
    $env:CMAKE_PREFIX_PATH = $Install
    cmake -S $Proj -B (Join-Path $Proj "out") -G Ninja -DCMAKE_BUILD_TYPE=Release `
        -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ "-Drexglue_DIR=$Install\lib\cmake\rexglue"
    if ($LASTEXITCODE -ne 0) { throw "configure failed" }
    $t0 = Get-Date
    cmake --build (Join-Path $Proj "out") -j $BuildJobs
    if ($LASTEXITCODE -ne 0) { throw "build failed" }
    Write-Host ("game build: {0:n0} min" -f ((Get-Date) - $t0).TotalMinutes)
} finally {
    Pop-Location
}
