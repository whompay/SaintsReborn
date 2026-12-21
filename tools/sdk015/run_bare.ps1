# SDK v0.15 port: boot a title build for a fixed time, keep its log and
# pictures of its window. The game is read from -Game, read-only (v0.15 mounts a
# game folder read-only unless title.game_writable is set, and it is forced off
# here). Config, logs, saves and caches all go to -Out, which is also app.root.
#   run_bare.ps1 -Game <game folder> -Out <test folder> [-Seconds 90] [-Shots 20,45,80]
#                [-Keys 25:Down,27:Space] [-Extra --hid.mnk_mode=true,--log.level=info]
#                [-Exe <saintsrow.exe>] [-Prepare <installed dist folder>] [-Close]
# -Exe: the exe to run (default: the bare title from stage1.ps1; the project
# build is build\sdk015-project\game\saintsrow.exe from build_project.ps1).
# -Prepare: copy into -Out what a test of the project build needs from an
# installed game's dist folder (copies, never links; the dist folder is only
# read): the core parts, player_name.txt, kbm_ui.bin, the newest save and the
# profile settings.
# -Keys: "<second>:<key>" presses sent to the game window (keys: Down, Up, Left,
# Right, Space, Return, Escape, Back, Tab, F1-F12, a letter or digit,
# optionally "Shift+" first, optionally "~<ms>" after to hold it longer than 200 ms). With
# hid.mnk_mode on, Space = A, Return = Start, the arrows move the left stick
# Shift+arrows are the D-pad (menus move with the D-pad), L = X, P = Y.
# -Close: at the end, close the window as a player would (the game's shutdown
# runs) instead of ending the process; ended anyway after 20 s.
param(
    [Parameter(Mandatory = $true)][string]$Game,
    [Parameter(Mandatory = $true)][string]$Out,
    [int]$Seconds = 90,
    [string]$Shots = "20,45,80",
    [string]$Keys = "",
    [string]$Extra = "",
    [string]$Exe = "",
    [string]$Prepare = "",
    [switch]$Close
)
# Lists come in as comma-separated strings so `powershell -File` can pass them.
$shotList = @($Shots -split "," | Where-Object { $_ } | ForEach-Object { [int]$_ })
$keyList = @($Keys -split "," | Where-Object { $_ })
$extraList = @($Extra -split "," | Where-Object { $_ })
$ErrorActionPreference = "Stop"
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
if (-not $Exe) { $Exe = Join-Path $Root "build\sdk015-bare\out\saintsrow.exe" }
if (-not (Test-Path $Exe)) { throw "$Exe not built (stage1.ps1 / stage5.ps1 / build_project.ps1)" }
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path

if ($Prepare) {
    $dist = (Resolve-Path $Prepare).Path
    if (Test-Path (Join-Path $dist "core")) {
        Copy-Item -Recurse -Force (Join-Path $dist "core") $Out
    }
    foreach ($f in "player_name.txt", "kbm_ui.bin") {
        if (Test-Path (Join-Path $dist $f)) { Copy-Item -Force (Join-Path $dist $f) $Out }
    }
    # Saves: the v0.10 layout keeps them in the game folder; v0.15 in app.user_root.
    $saves = Join-Path $dist "game\B13EBABEBABEBABE\545107D1\00000001"
    $newest = Get-ChildItem -Directory $saves -ErrorAction SilentlyContinue | Sort-Object LastWriteTime | Select-Object -Last 1
    if ($newest) {
        $to = Join-Path $Out "user\B13EBABEBABEBABE\545107D1\00000001"
        New-Item -ItemType Directory -Force $to | Out-Null
        Copy-Item -Recurse -Force $newest.FullName $to
    }
    $profile = Get-ChildItem -Directory (Join-Path $dist "game\545107D1\profile") -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($profile) {
        $to = Join-Path $Out "user\545107D1\profile\User"
        New-Item -ItemType Directory -Force $to | Out-Null
        Copy-Item -Force (Join-Path $profile.FullName "*") $to
    }
    Write-Output ("prepared {0}: core, player_name.txt, kbm_ui.bin, save {1}" -f $Out, $(if ($newest) { $newest.Name } else { "none" }))
}

$gameArgs = @(
    "--app.root=$Out",
    "--app.config_file=$Out\saintsrow.toml",
    "--app.log_root=$Out\logs",
    "--app.user_root=$Out\user",
    "--app.cache_root=$Out\cache",
    "--title.game_root=$Game",
    "--title.game_writable=false",
    "--title.game_vfs_write_overlay=$Out\game_writes",
    "--ui.fullscreen=false",
    "--ui.window_width=1280",
    "--ui.window_height=720"
) + $extraList
"$Exe $($gameArgs -join ' ')" | Set-Content (Join-Path $Out "command.txt")

