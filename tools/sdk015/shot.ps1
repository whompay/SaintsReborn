# Saves a picture of one process's main window without bringing it to the front
# or taking the keyboard focus, so it works while someone is using the PC:
#   printwindow  PrintWindow with PW_RENDERFULLCONTENT: DWM draws the window,
#                flip-model Direct3D swap chains included (plain PrintWindow
#                leaves those blank), even under other windows.
#   wgc          Windows.Graphics.Capture reads the window's own surface from
#                DWM. Its C# helper is compiled only when it is needed.
#   screen       Brings the window to the front and copies it from the screen
#                (the old way). Only with -AllowFocus: Windows refuses the focus
#                while someone types in another program, and it takes their focus.
# auto tries printwindow, then wgc, then (with -AllowFocus) screen, and moves on
# when a method fails or gives a picture of one flat colour. Only the client
# area is kept. A minimised window is shown behind all other windows for the
# picture and minimised again afterwards.
#   shot.ps1 -ProcessId <pid> -Out <png> [-Method auto|printwindow|wgc|screen] [-AllowFocus]
# Prints "saved <png>" and exits 0. When every picture is one flat colour the
# first is still written and "blank picture" is printed, exit 2. No picture: exit 1.
param(
    [int]$ProcessId,
    [string]$Out,
    [ValidateSet("auto", "printwindow", "wgc", "screen")][string]$Method = "auto",
    [switch]$AllowFocus
)
$ErrorActionPreference = "Stop"

