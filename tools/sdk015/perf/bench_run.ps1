# SDK v0.15 port benchmark: one run of a build in a test folder made by bench_setup.ps1.
# Puts BenchRoute in as the only mod (the core parts stay), starts the game in the folder (autobench loads the newest
# save), and measures three windows that start on BenchRoute's log lines, so load times do not move them:
#   idle  -IdleSeconds from "BENCH idle" (the save's spot)
#   turn  -TurnSeconds from "BENCH turn" (a street downtown, the camera turning at a fixed rate)
#   turn2 -TurnSeconds from "BENCH turn2" (a street in the Barrio, reached by the game's script teleport; the scene
#         the PGO training runs leave out)
# Each window: frame times from PresentMon (mean, p50, p95, p99, 1% low, CPU and GPU busy), the process's CPU time
# and its busiest threads, RAM, and dedicated / shared video memory. Results in -Out\summary.json; nothing is written
# outside the test folder and -Out.
# -Dist must be a folder bench_setup.ps1 made (its marker file); the installed game is refused (bench_guard.ps1).
# PresentMon: -PresentMon, else the first PresentMon*.exe on PATH, else the copy AMD's driver installs; without one
# the run stops before the game starts.
#   bench_run.ps1 -Label v010_1 -Dist C:\Games\SaintsReborn-bench010\dist [-Exe ...] [-GameArgs "a,b"]
#                 [-WmlLog <dist>\mods\wml.log] [-PresentMon <exe>] [-Mods SixtyFPS]
param(
    [Parameter(Mandatory = $true)][string]$Label,
    [Parameter(Mandatory = $true)][string]$Dist,
    [string]$Exe = "",
    [string]$GameArgs = "",
    [string]$WmlLog = "",
    [string]$Out = "",
    [int]$IdleSeconds = 25,
    [int]$TurnSeconds = 55,
    [int]$Timeout = 300,
    [string]$PresentMon = "",
    [string]$Mods = ""
)
$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "bench_guard.ps1")
# Every path is resolved once and checked; only the resolved strings are used, with -LiteralPath.
if ($Label -notmatch '^[A-Za-z0-9_][A-Za-z0-9_.-]*$' -or $Label.Contains("..")) { throw "refused: -Label $Label (letters, digits, _ . - only)" }
$Dist = Assert-BenchFolder $Dist
$Root = Resolve-BenchPath (Join-Path $PSScriptRoot "..\..\..")
$benchRoot = Join-Path $Root "build\bench"
if (-not $PresentMon) {
    $onPath = Get-Command "PresentMon*.exe" -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($onPath) { $PresentMon = $onPath.Source }
    elseif (Test-Path -LiteralPath "C:\Program Files\AMD\CNext\CNext\PresentMon-x64.exe") { $PresentMon = "C:\Program Files\AMD\CNext\CNext\PresentMon-x64.exe" }
}
if (-not $PresentMon -or -not (Test-Path -LiteralPath $PresentMon)) {
    throw "PresentMon not found: pass -PresentMon <exe> or put PresentMon*.exe on PATH (no frame data without it)"
}
$Exe = if ($Exe) { Resolve-BenchPath $Exe } else { Join-Path $Dist "saintsrow.exe" }
# The mod log is deleted before the run: only one inside the benchmark folder.
$WmlLog = if ($WmlLog) { Assert-NotInstalledGame $WmlLog } else { Join-Path $Dist "mods\wml.log" }
if (-not (Test-BenchUnder (Get-BenchCanonicalPath $WmlLog) (Get-BenchCanonicalPath $Dist))) { throw "refused: -WmlLog $WmlLog is outside $Dist" }
# Results only under build\bench, in a new folder or one this script made (its marker).
$Out = if ($Out) { Resolve-BenchPath $Out } else { Join-Path $benchRoot $Label }
if (-not (Test-BenchUnder (Get-BenchCanonicalPath $Out) (Get-BenchCanonicalPath $benchRoot)) -or
    (Get-BenchCanonicalPath $Out) -ieq (Get-BenchCanonicalPath $benchRoot)) {
    throw "refused: -Out $Out is not a folder under $benchRoot"
}
$Out = Assert-BenchTarget $Out $BenchResultsMarker
Remove-BenchTree $Out
New-Item -ItemType Directory -Force -Path $Out | Out-Null
Set-Content -LiteralPath (Join-Path $Out $BenchResultsMarker) -Encoding ascii "Benchmark results written by tools/sdk015/perf/bench_run.ps1 ($Label)."

