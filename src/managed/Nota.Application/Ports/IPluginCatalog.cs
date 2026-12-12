// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.

namespace Nota.Application;

/// <summary>Describes an available plug-in hosting format (VST3, AU, VST2, LV2, CLAP).</summary>
public readonly record struct PluginFormatInfo(string Id, string DisplayName, bool IsFileBased);

/// <summary>Metadata read together with its stable ID and current engine index.</summary>
public sealed record PluginCatalogEntry(int Index, string Id, string Name, string Format, string Vendor,
    string Category, bool IsInstrument);

/// <summary>The scanned AU/VST3/VST2 plugin catalog and its per-format user scan paths. Wraps
/// the engine's process-wide plugin host so ViewModels stay Infrastructure-free.</summary>
public interface IPluginCatalog
{
    /// <summary>Rescans installed plugins out-of-process. Returns the known count.</summary>
    int Scan(string workerPath);
    /// <summary>Rescan with options: <paramref name="onlyDir"/> searches just that folder (a store
    /// install); <paramref name="retryFailed"/> probes plugins that failed before again.</summary>
    int Scan(string workerPath, string? onlyDir, bool retryFailed) => Scan(workerPath);
    /// <summary>Progress of the running scan, readable from any thread; null when none runs.</summary>
    PluginScanProgress? ScanProgress => null;
    /// <summary>What the running (or last) scan is doing: the plugins being probed now and the
    /// finished ones from number <paramref name="fromResult"/> on. Any thread; null when unsupported.</summary>
    PluginScanActivity? ScanActivity(int fromResult) => null;
    /// <summary>Asks the running scan to stop; what it found so far is kept.</summary>
    void StopScan() { }
    /// <summary>Plugins that failed to load (crash, hang, nothing inside), skipped until they change.</summary>
    int FailedCount => 0;
    /// <summary>Number of plugins currently in the catalog.</summary>
    int Count { get; }
    /// <summary>Human-readable entry ("Name | Format | inst|fx | Manufacturer | Category"; the category
    /// is the VST3 sub-categories joined by "/" or the AU/VST2 type, "" when unknown), or null.</summary>
    string? Description(int index);
    /// <summary>Stable identifier for a catalog entry, or null.</summary>
    string? Id(int index);
    /// <summary>Catalog index whose identifier matches, or -1 if not installed.</summary>
    int IndexOfId(string identifier);
    /// <summary>Structured metadata for one entry, or null if the index is unavailable.</summary>
    PluginCatalogEntry? Entry(int index);

    /// <summary>Formats supported by the engine's plug-in host registry.</summary>
    IReadOnlyList<PluginFormatInfo> Formats => [new("VST3", "VST3", true)];

    void AddScanPath(string dir);
    void RemoveScanPath(int index);
    int ScanPathCount { get; }
    string? ScanPath(int index);

    void AddScanPathFor(string format, string dir)
    {
        if (string.Equals(format, "VST3", StringComparison.Ordinal)) AddScanPath(dir);
    }
    void RemoveScanPathFor(string format, int index)
    {
        if (string.Equals(format, "VST3", StringComparison.Ordinal)) RemoveScanPath(index);
    }
    int ScanPathCountFor(string format)
        => string.Equals(format, "VST3", StringComparison.Ordinal) ? ScanPathCount : 0;
    string? ScanPathFor(string format, int index)
        => string.Equals(format, "VST3", StringComparison.Ordinal) ? ScanPath(index) : null;
    bool IsScanPathRemovedFor(string format, string dir)
        => string.Equals(format, "VST3", StringComparison.Ordinal) && IsScanPathRemoved(dir);

    /// <summary>Number of OS-standard default scan folders for <paramref name="format"/>
    /// ("VST3", "VST2", etc.; 0 for unknown/non-file formats).</summary>
    int DefaultScanPathCount(string format) => 0;
    /// <summary>Absolute OS-standard default scan folder <paramref name="index"/> for
    /// <paramref name="format"/>, or null when out of range or format unknown.</summary>
    string? DefaultScanPath(string format, int index) => null;
    /// <summary>Re-adds the missing OS-standard defaults for <paramref name="format"/>;
    /// keeps everything else untouched. Returns how many were added.</summary>
    int RestoreDefaultScanPaths(string format) => 0;
    /// <summary>Whether <paramref name="dir"/> was removed by the user (backfill skips it).</summary>
    bool IsScanPathRemoved(string dir) => false;
}

/// <summary>A running plugin scan: probes finished of <see cref="Total"/> (0 while still
/// searching folders), and a plugin being probed now.</summary>
public readonly record struct PluginScanProgress(int Done, int Total, string Current);

public enum PluginScanOutcome { Found, Empty, TimedOut, Crashed, Error }

/// <summary>A plugin being probed now; <see cref="Retry"/>: its second, longer try.</summary>
public sealed record PluginScanProbe(string Format, string Name, TimeSpan Elapsed, bool Retry);

/// <summary>A plugin the scan is done with. <see cref="Found"/>: plugins inside the file.</summary>
public sealed record PluginScanResult(PluginScanOutcome Outcome, string Format, int Found, TimeSpan Elapsed, string Name, string Path);

/// <summary>One poll of a scan. <see cref="Scan"/> changes when a new scan starts;
/// <see cref="ResultCount"/> counts all its results, not just the ones listed here.</summary>
public sealed record PluginScanActivity(int Scan, int ResultCount, IReadOnlyList<PluginScanProbe> Probing,
    IReadOnlyList<PluginScanResult> Results)
{
    /// <summary>Reads the engine's text (nota_pluginhost_scan_activity in nota_engine.h).</summary>
    public static PluginScanActivity? Parse(string text)
    {
        int scan = -1, count = 0;
        var probing = new List<PluginScanProbe>();
        var results = new List<PluginScanResult>();
        foreach (var line in text.Split('\n', StringSplitOptions.RemoveEmptyEntries))
        {
            var f = line.Split('\t');
            switch (f[0])
            {
                case "S" when f.Length >= 3:
                    scan = Int(f[1]);
                    count = Int(f[2]);
                    break;
                case "A" when f.Length >= 5:
                    probing.Add(new(f[1], f[4], TimeSpan.FromMilliseconds(Int(f[2])), f[3] == "1"));
                    break;
                case "R" when f.Length >= 7:
                    var outcome = f[1] switch
                    {
                        "found" => PluginScanOutcome.Found,
                        "empty" => PluginScanOutcome.Empty,
                        "timeout" => PluginScanOutcome.TimedOut,
                        "crashed" => PluginScanOutcome.Crashed,
                        _ => PluginScanOutcome.Error,
                    };
                    results.Add(new(outcome, f[2], Int(f[3]), TimeSpan.FromMilliseconds(Int(f[4])), f[5], f[6]));
                    break;
            }
        }
        return scan < 0 ? null : new(scan, count, probing, results);

        static int Int(string s) => int.TryParse(s, System.Globalization.CultureInfo.InvariantCulture, out int v) ? v : 0;
    }
}