Add-Type -AssemblyName System.Drawing
if (-not ("ShotWin" -as [type])) {
    Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System; using System.Drawing; using System.Drawing.Imaging;
using System.Runtime.InteropServices; using System.Threading;
public static class ShotWin {
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
  [DllImport("user32.dll")] static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] static extern bool ClientToScreen(IntPtr h, ref POINT p);
  [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
  [DllImport("dwmapi.dll")] static extern int DwmGetWindowAttribute(IntPtr h, int attr, out RECT r, int size);
  [DllImport("user32.dll")] static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] static extern bool SetProcessDpiAwarenessContext(IntPtr ctx);
  [DllImport("user32.dll")] static extern IntPtr SetThreadDpiAwarenessContext(IntPtr ctx);
  [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint flags);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
  static readonly IntPtr PerMonitorV2 = new IntPtr(-4);

  // Pixel-exact coordinates: per-monitor DPI aware where Windows has it,
  // else SetProcessDPIAware as before. Each capture also sets it on its thread,
  // in case the process was already made DPI aware some other way.
  public static void DpiAware() {
    try { if (SetProcessDpiAwarenessContext(PerMonitorV2)) return; } catch (EntryPointNotFoundException) { }
    SetProcessDPIAware();
  }
  static IntPtr ThreadDpi() {
    try { return SetThreadDpiAwarenessContext(PerMonitorV2); } catch (EntryPointNotFoundException) { return IntPtr.Zero; }
  }
  static void ThreadDpiBack(IntPtr old) {
    if (old != IntPtr.Zero) try { SetThreadDpiAwarenessContext(old); } catch (EntryPointNotFoundException) { }
  }

  // The whole window as PrintWindow draws it (flags 2 = PW_RENDERFULLCONTENT),
  // on a worker thread so that a window that does not answer cannot hang us.
  public static Bitmap PrintWindowFull(IntPtr h, uint flags, int timeoutMs, out string why) {
    Bitmap result = null; string err = null;
    Thread t = new Thread(() => {
      IntPtr old = ThreadDpi();
      try {
        RECT w;
        if (!GetWindowRect(h, out w) || w.R <= w.L || w.B <= w.T) { err = "no window rectangle"; return; }
        Bitmap b = new Bitmap(w.R - w.L, w.B - w.T, PixelFormat.Format32bppRgb);
        bool ok;
        using (Graphics g = Graphics.FromImage(b)) {
          IntPtr dc = g.GetHdc();
          try { ok = PrintWindow(h, dc, flags); } finally { g.ReleaseHdc(dc); }
        }
        if (ok) result = b; else { b.Dispose(); err = "PrintWindow failed"; }
      } catch (Exception e) { err = e.Message; }
      finally { ThreadDpiBack(old); }
    });
    t.IsBackground = true; t.Start();
    if (!t.Join(timeoutMs)) { why = "the window did not answer in " + timeoutMs + " ms"; return null; }
    why = err; return result;
  }

  // The client area inside a picture of the whole window. The picture starts
  // at the window rectangle (PrintWindow) or, when its size says so, at the
  // visible frame without the invisible resize borders (Windows.Graphics.Capture).
  // exact = false: neither size matched, so the whole picture is returned.
  public static Rectangle ClientIn(IntPtr h, int picW, int picH, out bool exact) {
    exact = false;
    Rectangle all = new Rectangle(0, 0, picW, picH);
    IntPtr old = ThreadDpi();
    try {
      RECT c, w, f; POINT o = new POINT();
      if (!GetClientRect(h, out c) || !GetWindowRect(h, out w) || !ClientToScreen(h, ref o)) return all;
      int ox, oy;
      if (picW == w.R - w.L && picH == w.B - w.T) { ox = w.L; oy = w.T; }
      else if (DwmGetWindowAttribute(h, 9, out f, Marshal.SizeOf(typeof(RECT))) == 0   // DWMWA_EXTENDED_FRAME_BOUNDS
               && picW == f.R - f.L && picH == f.B - f.T) { ox = f.L; oy = f.T; }
      else return all;
      Rectangle r = new Rectangle(o.X - ox, o.Y - oy, c.R - c.L, c.B - c.T);
      r.Intersect(all);
      if (r.Width <= 0 || r.Height <= 0) return all;
      exact = true; return r;
    } finally { ThreadDpiBack(old); }
  }

  public static Bitmap Crop(Bitmap b, Rectangle r) {
    if (r.X == 0 && r.Y == 0 && r.Width == b.Width && r.Height == b.Height) return b;
    Bitmap c = b.Clone(r, PixelFormat.Format32bppRgb); b.Dispose(); return c;
  }

  // The client area copied from the screen: right only when nothing covers it.
  public static Bitmap ScreenClient(IntPtr h) {
    IntPtr old = ThreadDpi();
    try {
      RECT c; POINT o = new POINT();
      if (!GetClientRect(h, out c) || !ClientToScreen(h, ref o) || c.R <= 0 || c.B <= 0) return null;
      Bitmap b = new Bitmap(c.R, c.B, PixelFormat.Format32bppRgb);
      using (Graphics g = Graphics.FromImage(b)) g.CopyFromScreen(o.X, o.Y, 0, 0, b.Size);
      return b;
    } finally { ThreadDpiBack(old); }
  }

  // "#rrggbb" when every pixel is within 8 levels of one colour (a blank
  // picture), else null. 16x16 corner squares are left out: Windows 11 rounds
  // window corners, and Windows.Graphics.Capture keeps them.
  public static string FlatColour(Bitmap b) {
    BitmapData d = b.LockBits(new Rectangle(0, 0, b.Width, b.Height), ImageLockMode.ReadOnly, PixelFormat.Format32bppRgb);
    try {
      int corner = b.Width > 64 && b.Height > 64 ? 16 : 0;
      byte[] row = new byte[b.Width * 4];
      int[] lo = { 255, 255, 255 }, hi = { 0, 0, 0 };
      for (int y = 0; y < b.Height; y++) {
        Marshal.Copy(new IntPtr(d.Scan0.ToInt64() + (long)y * d.Stride), row, 0, row.Length);
        bool cornerRow = y < corner || y >= b.Height - corner;
        for (int x = 0; x < b.Width; x++) {
          if (cornerRow && (x < corner || x >= b.Width - corner)) continue;
          for (int k = 0; k < 3; k++) { int v = row[x * 4 + k]; if (v < lo[k]) lo[k] = v; if (v > hi[k]) hi[k] = v; }
        }
        if (hi[0] - lo[0] > 8 || hi[1] - lo[1] > 8 || hi[2] - lo[2] > 8) return null;
      }
      return string.Format("#{0:x2}{1:x2}{2:x2}", (lo[2] + hi[2]) / 2, (lo[1] + hi[1]) / 2, (lo[0] + hi[0]) / 2);
    } finally { b.UnlockBits(d); }
  }
}
'@
}

