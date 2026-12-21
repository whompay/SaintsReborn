# Rebuilds only the co-op DLL, in the game build setup made (build\game: the
# same SDK, compiler and settings as the game, so the DLL sees the game's
# registers the way the game lays them out), and copies it with mod.ini and
# README.md to dist\core\WhompaysCoop. -Test builds and runs co-op's unit tests
# instead (no game needed). Run setup.bat once first; -BuildDir names another
# configured game build. Online (join codes) is on when that build was set up
# with the Epic SDK (setup -Eos); setup copies the Epic files.
param([switch]$Test, [string]$BuildDir = '')
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$game = if ($BuildDir) { $BuildDir } else { Join-Path $root 'build/game' }
$cache = Join-Path $game 'CMakeCache.txt'
if (-not (Test-Path $cache)) { throw "No game build in $game. Run setup.bat first: co-op builds with the game's SDK." }
$vswhere = "${env:ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio C++ build tools are required.' }
$vcvars = Join-Path $vs 'VC/Auxiliary/Build/vcvars64.bat'
cmd /c "`"$vcvars`" >nul 2>&1 && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($matches[1])" -Value $matches[2] }
}
# The compiler setup chose for the game (LLVM 22; Visual Studio's own clang is
# too old for the SDK) first on PATH, with its linker.
$cxx = (Select-String -Path $cache -Pattern '^CMAKE_CXX_COMPILER:[A-Z]+=(.+)$').Matches[0].Groups[1].Value
$env:PATH = (Split-Path $cxx) + ';' + $env:PATH
if ($Test) {
    & cmake --build $game --target whompays_coop_tests
    if ($LASTEXITCODE) { throw 'Co-op tests failed.' }
    return
}
& cmake --build $game --target whompays_coop
if ($LASTEXITCODE) { throw 'Co-op mod build failed.' }
$dest = Join-Path $root 'dist/core/WhompaysCoop'
New-Item -ItemType Directory -Force $dest | Out-Null
Copy-Item (Join-Path $game 'WhompaysCoop.dll'),(Join-Path $PSScriptRoot 'mod.ini'),
    (Join-Path $PSScriptRoot 'README.md') $dest -Force
if (-not (Test-Path (Join-Path $dest 'join_ip.txt'))) {
    Copy-Item (Join-Path $PSScriptRoot 'join_ip.txt') $dest
}
Write-Host "Built and installed: $dest"
