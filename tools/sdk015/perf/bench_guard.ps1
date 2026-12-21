# SDK v0.15 port benchmark: the check every benchmark script makes before it writes or deletes anything in a folder.
# A benchmark folder is one bench_setup.ps1 made: it holds the marker file below. The installed game
# (C:\Games\SaintsReborn and everything in it) is never one, marker or not.
$script:BenchMarker = "sr_benchmark_folder.txt"
$script:InstalledGame = "C:\Games\SaintsReborn"

# The full path, without a trailing separator, of a folder that may not exist yet.
function Get-BenchFullPath([string]$Path) {
    return [System.IO.Path]::GetFullPath($Path).TrimEnd("\", "/")
}

# Throws unless $Path is outside the installed game.
function Assert-NotInstalledGame([string]$Path) {
    $full = Get-BenchFullPath $Path
    $game = Get-BenchFullPath $script:InstalledGame
    if ($full -ieq $game -or $full.StartsWith($game + "\", [System.StringComparison]::OrdinalIgnoreCase)) {
        throw "refused: $full is the installed game ($game); benchmarks only use folders bench_setup.ps1 made"
    }
}

# Throws unless $Path is a benchmark folder: outside the installed game and holding the marker.
function Assert-BenchFolder([string]$Path) {
    Assert-NotInstalledGame $Path
    $full = Get-BenchFullPath $Path
    if (-not (Test-Path -LiteralPath (Join-Path $full $script:BenchMarker))) {
        throw "refused: $full has no $($script:BenchMarker), so bench_setup.ps1 did not make it"
    }
}
