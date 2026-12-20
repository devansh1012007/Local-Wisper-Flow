param(
    [string]$Executable = "build/Release/LocalWisperFlow.exe",
    [string]$Output = "docs/screenshots/lwf-desktop.png"
)

$ErrorActionPreference = "Stop"

Add-Type -AssemblyName System.Drawing
Add-Type -TypeDefinition @"
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;

public static class WindowCapture {
    [StructLayout(LayoutKind.Sequential)]
    public struct RECT { public int Left; public int Top; public int Right; public int Bottom; }

    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr hwnd, out RECT rect);

    [DllImport("user32.dll")]
    public static extern bool SetForegroundWindow(IntPtr hwnd);

    [DllImport("user32.dll")]
    public static extern bool ShowWindow(IntPtr hwnd, int command);

    public static void SaveWindow(IntPtr hwnd, string path) {
        RECT r;
        if (!GetWindowRect(hwnd, out r)) throw new InvalidOperationException("GetWindowRect failed.");
        int width = r.Right - r.Left;
        int height = r.Bottom - r.Top;
        if (width < 320 || height < 240) throw new InvalidOperationException("Application window is too small to capture.");
        using (var bitmap = new Bitmap(width, height, PixelFormat.Format32bppArgb))
        using (var graphics = Graphics.FromImage(bitmap)) {
            graphics.CopyFromScreen(r.Left, r.Top, 0, 0, new Size(width, height), CopyPixelOperation.SourceCopy);
            bitmap.Save(path, ImageFormat.Png);
        }
    }
}
"@

$exePath = Join-Path (Get-Location) $Executable
if (-not (Test-Path $exePath)) { throw "Local WisperFlow executable not found: $exePath" }

$process = Start-Process -FilePath $exePath -PassThru
try {
    $deadline = (Get-Date).AddSeconds(90)
    $handle = [IntPtr]::Zero
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Seconds 2
        $process.Refresh()
        if ($process.HasExited) { throw "Local WisperFlow exited before opening its desktop window (exit code $($process.ExitCode))." }
        $handle = $process.MainWindowHandle
        if ($handle -ne [IntPtr]::Zero) { break }
    }
    if ($handle -eq [IntPtr]::Zero) { throw "Could not find the Local WisperFlow main window within 90 seconds." }

    [WindowCapture]::ShowWindow($handle, 9) | Out-Null
    [WindowCapture]::SetForegroundWindow($handle) | Out-Null
    Start-Sleep -Seconds 4

    $dir = Split-Path -Parent $Output
    if ($dir) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    [WindowCapture]::SaveWindow($handle, (Join-Path (Get-Location) $Output))
    $item = Get-Item $Output
    if ($item.Length -lt 10000) { throw "Captured image is unexpectedly small ($($item.Length) bytes)." }
    Write-Host "[capture] Saved actual Local WisperFlow window: $($item.FullName) ($($item.Length) bytes)"
}
finally {
    if ($process -and -not $process.HasExited) {
        Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
    }
}
