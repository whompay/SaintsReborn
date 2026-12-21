# SDK v0.15 port benchmark: markdown tables from bench_run.ps1 results, one row per run and one per side (the mean
# of its runs). A window with other work on the PC, whose frames cover less than 90 % of it (the capture lost
# frames), or held at the game's own 30 FPS with the cap off (fps_cap.txt 0), is listed but left out of the mean.
# The share of a window the game was in front is noted when under 90 % (Windows may keep another window in front;
# compare runs in the same state).
#   bench_table.ps1 -Sides "v0.10=v010_1,v010_2,v010_3;v0.15 PGO=v015pgo_1,v015pgo_2,v015pgo_3"
param(
    [Parameter(Mandatory = $true)][string]$Sides,
    [string]$Results = ""
)
$ErrorActionPreference = "Stop"
if (-not $Results) { $Results = Join-Path (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path "build\bench" }

$cols = "FPS", "mean ms", "p50", "p99", "1% low FPS", "CPU busy ms", "GPU busy ms", "process CPU ms/s", "RAM MB", "VRAM MB"
function Row($w) {
    $f = $w.Frames
    @($f.Fps, $f.MeanMs, $f.P50, $f.P99, $f.Low1Fps, $f.CpuBusyMs, $f.GpuBusyMs, $w.ProcessCpuMsPerS, $w.PrivateMB, $w.VideoDedicatedMB)
}
foreach ($window in "idle", "turn", "turn2") {
    "### $window"
    ""
    "| run | " + ($cols -join " | ") + " | notes |"
    "|---|" + (($cols | ForEach-Object { "---:" }) -join "|") + "|---|"
    $means = @()
    foreach ($side in $Sides -split ";") {
        $name, $labels = $side -split "=", 2
        $rows = @()
        foreach ($label in $labels -split ",") {
            $file = Join-Path $Results "$label\summary.json"
            if (-not (Test-Path $file)) { "| $label | (no results) |"; continue }
            $run = Get-Content -Raw $file | ConvertFrom-Json
            $w = $run.Windows | Where-Object { $_.Window -eq $window }
            if (-not $w -or -not $w.Frames) { "| $label | (no $window window) |"; continue }
            $r = Row $w
            $covered = if ($w.Frames.CoveredSeconds) { $w.Frames.CoveredSeconds } else {
                $csv = Join-Path $Results "$label\$window.csv"
                if (Test-Path $csv) { [math]::Round((Import-Csv $csv | Where-Object { $_.FrameTime -ne "NA" } | ForEach-Object { [double]$_.FrameTime } | Measure-Object -Sum).Sum / 1000, 1) } else { 0 }
            }
            $why = @()
            if ($w.OtherWork) { $why += $w.OtherWork }
            if ($covered -lt 0.9 * $w.Seconds) { $why += "frames cover $covered of $($w.Seconds) s" }
            if ($run.FpsCap -eq "0" -and $w.Frames.Fps -lt 35) { $why += "held at 30 with the cap off" }
            $note = @()
            if ($null -ne $w.InFront -and $w.InFront -lt 0.9) { $note += "in front $([math]::Round(100 * $w.InFront)) %" }
            if ($why) { $note += ($why -join "; ") + " (left out)" }
            "| $label | " + ($r -join " | ") + " | " + $(if ($note) { $note -join "; " } else { "-" }) + " |"
            if (-not $why) { $rows += , $r }
        }
        if ($rows.Count) {
            $m = for ($i = 0; $i -lt $cols.Count; $i++) {
                $v = @($rows | ForEach-Object { $_[$i] } | Where-Object { $_ -ne $null })
                if ($v.Count) { [math]::Round(($v | Measure-Object -Average).Average, 2) } else { "" }
            }
            $means += , @($name, $m, $rows.Count)
        }
    }
    foreach ($mean in $means) { "| **$($mean[0])** (mean of $($mean[2])) | " + ($mean[1] -join " | ") + " | |" }
    ""
}
