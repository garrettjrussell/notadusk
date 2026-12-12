// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// Plugin rescans shared by Preferences (Rescan, Get Plug-ins) and the open-project
// "install missing plugins" offer. The scan runs out-of-process in nota-scanworker,
// shipped beside the app; the native catalog tolerates a scan off the UI thread.

using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Threading.Tasks;
using Microsoft.Extensions.DependencyInjection;
using Nota.Application;
using Nota.Presentation;
using Nota.Application.Localization;

namespace Nota.App;

internal static class PluginScan
{
    /// <summary>The bundled scan worker, or null when it isn't beside the app.</summary>
    public static string? WorkerPath
    {
        get
        {
            var name = OperatingSystem.IsWindows() ? "nota-scanworker.exe" : "nota-scanworker";
            var path = Path.Combine(AppContext.BaseDirectory, name);
            return File.Exists(path) ? path : null;
        }
    }

    /// <summary>Ensures Nota's per-format user plug-in folders (e.g. plugins/VST3, plugins/VST2)
    /// exist on disk and are registered as scan paths unless removed by the user.</summary>
    public static void EnsureStoreScanPath(IPluginCatalog catalog, IPluginStore store)
        => PluginStoreScanPaths.Ensure(catalog, store);

    /// <summary>Re-adds the missing default scan paths for <paramref name="format"/> (plus Nota's
    /// user plug-in folder for that format). User-added folders stay untouched.</summary>
    public static int RestoreDefaultScanPaths(IPluginCatalog catalog, IPluginStore store, string format = "VST3")
        => PluginStoreScanPaths.RestoreDefaults(catalog, store, format);

    /// <summary>Rescans off the UI thread, then rebuilds the browser lists. Returns the number
    /// of known plugins, or null when the scan worker is missing. <paramref name="onlyDir"/>
    /// limits the search to one folder (a store install); <paramref name="retryFailed"/>
    /// probes plugins that failed before again (an explicit Rescan). While the scan runs,
    /// <paramref name="progress"/> gets its state a few times a second on the calling thread.</summary>
    public static async Task<int?> RescanAsync(MainWindowViewModel main, IProgress<PluginScanProgress>? progress = null,
        string? onlyDir = null, bool retryFailed = false)
    {
        if (WorkerPath is not { } worker) return null;
        var catalog = App.Services.GetRequiredService<IPluginCatalog>();
        if (_running++ == 0)
        {
            // Until the engine starts the new scan it still reports the last one: don't list that again.
            _lastScan = catalog.ScanActivity(int.MaxValue)?.Scan ?? -1;
            Stopping = false;
            Progress = default;
            Probing = [];
            Added = 0;
            _results.Clear();
            Started?.Invoke();
        }
        var clock = Stopwatch.StartNew();
        try
        {
            var scan = Task.Run(() => catalog.Scan(worker, onlyDir, retryFailed));
            // What the scan finds shows up in the browser while it runs. Rebuilding the lists has
            // a cost, so it waits longer after a slow one.
            int shown = 0;
            long nextRefresh = 1000;
            // A first scan of a large plugin folder takes minutes: keep showing that it moves.
            while (!scan.IsCompleted)
            {
                await Task.WhenAny(scan, Task.Delay(250));
                if (catalog.ScanProgress is { } p) { Progress = p; progress?.Report(p); }
                Poll(catalog);
                if (scan.IsCompleted || Added == shown || clock.ElapsedMilliseconds < nextRefresh) continue;
                shown = Added;
                long before = clock.ElapsedMilliseconds;
                main.Browser.RefreshPluginCatalog();
                nextRefresh = clock.ElapsedMilliseconds + Math.Max(2000, 20 * (clock.ElapsedMilliseconds - before));
            }
            int n = await scan;
            Poll(catalog);
            main.Browser.RefreshPluginCatalog();
            return n;
        }
        finally
        {
            Elapsed = clock.Elapsed;
            if (--_running == 0) { Probing = []; Updated?.Invoke(); }
        }
    }

    // The scan every window shows, whoever started it. UI thread only.
    private static int _running, _scanNumber = -1, _lastScan = -1;
    private static readonly List<PluginScanResult> _results = new();

    public static bool IsRunning => _running > 0;
    /// <summary>Stop was asked for during this scan (or the last one).</summary>
    public static bool Stopping { get; private set; }
    public static PluginScanProgress Progress { get; private set; }
    /// <summary>The plugins being probed now, longest first.</summary>
    public static IReadOnlyList<PluginScanProbe> Probing { get; private set; } = [];
    /// <summary>Finished plugins of the running or last scan, oldest first.</summary>
    public static IReadOnlyList<PluginScanResult> Results => _results;
    public static int Added { get; private set; }
    public static int Failed => _results.Count - Added;
    /// <summary>How long the last scan took.</summary>
    public static TimeSpan Elapsed { get; private set; }
    /// <summary>A scan began: the results start over.</summary>
    public static event Action? Started;
    /// <summary>Anything above changed (a few times a second while a scan runs).</summary>
    public static event Action? Updated;

    public static void Stop()
    {
        if (!IsRunning) return;
        Stopping = true;
        App.Services.GetRequiredService<IPluginCatalog>().StopScan();
        Updated?.Invoke();
    }

    private static void Poll(IPluginCatalog catalog)
    {
        var activity = catalog.ScanActivity(_results.Count);
        if (activity is null || activity.Scan == _lastScan) return;
        if (activity.Scan != _scanNumber)
        {
            // Another scan than last time: its results count from 0.
            _scanNumber = activity.Scan;
            _results.Clear();
            Started?.Invoke();
            activity = catalog.ScanActivity(0) ?? activity;
        }
        _results.AddRange(activity.Results);
        Added = 0;
        foreach (var r in _results) if (r.Outcome == PluginScanOutcome.Found) Added++;
        var probing = new List<PluginScanProbe>(activity.Probing);
        probing.Sort((a, b) => b.Elapsed.CompareTo(a.Elapsed));
        Probing = probing;
        Updated?.Invoke();
    }

    /// <summary>Status line for a running scan, e.g. "Scanning plugins · 312 of 1,000 · Analytiks".</summary>
    public static string Describe(PluginScanProgress p)
    {
        if (p.Total == 0) return Loc.T("plugin_scan.looking_for_plugins");
        var line = Loc.F("plugin_scan.scanning_plugins_of", p.Done, p.Total);
        return p.Current.Length > 0 ? $"{line} · {p.Current}" : line;
    }

    /// <summary>Share of the scan done, or -1 while the total isn't known yet.</summary>
    public static double Fraction(PluginScanProgress p) => p.Total > 0 ? (double)p.Done / p.Total : -1;
}