# BenchRoute is the only mod; a fresh mod log.
$modsDir = Join-Path $Dist "mods"
New-Item -ItemType Directory -Force -Path $modsDir | Out-Null
robocopy (Join-Path $PSScriptRoot "BenchRoute") (Join-Path $modsDir "BenchRoute") /MIR /NFL /NDL /NJH /NJS /NP | Out-Null
# -Mods: mods bench_setup.ps1 copied in (a player's default: SixtyFPS), enabled before BenchRoute.
$enabled = @()
foreach ($mod in @($Mods -split "," | Where-Object { $_ })) {
    if ($mod -notmatch '^[A-Za-z0-9_][A-Za-z0-9_.-]*$' -or -not (Test-Path -LiteralPath (Join-Path $modsDir $mod))) { throw "no mod $mod in $modsDir" }
    $enabled += "+ $mod"
}
Set-Content -LiteralPath (Join-Path $modsDir "modlist.ini") -Encoding ascii ((@("; benchmark") + $enabled + "+ BenchRoute") -join "`r`n")
Remove-Item -LiteralPath $WmlLog -Force -ErrorAction SilentlyContinue

Add-Type @'
using System; using System.Runtime.InteropServices;
public class BenchNative {
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  public static uint ForegroundPid() { uint pid = 0; GetWindowThreadProcessId(GetForegroundWindow(), out pid); return pid; }
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
  [DllImport("kernel32.dll")] public static extern IntPtr OpenThread(uint access, bool inherit, uint id);
  [DllImport("kernel32.dll")] public static extern bool CloseHandle(IntPtr h);
  [DllImport("kernel32.dll")] public static extern int GetThreadDescription(IntPtr h, out IntPtr desc);
  [DllImport("kernel32.dll")] public static extern IntPtr LocalFree(IntPtr p);
  public static string Name(int id) {
    IntPtr h = OpenThread(0x0800, false, (uint)id);  // THREAD_QUERY_LIMITED_INFORMATION
    if (h == IntPtr.Zero) return "";
    IntPtr p; string s = "";
    if (GetThreadDescription(h, out p) >= 0 && p != IntPtr.Zero) { s = Marshal.PtrToStringUni(p); LocalFree(p); }
    CloseHandle(h);
    return s;
  }
}
'@

function Get-ThreadTimes($proc) {
    $t = @{}
    $proc.Refresh()
    foreach ($th in $proc.Threads) {
        try { $t[$th.Id] = [pscustomobject]@{ Ms = $th.TotalProcessorTime.TotalMilliseconds; Name = [BenchNative]::Name($th.Id) } } catch { }
    }
    return $t
}

function Get-VideoMemoryMB($id) {
    $r = [ordered]@{ DedicatedMB = $null; SharedMB = $null }
    try {
        $c = Get-Counter -ErrorAction Stop -Counter "\GPU Process Memory(pid_$($id)_*)\Dedicated Usage", "\GPU Process Memory(pid_$($id)_*)\Shared Usage"
        $ded = ($c.CounterSamples | Where-Object { $_.Path -like "*dedicated usage" } | Measure-Object CookedValue -Sum).Sum
        $sha = ($c.CounterSamples | Where-Object { $_.Path -like "*shared usage" } | Measure-Object CookedValue -Sum).Sum
        $r.DedicatedMB = [math]::Round($ded / 1MB); $r.SharedMB = [math]::Round($sha / 1MB)
    } catch { }
    return [pscustomobject]$r
}

function Wait-Marker($pattern, $proc) {
    $deadline = (Get-Date).AddSeconds($Timeout)
    while ((Get-Date) -lt $deadline -and -not $proc.HasExited) {
        if ((Test-Path -LiteralPath $WmlLog) -and (Select-String -LiteralPath $WmlLog -Pattern $pattern -Quiet)) { return $true }
        Start-Sleep -Milliseconds 250
    }
    return $false
}

