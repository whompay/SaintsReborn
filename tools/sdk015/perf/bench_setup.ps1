# SDK v0.15 port benchmark: makes a test folder from an installed dist folder without ever writing to it.
# The exe, its DLLs and the built-in parts (dist\core, without logs) are copied; in dist\game the large read-only
# folders (packfiles, data, videos) are junctions and everything else (saves, profile, achievements) is copied, so
# whatever the game writes stays in the test folder. Then the benchmark settings, the same for every build:
# windowed, FPS cap off, V-Sync off, a fixed resolution scale, autobench (loads the newest save by itself), no mods
# but the core parts and BenchRoute (bench_run.ps1 puts that in).
#   bench_setup.ps1 -Source C:\Games\SaintsReborn\dist -Target C:\Games\SaintsReborn-bench010\dist [-ResScale 2]
#   bench_setup.ps1 -Target C:\Games\SaintsReborn-bench010\dist -Remove
# Delete a test folder only with -Remove: Windows PowerShell's Remove-Item -Recurse can follow the junctions into
# the installed game and delete its files. Both modes refuse the installed game (C:\Games\SaintsReborn) outright;
# -Remove and setting up again need the marker this script writes into a folder it makes (bench_guard.ps1).
param(
    [string]$Source = "",
    [Parameter(Mandatory = $true)][string]$Target,
    [int]$ResScale = 2,
    [switch]$Remove
)
$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "bench_guard.ps1")
if ($Remove) {
    if (-not (Test-Path $Target)) { return }
    Assert-BenchFolder $Target
    Get-ChildItem (Join-Path $Target "game") -ErrorAction SilentlyContinue | Where-Object { $_.LinkType -eq "Junction" } |
        ForEach-Object { cmd /c rmdir "$($_.FullName)" | Out-Null }
    if (Get-ChildItem -Recurse $Target -Attributes ReparsePoint -ErrorAction SilentlyContinue) { throw "links left in $Target" }
    Remove-Item -Recurse -Force $Target
    Write-Output "removed $Target"
    return
}
if (-not $Source) { throw "-Source is needed" }
$Source = (Resolve-Path $Source).Path
Assert-NotInstalledGame $Target
if ((Test-Path $Target) -and (Get-ChildItem -Force $Target | Select-Object -First 1)) {
    Assert-BenchFolder $Target   # an existing folder is set up again only if this script made it
}
New-Item -ItemType Directory -Force $Target | Out-Null
$Target = (Resolve-Path $Target).Path
if ($Target -ieq $Source) { throw "the target is the source" }
Set-Content -Encoding ascii (Join-Path $Target $BenchMarker) "Benchmark folder made by tools/sdk015/perf/bench_setup.ps1 from $Source."

# The program and the files it reads at start. Developer switch files and testing leftovers stay behind.
Get-ChildItem $Source -File | Where-Object {
    $_.Extension -in ".exe", ".dll" -or $_.Name -in "kbm_ui.bin", "player_name.txt"
} | ForEach-Object { Copy-Item $_.FullName (Join-Path $Target $_.Name) -Force }

# Built-in parts, without their logs and backups.
$core = Join-Path $Target "core"
if (Test-Path $core) { Remove-Item -Recurse -Force $core }
robocopy (Join-Path $Source "core") $core /E /XF *.log *.bak /NFL /NDL /NJH /NJS /NP | Out-Null
if ($LASTEXITCODE -ge 8) { throw "copying core failed ($LASTEXITCODE)" }

# dist\game: junctions for the large read-only folders, copies of the rest.
$game = Join-Path $Target "game"
New-Item -ItemType Directory -Force $game | Out-Null
$linked = "packfiles", "data", "videos"
foreach ($item in Get-ChildItem (Join-Path $Source "game")) {
    $dest = Join-Path $game $item.Name
    if (Test-Path $dest) {
        if ((Get-Item $dest).LinkType -eq "Junction") { cmd /c rmdir "$dest" | Out-Null } else { Remove-Item -Recurse -Force $dest }
    }
    if ($item.PSIsContainer -and $item.Name -in $linked) {
        cmd /c mklink /J "$dest" "$($item.FullName)" | Out-Null
    } elseif ($item.PSIsContainer) {
        robocopy $item.FullName $dest /E /NFL /NDL /NJH /NJS /NP | Out-Null
        if ($LASTEXITCODE -ge 8) { throw "copying $($item.Name) failed ($LASTEXITCODE)" }
    } else {
        Copy-Item $item.FullName $dest
    }
}

# The benchmark settings.
foreach ($f in "vsync", "show_fps") { Remove-Item -Force (Join-Path $Target $f) -ErrorAction SilentlyContinue }
Set-Content -NoNewline -Encoding ascii (Join-Path $Target "fps_cap.txt") "0"
Set-Content -NoNewline -Encoding ascii (Join-Path $Target "res_scale.txt") "$ResScale"
foreach ($f in "start_windowed", "autobench") { New-Item -ItemType File -Force (Join-Path $Target $f) | Out-Null }
New-Item -ItemType Directory -Force (Join-Path $Target "mods") | Out-Null
Write-Output "test folder ready: $Target (junctions: $($linked -join ', '))"
