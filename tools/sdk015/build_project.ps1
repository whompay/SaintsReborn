# SDK v0.15 port, stage 2: build project/ (the game with the port's own host
# code) against the SDK from build_sdk.ps1, the way setup.ps1 configures it.
# Usage: powershell -File tools\sdk015\build_project.ps1 -Game <folder with default.xex>
#            [-Reconfigure] [-Target <cmake target>]
#
# The build runs codegen itself (project/saintsrow_manifest.toml reads
# dist\game\default.xex and writes build\generated\default); -Game's
# default.xex is copied to the worktree's dist\game (git-ignored) when it is
# missing or differs. The build folder is build\sdk015-project\game.
# Nothing outside dist\game and build\ is changed. Waits while another game or
# build runs.
param(
    [Parameter(Mandatory = $true)][string]$Game,
    [switch]$Reconfigure,
    [string]$Target = ""
)

. (Join-Path $PSScriptRoot "env.ps1")
$ErrorActionPreference = "Continue"  # native tools write warnings to stderr
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$Install = Join-Path $Root "build\rexglue-sdk-v015-install"
$Out = Join-Path $Root "build\sdk015-project\game"
if (-not (Test-Path (Join-Path $Install "bin\rexglue.exe"))) { throw "SDK not installed; run build_sdk.ps1 first" }
$Xex = Join-Path (Resolve-Path $Game).Path "default.xex"
if (-not (Test-Path $Xex)) { throw "default.xex not found in $Game" }

# One heavy job at a time on this PC.
$waited = $false
while (Get-Process -Name saintsrow, saintsrow_compat, ninja, clang, "clang++", lld-link -ErrorAction SilentlyContinue) {
    if (-not $waited) { Write-Host "waiting for another game / build to finish..."; $waited = $true }
    Start-Sleep -Seconds 10
}

$localXex = Join-Path $Root "dist\game\default.xex"
if (-not (Test-Path $localXex) -or (Get-FileHash $localXex).Hash -ne (Get-FileHash $Xex).Hash) {
    New-Item -ItemType Directory -Force (Split-Path $localXex) | Out-Null
    Copy-Item -Force $Xex $localXex
    Write-Host "copied $Xex to $localXex"
}

$env:REXSDK = $Install
if ($Reconfigure -or -not (Test-Path (Join-Path $Out "build.ninja"))) {
    cmake -S (Join-Path $Root "project") -B $Out -G Ninja -DCMAKE_BUILD_TYPE=Release `
        -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ "-Drexglue_DIR=$Install\lib\cmake\rexglue" `
        -DCMAKE_FIND_PACKAGE_NO_PACKAGE_REGISTRY=ON
    if ($LASTEXITCODE -ne 0) { throw "configure failed" }
}
$t0 = Get-Date
$buildArgs = @("--build", $Out, "-j", $BuildJobs)
if ($Target) { $buildArgs += @("--target", $Target) }
cmake @buildArgs
if ($LASTEXITCODE -ne 0) { throw "build failed" }
Write-Host ("game build: {0:n1} min" -f ((Get-Date) - $t0).TotalMinutes)