function Measure-Window($name, $seconds, $proc) {
    $h = (Get-Process -Id $proc.Id).MainWindowHandle
    [BenchNative]::keybd_event(0x12, 0, 0, [UIntPtr]::Zero); [BenchNative]::keybd_event(0x12, 0, 2, [UIntPtr]::Zero)
    [BenchNative]::SetForegroundWindow($h) | Out-Null
    $csv = Join-Path $Out "$name.csv"
    $pmArgs = "--process_id $($proc.Id) --timed $seconds --terminate_after_timed --output_file `"$csv`" --no_console_stats --session_name SRBench_$($Label)_$name"
    $pmProc = Start-Process -FilePath $PresentMon -ArgumentList $pmArgs -PassThru -WindowStyle Hidden `
        -RedirectStandardOutput (Join-Path $Out "$name.pm_out.txt") -RedirectStandardError (Join-Path $Out "$name.pm_err.txt")
    $cpu0 = $proc.TotalProcessorTime.TotalMilliseconds
    $th0 = Get-ThreadTimes $proc; $w0 = Get-Date
    $busySeen = @{}; $nextCheck = Get-Date; $midShot = $false
    # Windows may refuse the game the foreground: the share of samples it had it.
    $samples = 0; $front = 0
    while (((Get-Date) - $w0).TotalSeconds -lt $seconds -and -not $proc.HasExited) {
        $samples++
        if ([BenchNative]::ForegroundPid() -eq $proc.Id) { $front++ }
        if (-not $midShot -and ((Get-Date) - $w0).TotalSeconds -ge $seconds / 2) {
            & (Join-Path $PSScriptRoot "..\shot.ps1") -ProcessId $proc.Id -Out (Join-Path $Out "$name.mid.png") | Out-Null
            $midShot = $true
        }
        if ((Get-Date) -ge $nextCheck) {
            Get-Process -Name "ninja", "clang", "clang++", "lld-link", "cmake", "rexglue" -ErrorAction SilentlyContinue |
                ForEach-Object { $busySeen[$_.ProcessName] = 1 + [int]$busySeen[$_.ProcessName] }
            Get-Process -Name "saintsrow" -ErrorAction SilentlyContinue | Where-Object { $_.Id -ne $proc.Id } |
                ForEach-Object { $busySeen["other saintsrow"] = 1 + [int]$busySeen["other saintsrow"] }
            $nextCheck = (Get-Date).AddSeconds(5)
        }
        Start-Sleep -Milliseconds 250
    }
    if ($proc.HasExited) { throw "game exited during the $name window" }
    $proc.Refresh(); $cpu1 = $proc.TotalProcessorTime.TotalMilliseconds
    $th1 = Get-ThreadTimes $proc; $secs = ((Get-Date) - $w0).TotalSeconds
    $vram = Get-VideoMemoryMB $proc.Id
    & (Join-Path $PSScriptRoot "..\shot.ps1") -ProcessId $proc.Id -Out (Join-Path $Out "$name.png") | Out-Null
    $pmProc.WaitForExit(15000) | Out-Null

    $threads = foreach ($id in $th1.Keys) {
        $before = if ($th0.ContainsKey($id)) { $th0[$id].Ms } else { 0 }
        [pscustomobject]@{ Name = $th1[$id].Name; MsPerS = [math]::Round(($th1[$id].Ms - $before) / $secs, 1) }
    }
    $byName = $threads | Group-Object { if ($_.Name) { $_.Name -replace '\d+$', '#' } else { "(unnamed)" } } | ForEach-Object {
        [pscustomobject]@{ Name = $_.Name; Count = $_.Count; MsPerS = [math]::Round(($_.Group | Measure-Object MsPerS -Sum).Sum, 1) }
    } | Sort-Object MsPerS -Descending
    # No frame data is a failed run, never an empty result.
    if (-not (Test-Path -LiteralPath $csv)) { throw "PresentMon wrote no $name.csv (see $name.pm_err.txt)" }
    $rows = Import-Csv -LiteralPath $csv | Where-Object { $_.FrameTime -ne "NA" }
    $ft = @($rows | ForEach-Object { [double]$_.FrameTime } | Sort-Object)
    if ($ft.Count -le 10) { throw "PresentMon recorded $($ft.Count) frames in the $name window (see $name.pm_err.txt)" }
    $pct = { param($q) $ft[[math]::Min($ft.Count - 1, [int][math]::Floor($q * $ft.Count))] }
    $slowest = @($ft | Select-Object -Last ([math]::Max(1, [int][math]::Floor($ft.Count / 100))))
    $mean = ($ft | Measure-Object -Average).Average
    $busy = @($rows | Where-Object { $_.CPUBusy -ne "NA" } | ForEach-Object { [double]$_.CPUBusy })
    $gpu = @($rows | Where-Object { $_.GPUBusy -ne "NA" } | ForEach-Object { [double]$_.GPUBusy })
    $frames = [pscustomobject]@{
        # Seconds the frames cover: well below the window means the capture lost frames.
        Count = $ft.Count; CoveredSeconds = [math]::Round(($ft | Measure-Object -Sum).Sum / 1000, 1)
        Fps = [math]::Round(1000 / $mean, 1); MeanMs = [math]::Round($mean, 2)
        P50 = [math]::Round((& $pct 0.5), 2); P95 = [math]::Round((& $pct 0.95), 2); P99 = [math]::Round((& $pct 0.99), 2)
        Low1Fps = [math]::Round(1000 / ($slowest | Measure-Object -Average).Average, 1)
        Max = [math]::Round($ft[-1], 2)
        CpuBusyMs = [math]::Round(($busy | Measure-Object -Average).Average, 2)
        GpuBusyMs = [math]::Round(($gpu | Measure-Object -Average).Average, 2)
    }
    return [pscustomobject]@{
        Window = $name; Seconds = [math]::Round($secs, 1); InFront = [math]::Round($front / [math]::Max(1, $samples), 2)
        OtherWork = (($busySeen.Keys | Sort-Object | ForEach-Object { "$_ x$($busySeen[$_])" }) -join ", ")
        ProcessCpuMsPerS = [math]::Round(($cpu1 - $cpu0) / $secs, 1)
        WorkingSetMB = [math]::Round($proc.WorkingSet64 / 1MB); PrivateMB = [math]::Round($proc.PrivateMemorySize64 / 1MB)
        VideoDedicatedMB = $vram.DedicatedMB; VideoSharedMB = $vram.SharedMB
        Frames = $frames; Threads = @($byName | Select-Object -First 12)
    }
}

