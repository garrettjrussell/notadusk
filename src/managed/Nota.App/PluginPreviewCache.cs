// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// A shared picture of each plug-in's window, for the browser's preview images. The engine
// keeps a JPEG of a hosted plug-in's window as it looked when first opened, on that one device in
// that one project (specs/046). This watches every hosted device's preview serial (a couple of
// times a second, from the UI tick) and copies the picture of a plug-in that has none yet to
// <data>/PluginPreviews, one file per plug-in id, so the browser can show it under the plug-in's
// row in any project. After that only the user changes it (SetFromBytes, Remove). Opening a
// project whose devices carry previews fills the cache too. Thumbnails are decoded once and kept.

using System;
using System.Collections.Generic;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using Avalonia.Media.Imaging;
using Microsoft.Extensions.DependencyInjection;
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

    // A second key per picture: the plug-in's name, so one installed in two formats (VST2 and
    // VST3) shares its picture whichever one the browser lists. Plug-in ids are JUCE's
    // "<format>-<name>-<file hash>-<uid>"; anything else has no name key.
    private static string NameKey(string pluginId)
    {
        int first = pluginId.IndexOf('-');
        int last = pluginId.LastIndexOf('-');
        int second = last > 0 ? pluginId.LastIndexOf('-', last - 1) : -1;
        if (first <= 0 || second <= first) return "";
        return "name:" + pluginId[(first + 1)..second].Trim().ToLowerInvariant();
    }

    /// <summary>The plug-in's window picture, decoded to <see cref="ThumbWidth"/>; null if none yet
    /// (by its own id, else by its name).</summary>
    public static Bitmap? Thumbnail(string pluginId)
    {
        if (pluginId.Length == 0) return null;
        if (ThumbnailFor(pluginId) is { } own) return own;
        string byName = NameKey(pluginId);
        return byName.Length > 0 ? ThumbnailFor(byName) : null;
    }

    private static Bitmap? ThumbnailFor(string pluginId)
    {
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
        string byName = NameKey(pluginId);
        try
        {
            File.WriteAllBytes(FileFor(pluginId), jpeg);
            if (byName.Length > 0) File.WriteAllBytes(FileFor(byName), jpeg);
        }
        catch { return; }
        _thumbs.Remove(pluginId);   // decode the new picture on next use
        if (byName.Length > 0) _thumbs.Remove(byName);
        Changed?.Invoke(pluginId);
    }

    /// <summary>Uses an image (PNG from PluginPreviewCapture) as the plug-in's picture, for an
    /// editor the automatic capture can't see. False if the bytes aren't a readable image.</summary>
    public static bool SetFromBytes(string pluginId, byte[] image)
    {
        if (pluginId.Length == 0 || image.Length == 0) return false;
        try
        {
            using (var probe = new MemoryStream(image)) using (new Bitmap(probe)) { }   // must decode
            Save(pluginId, image);   // stored as-is: the decoder reads the format from the content
            return true;
        }
        catch { return false; }
    }

    /// <summary>Forgets the plug-in's picture (the next capture makes a new one).</summary>
    public static void Remove(string pluginId)
    {
        if (pluginId.Length == 0) return;
        string byName = NameKey(pluginId);
        try
        {
            File.Delete(FileFor(pluginId));
            if (byName.Length > 0) File.Delete(FileFor(byName));
        }
        catch { return; }
        _thumbs.Remove(pluginId);
        if (byName.Length > 0) _thumbs.Remove(byName);
        Changed?.Invoke(pluginId);
    }

    /// <summary>Whether two ids mean the same plug-in. A loaded device's id can differ from the
    /// catalog's in the file hash (the catalog may list the binary inside a VST3 bundle, the
    /// device the bundle), so that part is left out.</summary>
    public static bool SamePlugin(string a, string b)
        => a.Length > 0 && (string.Equals(a, b, StringComparison.Ordinal)
                            || WithoutFileHash(a) is { Length: > 0 } x && string.Equals(x, WithoutFileHash(b), StringComparison.Ordinal));

    private static string WithoutFileHash(string pluginId)
    {
        int last = pluginId.LastIndexOf('-');
        int second = last > 0 ? pluginId.LastIndexOf('-', last - 1) : -1;
        return second > 0 ? pluginId[..second] + pluginId[last..] : "";
    }

    // The id the browser lists the plug-in under (its pictures are kept under that one).
    private static string CatalogId(string pluginId)
    {
        try
        {
            var catalog = App.Services.GetRequiredService<IPluginCatalog>();
            int i = catalog.IndexOfId(pluginId);
            return i >= 0 && catalog.Id(i) is { Length: > 0 } id ? id : pluginId;
        }
        catch { return pluginId; }
    }

    /// <summary>From the UI tick: copies the window picture of any hosted plug-in that has none yet to the cache.</summary>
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
        // The first picture stays: only Snap new preview image (or Remove) changes it.
        string id = CatalogId(pluginId);
        if (Has(id)) return;
        Save(id, engine.GetPluginPreview(trackId, device));
    }
}