# Windows.Graphics.Capture from .NET Framework: WinRT types come from the
# system's own metadata (System32\WinMetadata), so no Windows SDK is needed.
$wgcSource = @'
using System; using System.Diagnostics; using System.Drawing; using System.Drawing.Imaging;
using System.Reflection; using System.Runtime.InteropServices;
using System.Runtime.InteropServices.WindowsRuntime; using System.Threading;
using Windows.Foundation; using Windows.Graphics.Capture; using Windows.Graphics.DirectX;
using Windows.Graphics.DirectX.Direct3D11; using Windows.Graphics.Imaging;
public static class ShotWgc {
  [ComImport, Guid("3628E81B-3CAC-4C60-B7F4-23CE0E0C3356"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
  interface IGraphicsCaptureItemInterop {
    IntPtr CreateForWindow([In] IntPtr window, [In] ref Guid iid);
    IntPtr CreateForMonitor([In] IntPtr monitor, [In] ref Guid iid);
  }
  [ComImport, Guid("5B0D3235-4DBA-4D44-865E-8F1D0E4FD04D"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
  interface IMemoryBufferByteAccess { void GetBuffer(out IntPtr buffer, out uint capacity); }
  [DllImport("d3d11.dll")] static extern int D3D11CreateDevice(IntPtr adapter, int driverType, IntPtr software, uint flags,
      IntPtr levels, uint levelCount, uint sdkVersion, out IntPtr device, out int level, out IntPtr context);
  [DllImport("d3d11.dll")] static extern int CreateDirect3D11DeviceFromDXGIDevice(IntPtr dxgiDevice, out IntPtr device);
  [DllImport("user32.dll")] static extern IntPtr SetThreadDpiAwarenessContext(IntPtr ctx);

  // The whole window (its visible frame, title bar included), taken on an
  // MTA worker thread; null and the reason when there is no picture.
  public static Bitmap Capture(IntPtr hwnd, int timeoutMs, out string why) {
    Bitmap result = null; string err = null;
    Notes = "";
    Thread t = new Thread(() => {
      try { SetThreadDpiAwarenessContext(new IntPtr(-4)); } catch (EntryPointNotFoundException) { }
      try { result = CaptureHere(hwnd, timeoutMs); }
      catch (Exception e) {
        while (e is AggregateException && e.InnerException != null) e = e.InnerException;
        err = e.GetType().Name + ": " + e.Message.Trim();
      }
    });
    t.IsBackground = true; t.SetApartmentState(ApartmentState.MTA); t.Start();
    if (!t.Join(timeoutMs + 5000)) { why = "timed out"; return null; }
    why = err; return result;
  }

  static Bitmap CaptureHere(IntPtr hwnd, int timeoutMs) {
    if (!GraphicsCaptureSession.IsSupported()) throw new NotSupportedException("Windows.Graphics.Capture is not available");
    IDirect3DDevice device = CreateDevice();
    GraphicsCaptureItem item = CreateItem(hwnd);
    using (Direct3D11CaptureFramePool pool = Direct3D11CaptureFramePool.CreateFreeThreaded(
               device, DirectXPixelFormat.B8G8R8A8UIntNormalized, 2, item.Size))
    using (GraphicsCaptureSession session = pool.CreateCaptureSession(item)) {
      Set(session, "IsCursorCaptureEnabled", false);   // no mouse pointer in the picture
      Set(session, "IsBorderRequired", false);         // no yellow frame round the window, where Windows allows it
      session.StartCapture();
      Stopwatch sw = Stopwatch.StartNew();
      while (true) {
        using (Direct3D11CaptureFrame frame = pool.TryGetNextFrame()) {
          if (frame != null) return ToBitmap(frame);
        }
        if (sw.ElapsedMilliseconds > timeoutMs) throw new TimeoutException("no frame in " + timeoutMs + " ms");
        Thread.Sleep(10);
      }
    }
  }

  static GraphicsCaptureItem CreateItem(IntPtr hwnd) {
    IGraphicsCaptureItemInterop interop =
        (IGraphicsCaptureItemInterop)WindowsRuntimeMarshal.GetActivationFactory(typeof(GraphicsCaptureItem));
    Guid iid = new Guid("79C3F95B-31F7-4EC2-A464-632EF5D30760");   // IGraphicsCaptureItem
    IntPtr p = interop.CreateForWindow(hwnd, ref iid);
    try { return (GraphicsCaptureItem)Marshal.GetObjectForIUnknown(p); } finally { Marshal.Release(p); }
  }

  static IDirect3DDevice CreateDevice() {
    IntPtr dev, ctx; int level;
    int hr = D3D11CreateDevice(IntPtr.Zero, 1, IntPtr.Zero, 0x20, IntPtr.Zero, 0, 7, out dev, out level, out ctx);   // hardware, BGRA support
    if (hr < 0) hr = D3D11CreateDevice(IntPtr.Zero, 5, IntPtr.Zero, 0x20, IntPtr.Zero, 0, 7, out dev, out level, out ctx);   // WARP
    Marshal.ThrowExceptionForHR(hr);
    try {
      Guid iidDxgiDevice = new Guid("54ec77fa-1377-44e6-8c32-88fd5f44c84c");
      IntPtr dxgi;
      Marshal.ThrowExceptionForHR(Marshal.QueryInterface(dev, ref iidDxgiDevice, out dxgi));
      try {
        IntPtr winrt;
        Marshal.ThrowExceptionForHR(CreateDirect3D11DeviceFromDXGIDevice(dxgi, out winrt));
        try { return (IDirect3DDevice)Marshal.GetObjectForIUnknown(winrt); } finally { Marshal.Release(winrt); }
      } finally { Marshal.Release(dxgi); }
    } finally { Marshal.Release(dev); if (ctx != IntPtr.Zero) Marshal.Release(ctx); }
  }

  // The frame's pixels via a CPU copy (SoftwareBitmap does the GPU read-back).
  static Bitmap ToBitmap(Direct3D11CaptureFrame frame) {
    using (SoftwareBitmap sb = Wait(SoftwareBitmap.CreateCopyFromSurfaceAsync(frame.Surface, BitmapAlphaMode.Premultiplied), 5000))
    using (BitmapBuffer bb = sb.LockBuffer(BitmapBufferAccessMode.Read))
    using (IMemoryBufferReference mem = bb.CreateReference()) {
      int w = Math.Min(frame.ContentSize.Width, sb.PixelWidth), h = Math.Min(frame.ContentSize.Height, sb.PixelHeight);
      if (w <= 0 || h <= 0) throw new InvalidOperationException("empty frame");
      BitmapPlaneDescription p = bb.GetPlaneDescription(0);
      IntPtr data; uint capacity;
      ((IMemoryBufferByteAccess)mem).GetBuffer(out data, out capacity);
      if ((long)p.StartIndex + (long)p.Stride * (h - 1) + w * 4 > capacity) throw new InvalidOperationException("frame buffer too small");
      Bitmap b = new Bitmap(w, h, PixelFormat.Format32bppRgb);
      BitmapData d = b.LockBits(new Rectangle(0, 0, w, h), ImageLockMode.WriteOnly, PixelFormat.Format32bppRgb);
      try {
        byte[] row = new byte[w * 4];
        for (int y = 0; y < h; y++) {
          Marshal.Copy(new IntPtr(data.ToInt64() + p.StartIndex + (long)y * p.Stride), row, 0, row.Length);
          Marshal.Copy(row, 0, new IntPtr(d.Scan0.ToInt64() + (long)y * d.Stride), row.Length);
        }
      } finally { b.UnlockBits(d); }
      return b;
    }
  }

  // Waits for a WinRT operation by polling, so no Task helpers are needed.
  static T Wait<T>(IAsyncOperation<T> op, int timeoutMs) {
    Stopwatch sw = Stopwatch.StartNew();
    while (op.Status == AsyncStatus.Started) {
      if (sw.ElapsedMilliseconds > timeoutMs) { op.Cancel(); throw new TimeoutException("frame copy took over " + timeoutMs + " ms"); }
      Thread.Sleep(2);
    }
    if (op.Status != AsyncStatus.Completed) {
      Exception e = op.ErrorCode;
      throw new InvalidOperationException("frame copy " + op.Status + (e != null ? ": " + e.Message : ""));
    }
    return op.GetResults();
  }

  // Newer session properties, set only where this Windows has them; the ones
  // it refused are listed in Notes.
  public static string Notes = "";
  static void Set(object o, string name, object value) {
    try {
      PropertyInfo p = o.GetType().GetProperty(name);
      if (p != null && p.CanWrite) { p.SetValue(o, value, null); return; }
    } catch { }
    Notes += (Notes.Length > 0 ? ", " : "") + name + " not set";
  }
}
'@

# Compiled with CodeDom rather than Add-Type, which refuses .winmd references.
function Import-ShotWgc {
    if ("ShotWgc" -as [type]) { return "" }
    $rt = [Runtime.InteropServices.RuntimeEnvironment]::GetRuntimeDirectory()
    $md = Join-Path $env:SystemRoot "System32\WinMetadata"
    $cp = New-Object System.CodeDom.Compiler.CompilerParameters
    $cp.GenerateInMemory = $true
    $cp.ReferencedAssemblies.AddRange([string[]]@("System.dll", "System.Drawing.dll"))
    foreach ($n in "System.Runtime", "System.Runtime.InteropServices.WindowsRuntime") {
        [void]$cp.ReferencedAssemblies.Add((Join-Path $rt "$n.dll"))
    }
    foreach ($n in "Windows.Foundation", "Windows.Graphics") { [void]$cp.ReferencedAssemblies.Add((Join-Path $md "$n.winmd")) }
    try {
        $res = (New-Object Microsoft.CSharp.CSharpCodeProvider).CompileAssemblyFromSource($cp, $wgcSource)
        $errs = @($res.Errors | Where-Object { -not $_.IsWarning } | ForEach-Object { "line $($_.Line): $($_.ErrorText)" })
        if ($errs) { return "helper did not compile: $($errs -join '; ')" }
        return ""
    } catch { return "helper did not compile: $($_.Exception.Message)" }
}

# One picture of the client area by one method, or $null; $why gets the reason,
# or notes about a picture.
function Get-ShotPicture([IntPtr]$h, [string]$m, [ref]$why) {
    $why.Value = ""
    $full = $null; $r = ""; $notes = @()
    switch ($m) {
        "printwindow" { $full = [ShotWin]::PrintWindowFull($h, 2, 5000, [ref]$r) }   # PW_RENDERFULLCONTENT
        "wgc" {
            $r = Import-ShotWgc
            if (-not $r) {
                $full = [ShotWgc]::Capture($h, 3000, [ref]$r)
                if ([ShotWgc]::Notes) { $notes += [ShotWgc]::Notes }   # IsBorderRequired not set: the yellow border showed
            }
        }
        "screen" {
            $prev = [ShotWin]::GetForegroundWindow()
            $front = $false
            for ($i = 1; $i -le 3 -and -not $front; $i++) {
                [ShotWin]::ShowWindow($h, 9) | Out-Null                                    # restore if minimised
                [ShotWin]::SetWindowPos($h, [IntPtr]::Zero, 40, 40, 0, 0, 0x0005) | Out-Null # onto the screen (no resize, no z-order change)
                [ShotWin]::keybd_event(0x12, 0, 0, [UIntPtr]::Zero); [ShotWin]::keybd_event(0x12, 0, 2, [UIntPtr]::Zero)   # Alt tap: lets a background process take the foreground
                [ShotWin]::SetForegroundWindow($h) | Out-Null
                for ($k = 0; $k -lt 12 -and -not $front; $k++) {
                    Start-Sleep -Milliseconds 100
                    $front = [ShotWin]::GetForegroundWindow() -eq $h
                }
            }
            if (-not $front) { $why.Value = "window not in front after 3 tries"; return $null }
            Start-Sleep -Milliseconds 300                                                   # a frame drawn in front
            $pic = [ShotWin]::ScreenClient($h)
            if ($prev -ne [IntPtr]::Zero -and $prev -ne $h) { [ShotWin]::SetForegroundWindow($prev) | Out-Null }   # hand the focus back if Windows lets us
            if (-not $pic) { $why.Value = "no client area" }
            return $pic
        }
    }
    if (-not $full) { $why.Value = (@($(if ($r) { $r } else { "no picture" })) + $notes) -join "; "; return $null }
    $exact = $false
    $rect = [ShotWin]::ClientIn($h, $full.Width, $full.Height, [ref]$exact)
    if (-not $exact) { $notes += "client area not found in the $($full.Width)x$($full.Height) picture; whole window kept" }
    $why.Value = $notes -join "; "
    return [ShotWin]::Crop($full, $rect)
}

$iconic = $false
$h = [IntPtr]::Zero
try {
    [ShotWin]::DpiAware()
    $Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
    $outDir = Split-Path $Out -Parent
    if ($outDir -and -not (Test-Path $outDir)) { New-Item -ItemType Directory -Force $outDir | Out-Null }
    $proc = Get-Process -Id $ProcessId -ErrorAction SilentlyContinue
    if (-not $proc) { Write-Output "no process $ProcessId"; exit 1 }
    $h = $proc.MainWindowHandle
    if ($h -eq [IntPtr]::Zero) { Write-Output "no window"; exit 1 }
    $methods = @(if ($Method -eq "auto") { "printwindow", "wgc"; if ($AllowFocus) { "screen" } } else { $Method })
    if ($methods -contains "screen" -and -not $AllowFocus) { Write-Output "screen takes the focus: add -AllowFocus"; exit 1 }

    # A minimised window has nothing to draw: show it behind every other window
    # without activating it, and give its game a moment to draw a frame.
    $iconic = [ShotWin]::IsIconic($h) -and $Method -ne "screen"
    if ($iconic) {
        [ShotWin]::SetWindowPos($h, [IntPtr]1, 0, 0, 0, 0, 0x0013) | Out-Null   # HWND_BOTTOM; no size, move or activation
        [ShotWin]::ShowWindow($h, 4) | Out-Null                                 # SW_SHOWNOACTIVATE
        [ShotWin]::SetWindowPos($h, [IntPtr]1, 0, 0, 0, 0, 0x0013) | Out-Null
        Start-Sleep -Milliseconds 800
    }

    $blank = $null; $blankNote = ""
    foreach ($m in $methods) {
        $why = ""
        $pic = Get-ShotPicture $h $m ([ref]$why)
        if (-not $pic) { Write-Output "${m}: $why"; continue }
        if ($why) { Write-Output "${m}: $why" }
        $flat = [ShotWin]::FlatColour($pic)
        if ($flat) {
            Write-Output "${m}: blank picture (all $flat)"
            if ($blank) { $pic.Dispose() } else { $blank = $pic; $blankNote = "$m, all $flat" }
            continue
        }
        $pic.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png)
        Write-Output ("picture by {0}, {1}x{2}" -f $m, $pic.Width, $pic.Height)
        $pic.Dispose(); if ($blank) { $blank.Dispose() }
        Write-Output "saved $Out"
        exit 0
    }
    if ($blank) {
        $blank.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png); $blank.Dispose()
        Write-Output "blank picture: $Out ($blankNote)"
        exit 2
    }
    Write-Output "no picture"
    exit 1
} catch {
    Write-Output "shot failed: $($_.Exception.Message)"
    exit 1
} finally {
    if ($iconic) { [ShotWin]::ShowWindow($h, 7) | Out-Null }   # SW_SHOWMINNOACTIVE: minimised again
}
