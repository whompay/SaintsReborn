# SDK v0.15 port: build and install the rexglue SDK (v0.15.0 + our patch series
# in sdk-patches/, as branch saints-reborn/v0.15) with LLVM 22.
# Usage: powershell -File tools\sdk015\build_sdk.ps1 [-Tests]
param([switch]$Tests)

. (Join-Path $PSScriptRoot "env.ps1")
$ErrorActionPreference = "Continue"  # native tools write warnings to stderr
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$Sdk = Join-Path $Root "build\rexglue-sdk-v015"
$Install = Join-Path $Root "build\rexglue-sdk-v015-install"

# Git on Windows checks libmspack's symlinked sources out as small text files
# holding the link target; replace them with the real files (as setup.ps1 does).
$mspack = Join-Path $Sdk "thirdparty\libmspack\cabextract\mspack"
if (Test-Path $mspack) {
    Get-ChildItem -Path $mspack -File | Where-Object { $_.Length -lt 300 } | ForEach-Object {
        $text = (Get-Content -Raw $_.FullName).Trim()
        if ($text -match '^(\.\./)+[\w./\\-]+$') {
            $target = [System.IO.Path]::GetFullPath((Join-Path $_.DirectoryName $text))
            if (Test-Path $target) { Copy-Item -Force $target $_.FullName }
        }
    }
}

Push-Location $Sdk
try {
    # Our SDK changes are a series of commits on the local branch
    # saints-reborn/v0.15, kept in the repo as tools/sdk015/sdk-patches/*.patch.
    # A fresh v0.15.0 checkout gets the branch made from them.
    & git rev-parse --verify --quiet saints-reborn/v0.15 *> $null
    if ($LASTEXITCODE -ne 0) {
        git switch -c saints-reborn/v0.15 v0.15.0
        $series = Get-ChildItem (Join-Path $PSScriptRoot "sdk-patches\*.patch") | Sort-Object Name
        if ($series) { git am --keep-cr @($series.FullName) }
        if ($LASTEXITCODE -ne 0) { throw "SDK patch series does not apply" }
    }
    cmake --preset win-amd64 "-DCMAKE_INSTALL_PREFIX=$Install"
    if ($LASTEXITCODE -ne 0) { throw "SDK configure failed" }
    cmake --build out/build/win-amd64 --target install --config Release -j $BuildJobs
    if ($LASTEXITCODE -ne 0) { throw "SDK build failed" }
    if ($Tests) {
        cmake --build out/build/win-amd64 --target rextest_check_all --config Release -j $BuildJobs
        if ($LASTEXITCODE -ne 0) { throw "SDK unit tests failed" }
    }
} finally {
    Pop-Location
}

# The SDK install always registers itself in CMake's user package registry
# (HKCU\Software\Kitware\CMake\Packages\rexglue). Remove this entry again so a
# v0.10 build that falls back to the registry never finds the v0.15 SDK; the
# stage scripts pass the SDK folder explicitly.
$reg = "HKCU:\Software\Kitware\CMake\Packages\rexglue"
$want = $Install.Replace("\", "/").ToLowerInvariant()
if (Test-Path $reg) {
    (Get-ItemProperty $reg).PSObject.Properties | Where-Object {
        $_.Name -notlike "PS*" -and ("$($_.Value)".Replace("\", "/").ToLowerInvariant() -eq $want)
    } | ForEach-Object { Remove-ItemProperty -Path $reg -Name $_.Name }
}
Write-Host "SDK installed in $Install"
