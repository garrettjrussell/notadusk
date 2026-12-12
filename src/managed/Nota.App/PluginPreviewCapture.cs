// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// Browser ▸ right-click a plug-in ▸ Capture (or Snap new) preview image: takes the picture by
// hand, to replace the first one or for an editor the automatic capture (the engine's, on first
// open) comes back blank for — GPU-drawn windows like TAL's. It finds the plug-in on a track of the open project, opens its window
// if it's closed (and closes it again), brings it to the front, waits for it to draw and copies
// it, GPU content included, into PluginPreviewCache.
// Windows only: elsewhere the automatic capture already reads GPU-drawn editors.

using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Media.Imaging;
using Avalonia.Platform;
using Nota.Application;

namespace Nota.App;

internal static class PluginPreviewCapture
{
    public enum Result { Ok, NotOnATrack, NoWindow, Failed, Unsupported }

    /// <summary>Captures <paramref name="pluginId"/>'s window into the preview cache.</summary>
    public static async Task<Result> CaptureAsync(IAudioEngine engine, string pluginId, string name)
    {
        if (!OperatingSystem.IsWindows()) return Result.Unsupported;
        if (!FindOnTrack(engine, pluginId, out int track, out int device)) return Result.NotOnATrack;
        bool wasOpen = true;
        try
        {
            wasOpen = engine.PluginEditorIsOpen(track, device);
            if (!wasOpen) engine.OpenPluginEditor(track, device);
            await Task.Delay(wasOpen ? 150 : 1200);   // a fresh editor needs a moment to draw
            string title = engine.DeviceName(track, device);
            IntPtr hwnd = title.Length > 0 ? FindEditorWindow(title) : IntPtr.Zero;
            if (hwnd == IntPtr.Zero) hwnd = FindEditorWindow(name);   // the track's device can be renamed
            if (hwnd == IntPtr.Zero) return Result.NoWindow;
            SetForegroundWindow(hwnd);
            BringWindowToTop(hwnd);
            await Task.Delay(350);                     // let it repaint in front
            // An effect's window draws its own title bar (with Nota's Mix knob) inside the client
            // area: leave it out of the picture.
            int bar = device >= 0 && engine.DevicePluginMix(track, device) >= 0 ? TitleBarHeight : 0;
            byte[]? png = null;
            for (int attempt = 0; attempt < 5 && png is null; attempt++)   // null while the editor is still blank
            {
                if (attempt > 0) await Task.Delay(700);
                png = CaptureClient(hwnd, bar);
            }
            if (png is null) return Result.Failed;
            return PluginPreviewCache.SetFromBytes(pluginId, png) ? Result.Ok : Result.Failed;
        }
        catch { return Result.Failed; }
        finally { if (!wasOpen) try { engine.ClosePluginEditor(track, device); } catch { } }
    }

    // The first track (instrument, then effects; Master last) that holds the plug-in.
    private static bool FindOnTrack(IAudioEngine engine, string pluginId, out int track, out int device)
    {
        for (int i = 0; i < engine.TrackCount; i++)
        {
            if (!engine.TryGetTrackInfo(i, out var ti)) continue;
            if (ti.IsInstrument && PluginPreviewCache.SamePlugin(engine.TrackInstrumentPluginId(ti.Id), pluginId)) { track = ti.Id; device = -1; return true; }
            int n = engine.TrackDeviceCount(ti.Id);
            for (int d = 0; d < n; d++)
                if (PluginPreviewCache.SamePlugin(engine.TrackDevicePluginId(ti.Id, d), pluginId)) { track = ti.Id; device = d; return true; }
        }
        int m = engine.MasterTrackId, mc = engine.TrackDeviceCount(m);
        for (int d = 0; d < mc; d++)
            if (PluginPreviewCache.SamePlugin(engine.TrackDevicePluginId(m, d), pluginId)) { track = m; device = d; return true; }
        track = device = 0;
        return false;
    }

