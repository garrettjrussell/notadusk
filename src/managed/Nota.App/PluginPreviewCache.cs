// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// A shared picture of each plug-in's window, for the browser's preview images. The engine
// keeps a JPEG of a hosted plug-in's window as it was last hidden, on that one device in that
// one project (specs/046). This watches every hosted device's preview serial (a couple of times
// a second, from the UI tick) and copies a new picture to <data>/PluginPreviews, one file per
// plug-in id, so the browser can show it under the plug-in's row in any project. Opening a
// project whose devices carry previews fills the cache too. Thumbnails are decoded once and kept.

using System;
using System.Collections.Generic;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using Avalonia.Media.Imaging;
using Nota.Application;
using Nota.Infrastructure;

namespace Nota.App;

internal static class PluginPreviewCache
{
    /// <summary>Thumbnails are decoded to this width (the browser list is narrower).</summary>
    public const int ThumbWidth = 320;

    private static string? _dir;
    private static string Dir => _dir ??= NotaPaths.SubDir("PluginPreviews");

    private static readonly Dictionary<string, Bitmap?> _thumbs = new(StringComparer.Ordinal);
    private static readonly Dictionary<(int Track, int Device, string Id), int> _seen = new();
    private static long _nextPoll;

    /// <summary>Raised (on the UI thread) after a plug-in's picture was saved or replaced.</summary>
    public static event Action<string>? Changed;

    private static string FileFor(string pluginId)
    {
        var hash = SHA1.HashData(Encoding.UTF8.GetBytes(pluginId));
        return Path.Combine(Dir, Convert.ToHexString(hash) + ".jpg");
    }

    public static bool Has(string pluginId) => pluginId.Length > 0 && Thumbnail(pluginId) is not null;

    /// <summary>The plug-in's window picture, decoded to <see cref="ThumbWidth"/>; null if none yet.</summary>
    public static Bitmap? Thumbnail(string pluginId)
    {
        if (pluginId.Length == 0) return null;
        if (_thumbs.TryGetValue(pluginId, out var b)) return b;
        b = null;
        try
        {
            string f = FileFor(pluginId);
            if (File.Exists(f))
            {
                using var s = File.OpenRead(f);
                b = Bitmap.DecodeToWidth(s, ThumbWidth, BitmapInterpolationMode.HighQuality);
            }
        }
        catch { b = null; }   // a damaged file: show no picture
        _thumbs[pluginId] = b;
        return b;
    }

    private static void Save(string pluginId, byte[] jpeg)
    {
        if (pluginId.Length == 0 || jpeg.Length == 0) return;
        try { File.WriteAllBytes(FileFor(pluginId), jpeg); }
        catch { return; }
        _thumbs.Remove(pluginId);   // decode the new picture on next use
        Changed?.Invoke(pluginId);
    }

    /// <summary>From the UI tick: copies any new window picture on any hosted device to the cache.</summary>
    public static void Poll(IAudioEngine engine)
    {
        long now = Environment.TickCount64;
        if (now < _nextPoll) return;
        _nextPoll = now + 500;
        try
        {
            int n = engine.TrackCount;
            for (int i = 0; i < n; i++)
            {
                if (!engine.TryGetTrackInfo(i, out var ti)) continue;
                Check(engine, ti.Id, -1, ti.IsInstrument ? engine.TrackInstrumentPluginId(ti.Id) : "");
                int dc = engine.TrackDeviceCount(ti.Id);
                for (int d = 0; d < dc; d++) Check(engine, ti.Id, d, engine.TrackDevicePluginId(ti.Id, d));
            }
            int master = engine.MasterTrackId;
            int mc = engine.TrackDeviceCount(master);
            for (int d = 0; d < mc; d++) Check(engine, master, d, engine.TrackDevicePluginId(master, d));
        }
        catch { /* the project is changing under us: the next poll catches up */ }
    }

    private static void Check(IAudioEngine engine, int trackId, int device, string pluginId)
    {
        if (pluginId.Length == 0) return;
        int serial = engine.PluginPreviewSerial(trackId, device);
        if (serial <= 0) return;
        var key = (trackId, device, pluginId);
        if (_seen.TryGetValue(key, out int last) && last == serial) return;
        _seen[key] = serial;
        Save(pluginId, engine.GetPluginPreview(trackId, device));
    }
}