# One heavy job at a time on this PC.
$names = "saintsrow", "saintsrow_compat", "ninja", "clang", "clang++", "lld-link"
while (Get-Process -Name $names -ErrorAction SilentlyContinue) { Start-Sleep -Seconds 5 }

$argList = @($GameArgs -split "," | Where-Object { $_ })
"$Exe $($argList -join ' ')" | Set-Content -LiteralPath (Join-Path $Out "command.txt")
$start = @{ FilePath = $Exe; WorkingDirectory = $Dist; PassThru = $true
    RedirectStandardOutput = (Join-Path $Out "stdout.txt"); RedirectStandardError = (Join-Path $Out "stderr.txt") }
if ($argList) { $start.ArgumentList = $argList }
$p = Start-Process @start
$t0 = Get-Date
$windows = @()
try {
    Start-Sleep -Seconds 5
    if (-not $p.HasExited) { [BenchNative]::SetForegroundWindow((Get-Process -Id $p.Id).MainWindowHandle) | Out-Null }
    if (-not (Wait-Marker "BENCH idle" $p)) { throw "no BENCH idle line in $Timeout s" }
    $idleAt = ((Get-Date) - $t0).TotalSeconds
    $windows += Measure-Window "idle" $IdleSeconds $p
    if (-not (Wait-Marker "BENCH turn" $p)) { throw "no BENCH turn line in $Timeout s" }
    $windows += Measure-Window "turn" $TurnSeconds $p
    if (-not (Wait-Marker "BENCH turn2" $p)) { throw "no BENCH turn2 line in $Timeout s" }
    if (-not (Select-String -LiteralPath $WmlLog -Pattern "BENCH teleported2 .*\(ok\)" -Quiet)) { throw "the second scene's teleport failed (see the mod log)" }
    $windows += Measure-Window "turn2" $TurnSeconds $p
} finally {
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force }
    if (Test-Path -LiteralPath $WmlLog) { Copy-Item -LiteralPath $WmlLog -Destination (Join-Path $Out "wml.log") }
}
# The cap the folder asks for (fps_cap.txt) and, on v0.15, the one the game logged it applied.
$capFile = Join-Path $Dist "fps_cap.txt"
$fpsCap = if (Test-Path -LiteralPath $capFile) { (Get-Content -Raw -LiteralPath $capFile).Trim() } else { "" }
$gameLog = Get-ChildItem -LiteralPath (Join-Path $Dist "logs") -Filter "saintsrow_sdk*.log" -ErrorAction SilentlyContinue |
    Where-Object { $_.LastWriteTime -ge $t0 } | Sort-Object LastWriteTime | Select-Object -Last 1
if ($gameLog) { Copy-Item -LiteralPath $gameLog.FullName -Destination (Join-Path $Out "game.log") }
$capLogged = if ($gameLog) { (Select-String -LiteralPath $gameLog.FullName -Pattern "Frame rate cap: (\S+)" | Select-Object -First 1).Matches.Groups[1].Value } else { "" }
$summary = [pscustomobject]@{
    Label = $Label; Exe = $Exe; GameArgs = $GameArgs; Started = $t0.ToString("s"); IdleAtSeconds = [math]::Round($idleAt, 1)
    FpsCap = $fpsCap; CapLogged = $capLogged; Mods = $Mods
    Windows = $windows
}
$summary | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $Out "summary.json")
$summary | ConvertTo-Json -Depth 5
