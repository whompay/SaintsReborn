# SDK v0.15 port, stage 5: the bare title plus the online layer
# (project/src/online), built like stage1.ps1.
# Needs the SDK from build_sdk.ps1 and a game folder holding default.xex.
# Usage: powershell -File tools\sdk015\stage5.ps1 -Game <folder with default.xex> [-Eos <EOS SDK folder>] [-CodegenOnly]
#
# -Eos (or $env:SR_EOS): the Epic Online Services folder (SDK\Include\eos_sdk.h);
# without it the layer builds with Epic off (eos_lan_off.cpp).
# Writes build\sdk015-online\ (project copy, manifest, generated code) and
# build\sdk015-online\out\ (the build). Nothing outside build\ is changed.
param(
    [Parameter(Mandatory = $true)][string]$Game,
    [string]$Eos = $env:SR_EOS,
    [switch]$CodegenOnly
)

. (Join-Path $PSScriptRoot "env.ps1")
$ErrorActionPreference = "Continue"  # native tools write warnings to stderr
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$Install = Join-Path $Root "build\rexglue-sdk-v015-install"
$Proj = Join-Path $Root "build\sdk015-online"
$Rexglue = Join-Path $Install "bin\rexglue.exe"
if (-not (Test-Path $Rexglue)) { throw "SDK not installed; run build_sdk.ps1 first" }
$Xex = Join-Path (Resolve-Path $Game).Path "default.xex"
if (-not (Test-Path $Xex)) { throw "default.xex not found in $Game" }

# Project copy.
New-Item -ItemType Directory -Force (Join-Path $Proj "src") | Out-Null
Copy-Item -Force (Join-Path $PSScriptRoot "bare_online\CMakeLists.txt") $Proj
Copy-Item -Force (Join-Path $PSScriptRoot "bare_online\src\*") (Join-Path $Proj "src")

# Manifest: the project's own, with the v0.15 output layout and this game path.
# The [entrypoint.functions] and [[entrypoint.midasm_hook]] tables are kept as
# they are; v0.15 warns about keys it no longer knows (the *_14_address ones).
$manifest = Get-Content -Raw (Join-Path $Root "project\saintsrow_manifest.toml")
$xexToml = $Xex.Replace("\", "/")
$manifest = $manifest -replace '(?m)^sdk_version = .*$', 'sdk_version = "0.15.0"'
$manifest = $manifest -replace '(?m)^file_path = .*$', "file_path = `"$xexToml`""
$manifest = $manifest -replace '(?m)^out_directory_path = .*$', 'out_directory_path = "generated/default"'
# v0.15 finds the save/restore millicode by pattern and warns about these keys.
$manifest = $manifest -replace '(?m)^(# ABI register save/restore helpers|(save|rest)(gprlr|fpr|vmx)_(14|64)_address = .*)\r?\n', ''
[IO.File]::WriteAllText((Join-Path $Proj "saintsrow_manifest.toml"), $manifest)  # UTF-8, no BOM

Push-Location $Proj
try {
    $t0 = Get-Date
    & $Rexglue codegen (Join-Path $Proj "saintsrow_manifest.toml") 2>&1 | ForEach-Object { "$_" } | Tee-Object -FilePath (Join-Path $Proj "codegen.log")
    if ($LASTEXITCODE -ne 0) { throw "codegen failed (exit $LASTEXITCODE)" }
    Write-Host ("codegen: {0:n0} s" -f ((Get-Date) - $t0).TotalSeconds)
    if ($CodegenOnly) { return }

    $env:CMAKE_PREFIX_PATH = $Install
    cmake -S $Proj -B (Join-Path $Proj "out") -G Ninja -DCMAKE_BUILD_TYPE=Release `
        -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ "-Drexglue_DIR=$Install\lib\cmake\rexglue" `
        "-DSR_PROJECT_SRC=$((Join-Path $Root 'project\src').Replace('\', '/'))" "-DSR_EOS=$("$Eos".Replace('\', '/'))"
    if ($LASTEXITCODE -ne 0) { throw "configure failed" }
    $t0 = Get-Date
    cmake --build (Join-Path $Proj "out") -j $BuildJobs
    if ($LASTEXITCODE -ne 0) { throw "build failed" }
    Write-Host ("game build: {0:n0} min" -f ((Get-Date) - $t0).TotalMinutes)
} finally {
    Pop-Location
}
