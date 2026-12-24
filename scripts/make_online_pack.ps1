# Makes the online pack, dist\SaintsReborn-Online.zip, from a build with the
# Epic SDK:
#   scripts\setup.ps1 -Eos <folder with SDK\ and eos.ini>
#   scripts\make_online_pack.ps1
# The pack holds SaintsRebornOnline.dll (the Epic part of the online layer,
# next to saintsrow.exe), the co-op DLL built with Epic, the Epic DLL, eos.ini
# and stamp.txt (online_stamp.ps1 of this source). Setup installs it only
# where its own source gives the same stamp, so upload it (replace the asset
# SaintsReborn-Online.zip of the GitHub release "online-pack") only once the
# source it was built from is on main; SaintsReborn-Setup --online-stamp <main
# checkout> shows the stamp main needs.
param([string]$Root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path)
$ErrorActionPreference = "Stop"
$dist = Join-Path $Root "dist"
$build = Join-Path $Root "build\game"
$files = @("SaintsRebornOnline.dll", "core\WhompaysCoop\WhompaysCoop.dll", "core\WhompaysCoop\eos.ini",
    "core\WhompaysCoop\eos\EOSSDK-Win64-Shipping.dll")
foreach ($f in $files) {
    if (-not (Test-Path (Join-Path $dist $f))) {
        throw "dist\$f is missing: run scripts\setup.ps1 -Eos <folder with SDK\ and eos.ini> first (eos.ini next to SDK\)"
    }
}
function Test-Contains([string]$Path, [string]$Text) {
    [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($Path)).Contains($Text)
}
if (-not (Test-Contains (Join-Path $dist "core\WhompaysCoop\WhompaysCoop.dll") "EOS_Platform_Create")) {
    throw "dist\core\WhompaysCoop\WhompaysCoop.dll was built without Epic: run scripts\setup.ps1 -Eos <folder>"
}
if (-not (Test-Contains (Join-Path $dist "SaintsRebornOnline.dll") "SrOnlineOpen")) {
    throw "dist\SaintsRebornOnline.dll is not the online layer's DLL"
}
# The DLLs in dist must be this build's (a dist from an older run would not fit the stamp).
foreach ($f in @("SaintsRebornOnline.dll", "WhompaysCoop.dll")) {
    $built = Join-Path $build $f
    $copied = if ($f -eq "WhompaysCoop.dll") { Join-Path $dist "core\WhompaysCoop\$f" } else { Join-Path $dist $f }
    if (-not (Test-Path $built) -or (Get-FileHash $built).Hash -ne (Get-FileHash $copied).Hash) {
        throw "dist's $f is not the one in build\game: run scripts\setup.ps1 -Eos <folder> again"
    }
}
$commit = (Select-String -Path (Join-Path $Root "scripts\setup.ps1") -Pattern '^\$SdkCommit = "([0-9a-f]+)"').Matches[0].Groups[1].Value
. (Join-Path $Root "scripts\online_stamp.ps1")
$stamp = Get-OnlineStamp $Root $commit

$zipPath = Join-Path $dist "SaintsReborn-Online.zip"
Remove-Item -Force -ErrorAction SilentlyContinue $zipPath
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::Open($zipPath, [IO.Compression.ZipArchiveMode]::Create)
try {
    $entry = $zip.CreateEntry("stamp.txt")
    $writer = New-Object IO.StreamWriter($entry.Open(), (New-Object Text.ASCIIEncoding))
    $writer.Write($stamp)
    $writer.Close()
    foreach ($f in $files) {
        # Forward slashes, as the zip format wants (Compress-Archive in
        # PowerShell 5.1 writes backslashes).
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, (Join-Path $dist $f), $f.Replace('\', '/'),
            [IO.Compression.CompressionLevel]::Optimal)
    }
} finally { $zip.Dispose() }
Write-Host "Online pack: $zipPath ($((Get-Item $zipPath).Length) bytes)"
Write-Host "Stamp: $stamp"