    // A visible top-level JUCE window of this process titled with the plug-in's name.
    private static IntPtr FindEditorWindow(string title)
    {
        uint pid = (uint)Environment.ProcessId;
        IntPtr exact = IntPtr.Zero, partial = IntPtr.Zero;
        EnumWindows((h, _) =>
        {
            if (!IsWindowVisible(h)) return true;
            GetWindowThreadProcessId(h, out uint owner);
            if (owner != pid) return true;
            var cls = new StringBuilder(64);
            GetClassName(h, cls, cls.Capacity);
            if (!cls.ToString().StartsWith("JUCE", StringComparison.Ordinal)) return true;
            var text = new StringBuilder(256);
            GetWindowText(h, text, text.Capacity);
            string t = text.ToString();
            if (string.Equals(t, title, StringComparison.OrdinalIgnoreCase)) { exact = h; return false; }
            if (partial == IntPtr.Zero && t.Length > 0 && (t.Contains(title, StringComparison.OrdinalIgnoreCase) || title.Contains(t, StringComparison.OrdinalIgnoreCase)))
                partial = h;
            return true;
        }, IntPtr.Zero);
        return exact != IntPtr.Zero ? exact : partial;
    }

    // The drawn title bar of an effect's window (PluginEditorWindow, setTitleBarHeight in the engine).
    private const int TitleBarHeight = 34;

    // The window's client area as PNG: drawn by the window itself, so nothing lying over it gets
    // in; a GPU-drawn editor comes back blank that way, and is copied from the screen instead.
    private static byte[]? CaptureClient(IntPtr hwnd, int trimTop)
        => CaptureClient(hwnd, trimTop, fromScreen: false) ?? CaptureClient(hwnd, trimTop, fromScreen: true);

    private static byte[]? CaptureClient(IntPtr hwnd, int trimTop, bool fromScreen)
    {
        if (!GetClientRect(hwnd, out var rc)) return null;
        int w = rc.Right - rc.Left, h = rc.Bottom - rc.Top;
        int top = trimTop > 0 ? (int)Math.Round(trimTop * Math.Max(96u, GetDpiForWindow(hwnd)) / 96.0) : 0;
        if (w <= 0 || h - top <= 0) return null;
        var origin = new POINT();
        ClientToScreen(hwnd, ref origin);

        IntPtr screen = GetDC(IntPtr.Zero), mem = CreateCompatibleDC(screen), bmp = CreateCompatibleBitmap(screen, w, h);
        IntPtr old = SelectObject(mem, bmp);
        var pixels = new int[w * h];
        try
        {
            bool drawn = fromScreen
                ? BitBlt(mem, 0, 0, w, h, screen, origin.X, origin.Y, SRCCOPY)
                : PrintWindow(hwnd, mem, PW_CLIENTONLY | PW_RENDERFULLCONTENT);
            if (!drawn) return null;
            SelectObject(mem, old);
            var bi = new BITMAPINFOHEADER
            {
                biSize = Marshal.SizeOf<BITMAPINFOHEADER>(), biWidth = w, biHeight = -h,   // top-down
                biPlanes = 1, biBitCount = 32, biCompression = 0,
            };
            if (GetDIBits(mem, bmp, 0, (uint)h, pixels, ref bi, 0) == 0) return null;
        }
        finally
        {
            DeleteObject(bmp);
            DeleteDC(mem);
            ReleaseDC(IntPtr.Zero, screen);
        }

        if (top > 0) { pixels = pixels[(top * w)..]; h -= top; }
        if (IsBlank(pixels, w, h)) return null;
        for (int i = 0; i < pixels.Length; i++) pixels[i] |= unchecked((int)0xFF000000);   // opaque
        using var wb = new WriteableBitmap(new PixelSize(w, h), new Vector(96, 96), PixelFormat.Bgra8888, AlphaFormat.Opaque);
        using (var fb = wb.Lock())
            for (int y = 0; y < h; y++) Marshal.Copy(pixels, y * w, fb.Address + y * fb.RowBytes, w);
        using var ms = new MemoryStream();
        wb.Save(ms);
        return ms.ToArray();
    }

