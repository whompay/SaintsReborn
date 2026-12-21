# SDK v0.15 port, stage 2: codegen with rexglue v0.15 and build project/ (the
# game with the port's own host code) against the SDK from build_sdk.ps1.
# Usage: powershell -File tools\sdk015\build_project.ps1 -Game <folder with default.xex>
#            [-CodegenOnly] [-Reconfigure] [-Target <cmake target>]
#
# Writes build\sdk015-project\ (manifest copy, generated code) and
# build\sdk015-project\out\ (the build, saintsrow.exe and the SDK DLLs).
# Nothing outside build\ is changed. Waits while another game or build runs.
param(
    [Parameter(Mandatory = $true)][string]$Game,
    [switch]$CodegenOnly,
    [switch]$Reconfigure,
    [string]$Target = ""
)

. (Join-Path $PSScriptRoot "env.ps1")
$ErrorActionPreference = "Continue"  # native tools write warnings to stderr
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$Install = Join-Path $Root "build\rexglue-sdk-v015-install"
$Work = Join-Path $Root "build\sdk015-project"
$Out = Join-Path $Work "out"
$Rexglue = Join-Path $Install "bin\rexglue.exe"
if (-not (Test-Path $Rexglue)) { throw "SDK not installed; run build_sdk.ps1 first" }
$Xex = Join-Path (Resolve-Path $Game).Path "default.xex"
if (-not (Test-Path $Xex)) { throw "default.xex not found in $Game" }

# One heavy job at a time on this PC.
$waited = $false
while (Get-Process -Name saintsrow, saintsrow_compat, ninja, clang, "clang++", lld-link -ErrorAction SilentlyContinue) {
    if (-not $waited) { Write-Host "waiting for another game / build to finish..."; $waited = $true }
    Start-Sleep -Seconds 10
}

# Manifest: the project's own, with this game path and an output folder in
# build\. Codegen runs only when the manifest copy or the SDK changed.
New-Item -ItemType Directory -Force $Work | Out-Null
$manifest = Get-Content -Raw (Join-Path $Root "config\saintsrow_manifest.toml")
$manifest = $manifest -replace '(?m)^file_path = .*$', "file_path = `"$($Xex.Replace('\', '/'))`""
$manifest = $manifest -replace '(?m)^out_directory_path = .*$', 'out_directory_path = "generated"'
$manifestPath = Join-Path $Work "saintsrow_manifest.toml"
$key = $manifest + "`n" + (Get-Item $Rexglue).LastWriteTimeUtc.Ticks
$keyPath = Join-Path $Work "codegen.key"
$generated = Join-Path $Work "generated"
if (-not (Test-Path (Join-Path $generated "sources.cmake")) -or -not (Test-Path $keyPath) -or
    (Get-Content -Raw $keyPath) -ne $key) {
    [IO.File]::WriteAllText($manifestPath, $manifest)  # UTF-8, no BOM
    $t0 = Get-Date
    Push-Location $Work
    & $Rexglue codegen $manifestPath 2>&1 | ForEach-Object { "$_" } | Tee-Object -FilePath (Join-Path $Work "codegen.log")
    $code = $LASTEXITCODE
    Pop-Location
    if ($code -ne 0) { throw "codegen failed (exit $code)" }
    [IO.File]::WriteAllText($keyPath, $key)
    Write-Host ("codegen: {0:n0} s" -f ((Get-Date) - $t0).TotalSeconds)
} else {
    Write-Host "codegen: up to date"
}
if ($CodegenOnly) { return }

$env:CMAKE_PREFIX_PATH = $Install
if ($Reconfigure -or -not (Test-Path (Join-Path $Out "build.ninja"))) {
    cmake -S (Join-Path $Root "project") -B $Out -G Ninja -DCMAKE_BUILD_TYPE=Release `
        -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ "-Drexglue_DIR=$Install\lib\cmake\rexglue" `
        "-DSR_GENERATED_DIR=$generated"
    if ($LASTEXITCODE -ne 0) { throw "configure failed" }
}
$t0 = Get-Date
$buildArgs = @("--build", $Out, "-j", $BuildJobs)
if ($Target) { $buildArgs += @("--target", $Target) }
cmake @buildArgs
if ($LASTEXITCODE -ne 0) { throw "build failed" }
Write-Host ("game build: {0:n1} min" -f ((Get-Date) - $t0).TotalMinutes)