$vk = @{ Down = 0x28; Up = 0x26; Left = 0x25; Right = 0x27; Space = 0x20; Return = 0x0D; Escape = 0x1B; Back = 0x08; Tab = 0x09 }
foreach ($n in 1..12) { $vk["F$n"] = 0x6F + $n }  # F1 = 0x70
$events = @()
foreach ($k in $shotList) { $events += [pscustomobject]@{ T = [double]$k; Kind = "shot"; Key = "" } }
foreach ($k in $keyList) { $t, $n = $k -split ":"; $events += [pscustomobject]@{ T = [double]$t; Kind = "key"; Key = $n } }
$events = $events | Sort-Object T
Add-Type @'
using System; using System.Runtime.InteropServices;
public class Keys {
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
  [DllImport("user32.dll")] public static extern uint MapVirtualKey(uint code, uint type);
  // SDL reads the scan code, so send it, and mark the arrow keys as extended
  // keys (without the flag they arrive as the numpad keys).
  public static void Press(byte vk, bool up) {
    byte scan = (byte)MapVirtualKey(vk, 0);
    uint flags = (vk >= 0x25 && vk <= 0x28) ? 1u : 0u;
    if (up) flags |= 2u;
    keybd_event(vk, scan, flags, UIntPtr.Zero);
  }
}
'@

# One heavy job at a time on this PC: wait while another game or a build runs
# (another copy of the game would also hold the foreground and eat the keys).
$waited = $false
while (Get-Process -Name saintsrow, saintsrow_compat, ninja, clang, "clang++", lld-link -ErrorAction SilentlyContinue) {
    if (-not $waited) { Write-Output "waiting for another game / build to finish..."; $waited = $true }
    Start-Sleep -Seconds 5
}

$p = Start-Process -FilePath $Exe -ArgumentList $gameArgs -WorkingDirectory $Out -PassThru `
    -RedirectStandardOutput (Join-Path $Out "stdout.txt") -RedirectStandardError (Join-Path $Out "stderr.txt")
$t0 = Get-Date
foreach ($e in $events) {
    while (((Get-Date) - $t0).TotalSeconds -lt $e.T) {
        if ($p.HasExited) { break }
        Start-Sleep -Milliseconds 100
    }
    if ($p.HasExited) { break }
    if ($e.Kind -eq "shot") {
        & (Join-Path $PSScriptRoot "shot.ps1") -ProcessId $p.Id -Out (Join-Path $Out ("shot_{0:d3}s.png" -f [int]$e.T))
    } else {
        $h = (Get-Process -Id $p.Id).MainWindowHandle
        [Keys]::keybd_event(0x12, 0, 0, [UIntPtr]::Zero); [Keys]::keybd_event(0x12, 0, 2, [UIntPtr]::Zero)
        [Keys]::SetForegroundWindow($h) | Out-Null
        Start-Sleep -Milliseconds 150
        if ([Keys]::GetForegroundWindow() -ne $h) { Write-Output ("{0}s key {1}: window not in front, skipped" -f $e.T, $e.Key); continue }
        # "Shift+Down" holds Shift around the key (the default D-pad binding).
        $parts = $e.Key -split "\+"
        $shift = $parts.Count -gt 1 -and $parts[0] -eq "Shift"
        # "E~800" holds the key 800 ms (default 200).
        $name, $holdText = $parts[-1] -split "~"
        $hold = if ($holdText) { [int]$holdText } else { 200 }
        $code = if ($vk.ContainsKey($name)) { [byte]$vk[$name] } elseif ($name -match '^[A-Za-z0-9]$') { [byte][char]$name.ToUpper() } else { throw "unknown key $name" }
        if ($shift) { [Keys]::Press(0xA0, $false); Start-Sleep -Milliseconds 50 }   # left Shift
        [Keys]::Press($code, $false); Start-Sleep -Milliseconds $hold
        [Keys]::Press($code, $true)
        if ($shift) { Start-Sleep -Milliseconds 50; [Keys]::Press(0xA0, $true) }
        Write-Output ("{0}s key {1}" -f $e.T, $e.Key)
    }
}
while (-not $p.HasExited -and ((Get-Date) - $t0).TotalSeconds -lt $Seconds) { Start-Sleep -Milliseconds 250 }
if ($p.HasExited) {
    Write-Output ("exited by itself after {0:n1} s, code {1}" -f ((Get-Date) - $t0).TotalSeconds, $p.ExitCode)
} elseif ($Close) {
    $closing = Get-Date
    $p.CloseMainWindow() | Out-Null
    if ($p.WaitForExit(20000)) {
        Write-Output ("closed after {0} s: exited {1:n1} s later, code {2}" -f $Seconds, ((Get-Date) - $closing).TotalSeconds, $p.ExitCode)
    } else {
        Stop-Process -Id $p.Id -Force
        Write-Output "closed after $Seconds s: still running 20 s later; stopped"
    }
} else {
    Stop-Process -Id $p.Id -Force
    Write-Output "still running after $Seconds s; stopped"
}