    // One flat colour, sampled on a grid: the editor hasn't drawn yet.
    private static bool IsBlank(int[] pixels, int w, int h)
    {
        int first = pixels[h / 48 * w + w / 48] & 0xFFFFFF;
        for (int y = 0; y < 24; y++)
            for (int x = 0; x < 24; x++)
                if ((pixels[(2 * y + 1) * h / 48 * w + (2 * x + 1) * w / 48] & 0xFFFFFF) != first) return false;
        return true;
    }

    // ---- Win32 ---------------------------------------------------------------
    private const int SRCCOPY = 0x00CC0020;
    private const uint PW_CLIENTONLY = 1, PW_RENDERFULLCONTENT = 2;
    [DllImport("user32.dll")] [return: MarshalAs(UnmanagedType.Bool)] private static extern bool PrintWindow(IntPtr hwnd, IntPtr dc, uint flags);
    private delegate bool EnumWindowsProc(IntPtr hwnd, IntPtr lParam);
    [StructLayout(LayoutKind.Sequential)] private struct RECT { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)] private struct POINT { public int X, Y; }
    [StructLayout(LayoutKind.Sequential)]
    private struct BITMAPINFOHEADER
    {
        public int biSize, biWidth, biHeight;
        public short biPlanes, biBitCount;
        public int biCompression, biSizeImage, biXPelsPerMeter, biYPelsPerMeter, biClrUsed, biClrImportant;
    }

    [DllImport("user32.dll")] [return: MarshalAs(UnmanagedType.Bool)] private static extern bool EnumWindows(EnumWindowsProc cb, IntPtr lParam);
    [DllImport("user32.dll")] [return: MarshalAs(UnmanagedType.Bool)] private static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll")] private static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern int GetClassName(IntPtr hwnd, StringBuilder name, int max);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern int GetWindowText(IntPtr hwnd, StringBuilder text, int max);
    [DllImport("user32.dll")] [return: MarshalAs(UnmanagedType.Bool)] private static extern bool SetForegroundWindow(IntPtr hwnd);
    [DllImport("user32.dll")] [return: MarshalAs(UnmanagedType.Bool)] private static extern bool BringWindowToTop(IntPtr hwnd);
    [DllImport("user32.dll")] [return: MarshalAs(UnmanagedType.Bool)] private static extern bool GetClientRect(IntPtr hwnd, out RECT rc);
    [DllImport("user32.dll")] private static extern uint GetDpiForWindow(IntPtr hwnd);
    [DllImport("user32.dll")] [return: MarshalAs(UnmanagedType.Bool)] private static extern bool ClientToScreen(IntPtr hwnd, ref POINT pt);
    [DllImport("user32.dll")] private static extern IntPtr GetDC(IntPtr hwnd);
    [DllImport("user32.dll")] private static extern int ReleaseDC(IntPtr hwnd, IntPtr dc);
    [DllImport("gdi32.dll")] private static extern IntPtr CreateCompatibleDC(IntPtr dc);
    [DllImport("gdi32.dll")] private static extern IntPtr CreateCompatibleBitmap(IntPtr dc, int w, int h);
    [DllImport("gdi32.dll")] private static extern IntPtr SelectObject(IntPtr dc, IntPtr obj);
    [DllImport("gdi32.dll")] [return: MarshalAs(UnmanagedType.Bool)] private static extern bool BitBlt(IntPtr dst, int x, int y, int w, int h, IntPtr src, int sx, int sy, int rop);
    [DllImport("gdi32.dll")] private static extern int GetDIBits(IntPtr dc, IntPtr bmp, uint start, uint lines, [Out] int[] bits, ref BITMAPINFOHEADER bi, uint usage);
    [DllImport("gdi32.dll")] [return: MarshalAs(UnmanagedType.Bool)] private static extern bool DeleteObject(IntPtr obj);
    [DllImport("gdi32.dll")] [return: MarshalAs(UnmanagedType.Bool)] private static extern bool DeleteDC(IntPtr dc);
}
