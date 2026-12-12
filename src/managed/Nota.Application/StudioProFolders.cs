// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// Reads the plug-in folders a user made in Fender Studio Pro (or PreSonus Studio One) — its
// PluginPresentation.settings — so the browser can turn them into tags. Each plug-in there is
// keyed by its class ID; that maps onto the unique ID in Nota's catalog (plugins.xml):
//   VST3: the ID JUCE derives from the class ID (the four 32-bit words hashed ×31).
//   VST2: Steinberg's wrapped-VST2 class ID, "VST" + the plug-in's 4-byte unique ID + name.

using System.Globalization;
using System.Xml.Linq;

namespace Nota.Application;

public static class StudioProFolders
{
    /// <summary>One plug-in in one of the user's folders. <see cref="Uid"/> is lower-case hex
    /// without leading zeros (as Nota's plug-in IDs end), <see cref="Path"/> the folder path
    /// ("Compressor/Compressor FET").</summary>
    public readonly record struct Entry(string Uid, bool IsVst2, string Path, bool Instrument);

    /// <summary>The newest PluginPresentation.settings of Studio Pro / Studio One, or null.</summary>
    public static string? FindSettings()
    {
        string appData = Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData);
        var candidates = new List<FileInfo>();
        foreach (var (vendor, prefix) in new[] { ("Fender", "Studio Pro"), ("PreSonus", "Studio One") })
        {
            var root = System.IO.Path.Combine(appData, vendor);
            if (!Directory.Exists(root)) continue;
            foreach (var dir in Directory.EnumerateDirectories(root, prefix + "*"))
            {
                var f = new FileInfo(System.IO.Path.Combine(dir, "PluginPresentation.settings"));
                if (f.Exists) candidates.Add(f);
            }
        }
        return candidates.OrderByDescending(f => f.LastWriteTimeUtc).FirstOrDefault()?.FullName;
    }

    /// <summary>The plug-ins in the user's own folders (folders Studio Pro made itself, such as
    /// vendor groups, are left out).</summary>
    public static List<Entry> Read(string settingsPath)
    {
        var doc = XDocument.Load(settingsPath);
        var folders = new Dictionary<string, bool>(StringComparer.Ordinal); // path → instrument folder
        foreach (var section in doc.Descendants("Section").Where(s => (string?)s.Attribute("path") == "folders"))
        foreach (var list in section.Descendants("PlugInFolderList"))
        {
            bool instrument = (string?)list.Attribute("category") == "AudioSynth";
            foreach (var s in list.Elements("String"))
                if ((string?)s.Attribute("text") is { Length: > 0 } text) folders.TryAdd(text, instrument);
        }

        var result = new List<Entry>();
        foreach (var info in doc.Descendants("PlugInInfo"))
        {
            var path = (string?)info.Attribute("sortPath") ?? "";
            if (path.Length == 0 || !folders.TryGetValue(path, out bool instrument)) continue;
            var hex = ((string?)info.Attribute("classID") ?? "").Replace("{", "").Replace("}", "").Replace("-", "");
            if (hex.Length != 32 || !hex.All(Uri.IsHexDigit)) continue;
            result.Add(new Entry(Vst3Uid(hex), false, path, instrument));
            // A wrapped VST2 ("VST…"): its own 4-byte ID too, for the VST2 copy in Nota.
            if (hex.StartsWith("565354", StringComparison.OrdinalIgnoreCase))
                result.Add(new Entry(Trim(hex.Substring(6, 8)), true, path, instrument));
        }
        return result;
    }

    // JUCE's PluginDescription.uniqueId for a VST3 class: getHashForRange(getNormalisedTUID(cid)).
    private static string Vst3Uid(string hex)
    {
        uint v = 0;
        for (int i = 0; i < 4; i++)
            v = unchecked(v * 31 + uint.Parse(hex.AsSpan(i * 8, 8), NumberStyles.HexNumber, CultureInfo.InvariantCulture));
        return v.ToString("x", CultureInfo.InvariantCulture);
    }

    private static string Trim(string hex)
    {
        var t = hex.ToLowerInvariant().TrimStart('0');
        return t.Length == 0 ? "0" : t;
    }

    /// <summary>The folder and each folder above it ("A/B/C" → "A", "A/B", "A/B/C").</summary>
    public static IEnumerable<string> WithParents(string path)
    {
        for (int i = path.IndexOf('/'); i >= 0; i = path.IndexOf('/', i + 1)) yield return path[..i];
        yield return path;
    }

    /// <summary>A folder's name as a tag: its last part ("Compressor/Compressor FET" → "Compressor FET").</summary>
    public static string TagTitle(string path) => path[(path.LastIndexOf('/') + 1)..].Trim();
}
