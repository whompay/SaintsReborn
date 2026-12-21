# Version stamp of the online pack (the Epic-enabled SDK modules + co-op DLL):
# a hash of the SDK commit and of every source those DLLs are built from that
# the game build also uses (the SDK patch series, the co-op sources, the mod
# headers). Setup installs the pack only when its stamp matches the source it
# just built, so the pack's DLLs always fit the rest of the game; a pack for
# another SDK version never matches. Line endings are ignored (CR bytes
# dropped), so a CRLF and an LF checkout match. Hidden files count, extensions
# ignore case and the files are sorted by character code, the same as the
# Setup app (installer/src/online.rs).
function Get-OnlineStamp([string]$Root, [string]$SdkCommit) {
    $files = @(Get-ChildItem -Recurse -File -Force (Join-Path $Root "tools\sdk015\sdk-patches") |
        Where-Object { $_.Extension -eq ".patch" } | ForEach-Object { $_.FullName })
    $files += @(Get-ChildItem -File -Force (Join-Path $Root "core\WhompaysCoop") |
        Where-Object { $_.Extension -eq ".cpp" -or $_.Extension -eq ".h" } | ForEach-Object { $_.FullName })
    $files += @(Get-ChildItem -File -Force (Join-Path $Root "modding\include") |
        Where-Object { $_.Extension -eq ".h" } | ForEach-Object { $_.FullName })
    $latin1 = [Text.Encoding]::GetEncoding(28591)
    $text = New-Object Text.StringBuilder
    [void]$text.Append("sdk $SdkCommit`n")
    $rootFull = (Resolve-Path $Root).Path.TrimEnd('\')
    $byKey = @{}
    foreach ($f in $files) { $byKey[$f.Substring($rootFull.Length).ToLowerInvariant()] = $f }
    $keys = [string[]]@($byKey.Keys)
    [Array]::Sort($keys, [StringComparer]::Ordinal)
    foreach ($key in $keys) {
        $f = $byKey[$key]
        $rel = $key.TrimStart('\').Replace('\', '/')
        [void]$text.Append("== $rel ==`n")
        [void]$text.Append($latin1.GetString([IO.File]::ReadAllBytes($f)).Replace("`r", ""))
    }
    $sha = [Security.Cryptography.SHA256]::Create()
    ($sha.ComputeHash($latin1.GetBytes($text.ToString())) | ForEach-Object { $_.ToString("x2") }) -join ""
}
