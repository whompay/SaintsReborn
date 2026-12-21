# SDK v0.15 port benchmark: the checks every benchmark script makes before it writes or deletes anything.
# - A benchmark folder is one bench_setup.ps1 made (marker below); a results folder is one bench_run.ps1 made under
#   build\bench (its own marker). Only a new folder or one with the right marker is written to or deleted.
# - The installed game (C:\Games\SaintsReborn and everything in it) is never one, under any name: a path is resolved
#   once against PowerShell's current folder, made canonical by Windows (8.3 names, junctions, symbolic links, subst
#   drives and \\?\ resolve to the real folder) and its folders are also compared with the install by file ID (which
#   catches \\localhost\C$ and the like). Scripts then use only the resolved string, with -LiteralPath.
# - Deleting walks the tree itself and removes a link without entering it (Windows PowerShell's Remove-Item -Recurse
#   follows junctions).
$script:BenchMarker = "sr_benchmark_folder.txt"
$script:BenchResultsMarker = "sr_benchmark_results.txt"
$script:InstalledGame = "C:\Games\SaintsReborn"

if (-not ("BenchPathNative" -as [type])) {
    Add-Type @'
using System; using System.Runtime.InteropServices; using System.Text;
public static class BenchPathNative {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
  static extern IntPtr CreateFileW(string name, uint access, uint share, IntPtr security, uint disposition, uint flags, IntPtr template);
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
  static extern uint GetFinalPathNameByHandleW(IntPtr handle, StringBuilder path, uint length, uint flags);
  [StructLayout(LayoutKind.Sequential)]
  struct Info { public uint Attributes; public long Created, Accessed, Written; public uint Serial, SizeHigh, SizeLow, Links, IndexHigh, IndexLow; }
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool GetFileInformationByHandle(IntPtr handle, out Info info);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
  static IntPtr Open(string path) {  // FILE_READ_ATTRIBUTES, share all, OPEN_EXISTING, BACKUP_SEMANTICS (folders)
    return CreateFileW(path, 0x80, 7, IntPtr.Zero, 3, 0x02000000, IntPtr.Zero);
  }
  // The path Windows resolves an existing file or folder to, without the \\?\ prefix; null when it cannot be opened.
  public static string FinalPath(string path) {
    IntPtr h = Open(path);
    if (h == new IntPtr(-1)) return null;
    try {
      var sb = new StringBuilder(1024);
      uint n = GetFinalPathNameByHandleW(h, sb, (uint)sb.Capacity, 0);
      if (n == 0 || n >= sb.Capacity) return null;
      string s = sb.ToString();
      if (s.StartsWith(@"\\?\UNC\")) return @"\\" + s.Substring(8);
      if (s.StartsWith(@"\\?\")) return s.Substring(4);
      return s;
    } finally { CloseHandle(h); }
  }
  // Volume serial and file index of an existing file or folder; null when it cannot be opened.
  public static string FileId(string path) {
    IntPtr h = Open(path);
    if (h == new IntPtr(-1)) return null;
    try {
      Info info;
      return GetFileInformationByHandle(h, out info) ? info.Serial + ":" + info.IndexHigh + ":" + info.IndexLow : null;
    } finally { CloseHandle(h); }
  }
}
'@
}

# $Path made absolute against PowerShell's current folder (as Test-Path and Remove-Item see it), without a trailing
# separator.
function Resolve-BenchPath([string]$Path) {
    $full = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path)
    $trimmed = $full.TrimEnd("\", "/")
    if ($trimmed -match '^[A-Za-z]:$') { return $trimmed + "\" }
    return $trimmed
}

# The canonical form of an absolute path: its nearest existing part as Windows resolves it, plus the rest.
function Get-BenchCanonicalPath([string]$Full) {
    $existing = $Full
    $rest = @()
    while ($existing -and -not [BenchPathNative]::FinalPath($existing)) {
        $parent = Split-Path -Parent $existing
        if (-not $parent -or $parent -eq $existing) { return $Full }
        $rest = @(Split-Path -Leaf $existing) + $rest
        $existing = $parent
    }
    $canonical = [BenchPathNative]::FinalPath($existing)
    foreach ($part in $rest) { $canonical = Join-Path $canonical $part }
    return $canonical.TrimEnd("\", "/")
}

function Test-BenchUnder([string]$Path, [string]$Root) {
    $Root = $Root.TrimEnd("\", "/")
    return $Path -ieq $Root -or $Path.StartsWith($Root + "\", [System.StringComparison]::OrdinalIgnoreCase)
}

# Throws unless $Path is outside the installed game under every name; returns the resolved path.
function Assert-NotInstalledGame([string]$Path) {
    $full = Resolve-BenchPath $Path
    $canonical = Get-BenchCanonicalPath $full
    $gameCanonical = Get-BenchCanonicalPath (Resolve-BenchPath $script:InstalledGame)
    foreach ($p in @($full, $canonical)) {
        if ((Test-BenchUnder $p $script:InstalledGame) -or (Test-BenchUnder $p $gameCanonical)) {
            throw "refused: $Path is the installed game ($script:InstalledGame) or inside it"
        }
    }
    $gameId = [BenchPathNative]::FileId($script:InstalledGame)
    if ($gameId) {
        $p = $canonical
        while ($p) {
            if ([BenchPathNative]::FileId($p) -eq $gameId) {
                throw "refused: $Path is the installed game ($script:InstalledGame) under another name"
            }
            $parent = Split-Path -Parent $p
            if (-not $parent -or $parent -eq $p) { break }
            $p = $parent
        }
    }
    return $full
}

# Throws unless $Path is outside the install and new, empty, or holding $Marker; returns the resolved path.
function Assert-BenchTarget([string]$Path, [string]$Marker = $script:BenchMarker) {
    $full = Assert-NotInstalledGame $Path
    if ((Test-Path -LiteralPath $full) -and (Get-ChildItem -LiteralPath $full -Force | Select-Object -First 1) -and
        -not (Test-Path -LiteralPath (Join-Path $full $Marker))) {
        throw "refused: $full is not empty and has no $Marker, so these scripts did not make it"
    }
    return $full
}

# Throws unless $Path is outside the install and holds the benchmark folder marker; returns the resolved path.
function Assert-BenchFolder([string]$Path) {
    $full = Assert-NotInstalledGame $Path
    if (-not (Test-Path -LiteralPath (Join-Path $full $script:BenchMarker))) {
        throw "refused: $full has no $($script:BenchMarker), so bench_setup.ps1 did not make it"
    }
    return $full
}

# Deletes a resolved folder tree: a junction or symbolic link inside it is removed as a link, never entered.
function Remove-BenchTree([string]$Full) {
    $item = Get-Item -LiteralPath $Full -Force -ErrorAction SilentlyContinue
    if (-not $item) { return }
    if ($item.Attributes -band [System.IO.FileAttributes]::ReparsePoint) {
        if ($item.PSIsContainer) { [System.IO.Directory]::Delete($Full, $false) } else { [System.IO.File]::Delete($Full) }
        return
    }
    if ($item.PSIsContainer) {
        foreach ($child in Get-ChildItem -LiteralPath $Full -Force) { Remove-BenchTree $child.FullName }
        [System.IO.Directory]::Delete($Full, $false)
    } else {
        $item.Attributes = [System.IO.FileAttributes]::Normal
        [System.IO.File]::Delete($Full)
    }
}
