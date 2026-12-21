# SDK v0.15 port: build and install the rexglue SDK (v0.15.0 + our patch series
# in sdk-patches/, as branch saints-reborn/v0.15) with LLVM 22.
# Usage: powershell -File tools\sdk015\build_sdk.ps1 [-Tests] [-Rebuild] [-FixedVersion]
# -FixedVersion: for quick local rebuilds. The SDK's version comes from `git describe` (it
# carries the commit hash) and rex/version.h is included by rex/module.h, so every new commit on
# saints-reborn/v0.15 recompiles most of the SDK (~490 of 1,125 steps). With this switch CMake
# finds no git and the version stays 0.15.0.0-dev.unknown, so only the changed files rebuild.
# Logs and crash reports then name no commit; build without it for anything handed out.
param([switch]$Tests, [switch]$Rebuild, [switch]$FixedVersion)

. (Join-Path $PSScriptRoot "env.ps1")
# One heavy job at a time on this PC (test games measure frame rates): wait while a game or a
# build runs before starting.
$waited = $false
while (Get-Process -Name saintsrow, saintsrow_compat, ninja, clang, "clang++", lld-link -ErrorAction SilentlyContinue) {
    if (-not $waited) { Write-Host "waiting for another game / build to finish..."; $waited = $true }
    Start-Sleep -Seconds 15
}
$ErrorActionPreference = "Continue"  # native tools write warnings to stderr
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$Sdk = Join-Path $Root "build\rexglue-sdk-v015"
if (-not (Test-Path (Join-Path $Sdk ".git"))) {
    # Fresh worktree: clone v0.15.0 with shallow submodules.
    git clone -q -c core.autocrlf=false https://github.com/rexglue/rexglue-sdk.git $Sdk
    git -C $Sdk -c advice.detachedHead=false checkout -q v0.15.0
    git -C $Sdk submodule update --init --recursive --force --depth 1
    if ($LASTEXITCODE -ne 0) { throw "SDK clone failed" }
}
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
    # Our SDK changes are commits on the local branch saints-reborn/v0.15, kept
    # in the repo as patch series, one folder per topic, applied in folder order:
    #   tools/sdk015/sdk-patches/00-core, 10-small, 20-gpu, 30-online, 40-perf, ...
    # (git format-patch output). -Rebuild makes the branch again from the folders.
    & git rev-parse --verify --quiet saints-reborn/v0.15 *> $null
    if ($LASTEXITCODE -ne 0 -or $Rebuild) {
        # A failed earlier run may have left an am in progress; files an older
        # series added survive checkout --force and would block the new one.
        & git am --quit *> $null
        git -c advice.detachedHead=false checkout -q --force v0.15.0
        git clean -fdq -- include src resources cmake docs
        git branch -f saints-reborn/v0.15 v0.15.0
        git switch -q saints-reborn/v0.15
        $series = Get-ChildItem (Join-Path $PSScriptRoot "sdk-patches") -Directory | Sort-Object Name | ForEach-Object {
            Get-ChildItem (Join-Path $_.FullName "*.patch") | Sort-Object Name
        }
        # The same committer, no signing and no hooks on every PC (as setup.ps1).
        $env:GIT_COMMITTER_NAME = "Saints Reborn setup"; $env:GIT_COMMITTER_EMAIL = "setup@saintsreborn.invalid"
        $noHooks = Join-Path $Root "build\sdk015-no-hooks"
        New-Item -ItemType Directory -Force $noHooks | Out-Null
        if ($series) { git -c commit.gpgSign=false -c "core.hooksPath=$noHooks" -c "user.name=Saints Reborn setup" -c "user.email=setup@saintsreborn.invalid" am --keep-cr @($series.FullName) }
        if ($LASTEXITCODE -ne 0) { & git am --abort *> $null; throw "SDK patch series does not apply" }
    }
    # GIT_EXECUTABLE is a cache entry: set it every time, so the switch also turns back off.
    $gitArg = if ($FixedVersion) { "-DGIT_EXECUTABLE=$Sdk\no-git-for-a-fixed-version" } else { "-DGIT_EXECUTABLE=GIT_EXECUTABLE-NOTFOUND" }
    cmake --preset win-amd64 "-DCMAKE_INSTALL_PREFIX=$Install" $gitArg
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
