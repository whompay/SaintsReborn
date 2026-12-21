# SDK v0.15 port benchmark: makes a test folder from an installed dist folder without ever writing to it.
# The exe, its DLLs and the built-in parts (dist\core, without logs) are copied; in dist\game the large read-only
# folders (packfiles, data, videos) are junctions and everything else (saves, profile, achievements) is copied, so
# whatever the game writes stays in the test folder. Then the benchmark settings, the same for every build:
# windowed, FPS cap off, V-Sync off, a fixed resolution scale, autobench (loads the newest save by itself), no mods
# but the core parts and BenchRoute (bench_run.ps1 puts that in).
#   bench_setup.ps1 -Source C:\Games\SaintsReborn\dist -Target C:\Games\SaintsReborn-bench010\dist [-ResScale 2]
#                   [-Game <game folder, default Source\game>] [-FpsCap 0] [-Mods SixtyFPS,...]
#   bench_setup.ps1 -Target C:\Games\SaintsReborn-bench010\dist -Remove
# -Game: the game folder to link and copy from, for a build folder without one. -FpsCap: fps_cap.txt (0 = off, the
# benchmark; 60 = a player's default). -Mods: mods copied from Source\mods (bench_run.ps1 -Mods enables them).
# The target must be outside the installed game under every name, and new, empty or marked by this script
# (bench_guard.ps1); -Remove needs the marker and removes the junctions as links, never entering them.
param(
    [string]$Source = "",
    [Parameter(Mandatory = $true)][string]$Target,
    [int]$ResScale = 2,
    [string]$Game = "",
    [int]$FpsCap = 0,
    [string]$Mods = "",
    [switch]$Remove
)
$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "bench_guard.ps1")
if ($Remove) {
    $full = Resolve-BenchPath $Target
    if (-not (Test-Path -LiteralPath $full)) { return }
    $full = Assert-BenchFolder $full
    Remove-BenchTree $full
    Write-Output "removed $full"
    return
}
if (-not $Source) { throw "-Source is needed" }
$Source = Resolve-BenchPath $Source
if (-not (Test-Path -LiteralPath (Join-Path $Source "saintsrow.exe"))) { throw "no saintsrow.exe in $Source" }
$gameSource = if ($Game) { Resolve-BenchPath $Game } else { Join-Path $Source "game" }
if (-not (Test-Path -LiteralPath (Join-Path $gameSource "default.xex"))) { throw "no default.xex in $gameSource" }
$Target = Assert-BenchTarget $Target
if ((Get-BenchCanonicalPath $Target) -ieq (Get-BenchCanonicalPath $Source)) { throw "the target is the source" }
New-Item -ItemType Directory -Force -Path $Target | Out-Null
Set-Content -LiteralPath (Join-Path $Target $BenchMarker) -Encoding ascii "Benchmark folder made by tools/sdk015/perf/bench_setup.ps1 from $Source."

# The program and the files it reads at start. Developer switch files and testing leftovers stay behind.
Get-ChildItem -LiteralPath $Source -File | Where-Object {
    $_.Extension -in ".exe", ".dll" -or $_.Name -in "kbm_ui.bin", "player_name.txt"
} | ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $Target $_.Name) -Force }

# Built-in parts, without their logs and backups.
$core = Join-Path $Target "core"
Remove-BenchTree $core
robocopy (Join-Path $Source "core") $core /E /XF *.log *.bak /NFL /NDL /NJH /NJS /NP | Out-Null
if ($LASTEXITCODE -ge 8) { throw "copying core failed ($LASTEXITCODE)" }

# dist\game: junctions for the large read-only folders, copies of the rest.
$gameTarget = Join-Path $Target "game"
New-Item -ItemType Directory -Force -Path $gameTarget | Out-Null
$linked = "packfiles", "data", "videos"
foreach ($item in Get-ChildItem -LiteralPath $gameSource) {
    $dest = Join-Path $gameTarget $item.Name
    Remove-BenchTree $dest
    if ($item.PSIsContainer -and $item.Name -in $linked) {
        cmd /c mklink /J "$dest" "$($item.FullName)" | Out-Null
    } elseif ($item.PSIsContainer) {
        robocopy $item.FullName $dest /E /NFL /NDL /NJH /NJS /NP | Out-Null
        if ($LASTEXITCODE -ge 8) { throw "copying $($item.Name) failed ($LASTEXITCODE)" }
    } else {
        Copy-Item -LiteralPath $item.FullName -Destination $dest
    }
}

# The benchmark settings.
foreach ($f in "vsync", "show_fps") { Remove-Item -LiteralPath (Join-Path $Target $f) -Force -ErrorAction SilentlyContinue }
Set-Content -LiteralPath (Join-Path $Target "fps_cap.txt") -NoNewline -Encoding ascii "$FpsCap"
Set-Content -LiteralPath (Join-Path $Target "res_scale.txt") -NoNewline -Encoding ascii "$ResScale"
foreach ($f in "start_windowed", "autobench") { New-Item -ItemType File -Force -Path (Join-Path $Target $f) | Out-Null }
New-Item -ItemType Directory -Force -Path (Join-Path $Target "mods") | Out-Null
foreach ($mod in @($Mods -split "," | Where-Object { $_ })) {
    if ($mod -notmatch '^[A-Za-z0-9_][A-Za-z0-9_.-]*$') { throw "refused: mod name $mod" }
    $from = Join-Path $Source "mods\$mod"
    if (-not (Test-Path -LiteralPath $from)) { throw "no mod $mod in $Source\mods" }
    robocopy $from (Join-Path $Target "mods\$mod") /MIR /XF *.log /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "copying mod $mod failed ($LASTEXITCODE)" }
}
Write-Output "test folder ready: $Target (junctions: $($linked -join ', '))"
