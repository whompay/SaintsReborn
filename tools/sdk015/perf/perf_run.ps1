# SDK v0.15 port, stage 6: one measured run of the bare title.
# Loads the test save into free roam, waits, then measures a fixed idle period:
# frame times from PresentMon (if found), CPU time of the process and of each
# named thread, and the MEASURE lines of a measure-only SDK build. The game is
# read from -Game read-only; every write goes to -Out (made fresh each run).
#   perf_run.ps1 -Label base [-Extra --runtime.host_commit_cache=false] [-Start 50] [-Measure 60]
#                [-Affinity 0xF] -Game <installed dist\game>
param(
    [Parameter(Mandatory = $true)][string]$Label,
    [Parameter(Mandatory = $true)][string]$Game,
    [string]$Out = "",
    [string]$Extra = "",
    [int]$Start = 50,
    [int]$Measure = 60,
    [string]$Affinity = "",
    [string]$Keys = "23:Shift+Down,25:Space,28:L,31:Space,34:Space,38:Space",
    [string]$Exe = ""
)
$ErrorActionPreference = "Stop"
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
if (-not $Exe) { $Exe = Join-Path $Root "build\sdk015-bare\out\saintsrow.exe" }
if (-not $Out) { $Out = Join-Path $Root "build\perf\$Label" }
if (-not (Test-Path $Exe)) { throw "bare title not built: $Exe" }
if (Test-Path $Out) { Remove-Item -Recurse -Force $Out }
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path

# The newest save and the profile settings, copied (the game folder is only read).
$saves = Join-Path $Game "B13EBABEBABEBABE\545107D1\00000001"
$newest = Get-ChildItem -Directory $saves | Sort-Object LastWriteTime | Select-Object -Last 1
if (-not $newest) { throw "no save in $saves" }
$save = "B13EBABEBABEBABE\545107D1\00000001\$($newest.Name)"
New-Item -ItemType Directory -Force (Join-Path $Out "user\$save") | Out-Null
Copy-Item (Join-Path $newest.FullName "*") (Join-Path $Out "user\$save")
New-Item -ItemType Directory -Force (Join-Path $Out "user\545107D1\profile\User") | Out-Null
$profile = Get-ChildItem -Directory (Join-Path $Game "545107D1\profile") | Select-Object -First 1
if ($profile) { Copy-Item (Join-Path $profile.FullName "*") (Join-Path $Out "user\545107D1\profile\User\") }

$gameArgs = @(
    "--app.root=$Out", "--app.config_file=$Out\saintsrow.toml", "--app.log_root=$Out\logs",
    "--app.user_root=$Out\user", "--app.cache_root=$Out\cache", "--title.game_root=$Game",
    "--title.game_writable=false", "--title.game_vfs_write_overlay=$Out\game_writes",
    "--ui.fullscreen=false", "--ui.window_width=1280", "--ui.window_height=720",
    "--hid.mnk_mode=true", "--log.flush_level=info"
) + @($Extra -split "," | Where-Object { $_ })
"$Exe $($gameArgs -join ' ')" | Set-Content (Join-Path $Out "command.txt")

Add-Type @'
using System; using System.Runtime.InteropServices;
public class PerfNative {
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
  [DllImport("user32.dll")] public static extern uint MapVirtualKey(uint code, uint type);
  [DllImport("kernel32.dll")] public static extern IntPtr OpenThread(uint access, bool inherit, uint id);
  [DllImport("kernel32.dll")] public static extern bool CloseHandle(IntPtr h);
  [DllImport("kernel32.dll")] public static extern int GetThreadDescription(IntPtr h, out IntPtr desc);
  [DllImport("kernel32.dll")] public static extern IntPtr LocalFree(IntPtr p);
  public static void Press(byte vk, bool up) {
    byte scan = (byte)MapVirtualKey(vk, 0);
    uint flags = (vk >= 0x25 && vk <= 0x28) ? 1u : 0u;
    if (up) flags |= 2u;
    keybd_event(vk, scan, flags, UIntPtr.Zero);
  }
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
        try { $t[$th.Id] = [pscustomobject]@{ Ms = $th.TotalProcessorTime.TotalMilliseconds; Name = [PerfNative]::Name($th.Id) } } catch { }
    }
    return $t
}

# One heavy job at a time on this PC.
$names = "saintsrow", "saintsrow_compat", "ninja", "clang", "clang++", "lld-link"
while (Get-Process -Name $names -ErrorAction SilentlyContinue) { Start-Sleep -Seconds 5 }

$vk = @{ Down = 0x28; Up = 0x26; Left = 0x25; Right = 0x27; Space = 0x20; Return = 0x0D; Escape = 0x1B }
$keyList = @($Keys -split "," | Where-Object { $_ } | ForEach-Object { $t, $n = $_ -split ":"; [pscustomobject]@{ T = [double]$t; Key = $n } })
$p = Start-Process -FilePath $Exe -ArgumentList $gameArgs -WorkingDirectory $Out -PassThru `
    -RedirectStandardOutput (Join-Path $Out "stdout.txt") -RedirectStandardError (Join-Path $Out "stderr.txt")
$t0 = Get-Date
if ($Affinity) { Start-Sleep -Milliseconds 300; $p.ProcessorAffinity = [IntPtr][Convert]::ToInt64($Affinity, 16) }
foreach ($k in $keyList) {
    while (((Get-Date) - $t0).TotalSeconds -lt $k.T -and -not $p.HasExited) { Start-Sleep -Milliseconds 100 }
    if ($p.HasExited) { break }
    $h = (Get-Process -Id $p.Id).MainWindowHandle
    [PerfNative]::keybd_event(0x12, 0, 0, [UIntPtr]::Zero); [PerfNative]::keybd_event(0x12, 0, 2, [UIntPtr]::Zero)
    [PerfNative]::SetForegroundWindow($h) | Out-Null
    Start-Sleep -Milliseconds 150
    if ([PerfNative]::GetForegroundWindow() -ne $h) { Write-Output ("{0}s key {1}: window not in front, skipped" -f $k.T, $k.Key); continue }
    $parts = $k.Key -split "\+"; $shift = $parts.Count -gt 1 -and $parts[0] -eq "Shift"; $n = $parts[-1]
    $code = if ($vk.ContainsKey($n)) { [byte]$vk[$n] } else { [byte][char]$n.ToUpper() }
    if ($shift) { [PerfNative]::Press(0xA0, $false); Start-Sleep -Milliseconds 50 }
    [PerfNative]::Press($code, $false); Start-Sleep -Milliseconds 200; [PerfNative]::Press($code, $true)
    if ($shift) { Start-Sleep -Milliseconds 50; [PerfNative]::Press(0xA0, $true) }
}
while (((Get-Date) - $t0).TotalSeconds -lt $Start -and -not $p.HasExited) { Start-Sleep -Milliseconds 200 }
if ($p.HasExited) { throw "game exited at $(((Get-Date) - $t0).TotalSeconds) s, code $($p.ExitCode)" }

& (Join-Path $PSScriptRoot "..\shot.ps1") -ProcessId $p.Id -Out (Join-Path $Out "shot_start.png") | Out-Null
$pm = "C:\Program Files\AMD\CNext\CNext\PresentMon-x64.exe"
$pmProc = $null
if (Test-Path $pm) {
    $pmArgs = "--process_id $($p.Id) --timed $Measure --terminate_after_timed --output_file `"$Out\presentmon.csv`" --no_console_stats --session_name SRPerf_$Label"
    $pmProc = Start-Process -FilePath $pm -ArgumentList $pmArgs -PassThru -WindowStyle Hidden `
        -RedirectStandardOutput (Join-Path $Out "presentmon_out.txt") -RedirectStandardError (Join-Path $Out "presentmon_err.txt")
}
$cpu0 = $p.TotalProcessorTime.TotalMilliseconds; $user0 = $p.UserProcessorTime.TotalMilliseconds
$th0 = Get-ThreadTimes $p; $w0 = Get-Date
# Other heavy work on the PC during the window makes the figures worthless: note it.
$busySeen = @{}; $nextCheck = Get-Date
while (((Get-Date) - $w0).TotalSeconds -lt $Measure -and -not $p.HasExited) {
    if ((Get-Date) -ge $nextCheck) {
        Get-Process -Name "ninja", "clang", "clang++", "lld-link", "cmake", "rexglue" -ErrorAction SilentlyContinue |
            ForEach-Object { $busySeen[$_.ProcessName] = 1 + [int]$busySeen[$_.ProcessName] }
        Get-Process -Name "saintsrow" -ErrorAction SilentlyContinue | Where-Object { $_.Id -ne $p.Id } |
            ForEach-Object { $busySeen["other saintsrow"] = 1 + [int]$busySeen["other saintsrow"] }
        $nextCheck = (Get-Date).AddSeconds(5)
    }
    Start-Sleep -Milliseconds 250
}
if ($p.HasExited) { throw "game exited during the measurement" }
$p.Refresh(); $cpu1 = $p.TotalProcessorTime.TotalMilliseconds; $user1 = $p.UserProcessorTime.TotalMilliseconds
$th1 = Get-ThreadTimes $p; $secs = ((Get-Date) - $w0).TotalSeconds
& (Join-Path $PSScriptRoot "..\shot.ps1") -ProcessId $p.Id -Out (Join-Path $Out "shot_end.png") | Out-Null
$ws = [math]::Round($p.WorkingSet64 / 1MB)
Stop-Process -Id $p.Id -Force
if ($pmProc) { $pmProc.WaitForExit(15000) | Out-Null }

# Summary.
$threads = foreach ($id in $th1.Keys) {
    $before = if ($th0.ContainsKey($id)) { $th0[$id].Ms } else { 0 }
    [pscustomobject]@{ Id = $id; Name = $th1[$id].Name; MsPerS = [math]::Round(($th1[$id].Ms - $before) / $secs, 1) }
}
$byName = $threads | Group-Object { if ($_.Name) { $_.Name -replace '\d+$', '#' } else { "(unnamed)" } } | ForEach-Object {
    [pscustomobject]@{ Name = $_.Name; Count = $_.Count; MsPerS = [math]::Round(($_.Group | Measure-Object MsPerS -Sum).Sum, 1) }
} | Sort-Object MsPerS -Descending
$frames = $null
if (Test-Path "$Out\presentmon.csv") {
    $rows = Import-Csv "$Out\presentmon.csv" | Where-Object { $_.FrameTime -ne "NA" }
    $ft = @($rows | ForEach-Object { [double]$_.FrameTime } | Sort-Object)
    if ($ft.Count -gt 10) {
        $pct = { param($q) $ft[[math]::Min($ft.Count - 1, [int][math]::Floor($q * $ft.Count))] }
        $busy = @($rows | Where-Object { $_.CPUBusy -ne "NA" } | ForEach-Object { [double]$_.CPUBusy })
        $gpu = @($rows | Where-Object { $_.GPUBusy -ne "NA" } | ForEach-Object { [double]$_.GPUBusy })
        $frames = [pscustomobject]@{
            Count = $ft.Count; MeanMs = [math]::Round(($ft | Measure-Object -Average).Average, 2)
            P50 = [math]::Round((& $pct 0.5), 2); P95 = [math]::Round((& $pct 0.95), 2); P99 = [math]::Round((& $pct 0.99), 2)
            Max = [math]::Round($ft[-1], 2); Over40 = @($ft | Where-Object { $_ -gt 40 }).Count
            CpuBusyMs = [math]::Round(($busy | Measure-Object -Average).Average, 2)
            GpuBusyMs = [math]::Round(($gpu | Measure-Object -Average).Average, 2)
        }
    }
}
$measureLines = @()
$log = Get-ChildItem (Join-Path $Out "logs") -Filter *.log -ErrorAction SilentlyContinue | Select-Object -First 1
if ($log) { $measureLines = @(Select-String -Path $log.FullName -Pattern "MEASURE" | ForEach-Object { $_.Line }) }
$summary = [pscustomobject]@{
    Label = $Label; Extra = $Extra; Affinity = $Affinity; Seconds = [math]::Round($secs, 1)
    OtherWork = (($busySeen.Keys | Sort-Object | ForEach-Object { "$_ x$($busySeen[$_])" }) -join ", ")
    ProcessCpuMsPerS = [math]::Round(($cpu1 - $cpu0) / $secs, 1); UserCpuMsPerS = [math]::Round(($user1 - $user0) / $secs, 1)
    WorkingSetMB = $ws; Frames = $frames; Threads = @($byName | Select-Object -First 15); Measure = $measureLines
}
$summary | ConvertTo-Json -Depth 4 | Set-Content (Join-Path $Out "summary.json")
$summary | ConvertTo-Json -Depth 4
