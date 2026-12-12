// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// Preferences → Plug-ins → Scan: starts and stops a plug-in scan and shows it live — the
// plug-ins being checked now with their time, and what came of each finished one. The state
// is PluginScan's, so a scan started elsewhere, or before this page was opened, shows too.

using System;
using System.Collections.ObjectModel;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using Nota.Application;
using Nota.Application.Localization;

namespace Nota.App;

public sealed partial class PreferencesWindow
{
    private const string ScanColumns = "3*,60,3*,64";
    private const int ScanProbeRows = 4;

    private Control PluginScanSection()
    {
        var rescan = Btn(Loc.T("preferences.rescan_plugins"));
        var retry = Btn("");
        ToolTip.SetTip(retry, Loc.T("preferences.plugins.scan.retry_failed_tip"));
        var stop = Btn(Loc.T("preferences.plugins.scan.stop"));
        var status = new TextBlock { FontSize = 11, Foreground = TextSecondary, TextWrapping = TextWrapping.Wrap, IsVisible = false };
        var bar = new ProgressBar { Height = 3, MinWidth = 0, Maximum = 1 };

        // A fixed number of rows, so the page doesn't jump as plug-ins come and go.
        var probes = new (TextBlock Name, TextBlock Format, TextBlock Note, TextBlock Time)[ScanProbeRows];
        var probeRows = new Control[ScanProbeRows];
        for (int i = 0; i < ScanProbeRows; i++)
        {
            probes[i] = (ScanCell(), ScanCell(), ScanCell(), ScanCell());
            probeRows[i] = ListRow(24, ScanColumns, probes[i].Name, probes[i].Format, probes[i].Note, probes[i].Time);
        }
        var more = Caption("");
        var live = new StackPanel
        {
            Spacing = 8,
            Children = { bar, SectionLabel(Loc.T("preferences.plugins.scan.checking_now")), Table(probeRows), more },
        };

        var finished = new ObservableCollection<PluginScanResult>();   // newest first
        var list = PluginRows<PluginScanResult>(ScanResultRow);
        list.ItemsSource = finished;
        var results = PluginTable(PluginHeader(ScanColumns, Loc.T("preferences.plugins.name"),
            Loc.T("preferences.plugins.format"), Loc.T("preferences.plugins.scan.result"),
            Loc.T("preferences.plugins.scan.time")), list, 196);

        int listed = 0;
        bool ran = PluginScan.Results.Count > 0;   // a scan has run since Nota started
        string? problem = null;

        void Restart() { finished.Clear(); listed = 0; ran = true; problem = null; }

        void Refresh()
        {
            bool running = PluginScan.IsRunning;
            ran |= running;
            for (; listed < PluginScan.Results.Count; listed++) finished.Insert(0, PluginScan.Results[listed]);

            int failedBefore = running ? 0 : _catalog.FailedCount;
            rescan.IsEnabled = !running;
            rescan.Content = running ? Loc.T("preferences.scanning") : Loc.T("preferences.rescan_plugins");
            retry.IsVisible = failedBefore > 0;
            retry.Content = Loc.Plural("preferences.plugins.scan.retry_failed", failedBefore);
            stop.IsVisible = running;
            stop.IsEnabled = !PluginScan.Stopping;
            stop.Content = PluginScan.Stopping ? Loc.T("preferences.plugins.scan.stopping") : Loc.T("preferences.plugins.scan.stop");
            live.IsVisible = running;
            results.IsVisible = finished.Count > 0;

            if (running)
            {
                var p = PluginScan.Progress;
                bar.IsIndeterminate = p.Total == 0;
                bar.Value = p.Total == 0 ? 0 : PluginScan.Fraction(p);
                var probing = PluginScan.Probing;
                for (int i = 0; i < ScanProbeRows; i++)
                {
                    var probe = i < probing.Count ? probing[i] : null;
                    var cells = probes[i];
                    cells.Name.Text = probe?.Name ?? "";
                    cells.Format.Text = probe?.Format ?? "";
                    cells.Note.Text = probe is { Retry: true } ? Loc.T("preferences.plugins.scan.checking_retry") : "";
                    cells.Time.Text = probe is null ? "" : ScanTime(probe.Elapsed);
                }
                int hidden = probing.Count - ScanProbeRows;
                more.Text = hidden > 0 ? Loc.Plural("preferences.plugins.scan.more", hidden) : " ";
            }

            status.Text = problem ?? (running ? RunningLine() : ran ? DoneLine(failedBefore) : "");
            status.IsVisible = status.Text.Length > 0;
        }

        async void Start(bool retryFailed)
        {
            if (PluginScan.IsRunning) return;
            problem = null;
            if (_main is null) problem = Loc.T("preferences.plugin_scanning_is_unavailable_in");
            else
            {
                try
                {
                    if (await PluginScan.RescanAsync(_main, retryFailed: retryFailed) is null)
                        problem = Loc.T("preferences.scanner_worker_not_found");
                }
                catch (Exception e) { problem = e.Message; }
            }
            Refresh();
        }

        rescan.Click += (_, _) => Start(retryFailed: false);
        retry.Click += (_, _) => Start(retryFailed: true);
        stop.Click += (_, _) => PluginScan.Stop();

        var section = Section(Loc.T("preferences.scan"), 10,
            Caption(Loc.T("preferences.plugins.scan.caption")),
            new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8, Children = { rescan, retry, stop } },
            status, live, results);
        section.AttachedToVisualTree += (_, _) =>
        {
            PluginScan.Started += Restart;
            PluginScan.Updated += Refresh;
            finished.Clear();
            listed = 0;
            Refresh();
        };
        section.DetachedFromVisualTree += (_, _) =>
        {
            PluginScan.Started -= Restart;
            PluginScan.Updated -= Refresh;
        };
        return section;
    }

    private static string RunningLine()
    {
        var p = PluginScan.Progress;
        return p.Total == 0
            ? Loc.T("plugin_scan.looking_for_plugins")
            : Loc.F("preferences.plugins.scan.progress", p.Done, p.Total, PluginScan.Added, PluginScan.Failed);
    }

    private string DoneLine(int failedBefore)
    {
        int added = PluginScan.Added, failed = PluginScan.Failed, skipped = failedBefore - failed;
        var parts = new[]
        {
            PluginScan.Stopping ? Loc.T("preferences.plugins.scan.stopped") : "",
            added > 0 ? Loc.Plural("preferences.plugins.scan.done_added", added)
                : PluginScan.Stopping ? "" : Loc.T("preferences.plugins.scan.done_none"),
            failed > 0 ? Loc.Plural("preferences.plugins.scan.done_failed", failed) : "",
            skipped > 0 ? Loc.Plural("preferences.plugins.scan.skipped", skipped) : "",
            Loc.Plural("preferences.plugins.scan.done_total", _catalog.Count),
        };
        return string.Join(" ", parts.Where(s => s.Length > 0));
    }

    private static Control ScanResultRow(PluginScanResult r)
    {
        bool ok = r.Outcome == PluginScanOutcome.Found;
        var outcome = PluginCell(r.Outcome switch
        {
            PluginScanOutcome.Found => Loc.T("preferences.plugins.scan.added"),
            PluginScanOutcome.Empty => Loc.T("preferences.plugins.scan.empty"),
            PluginScanOutcome.TimedOut => Loc.T("preferences.plugins.scan.timed_out"),
            PluginScanOutcome.Crashed => Loc.T("preferences.plugins.scan.crashed"),
            _ => Loc.T("preferences.plugins.scan.error"),
        });
        outcome.Foreground = ok ? NotaPalette.Success : NotaPalette.Warning;
        var name = PluginCell(r.Name);
        ToolTip.SetTip(name, r.Path);
        return ListRow(24, ScanColumns, name, PluginCell(r.Format), outcome, PluginCell(ScanTime(r.Elapsed)));
    }

    private static TextBlock ScanCell() => new()
    {
        Classes = { "Name" }, TextTrimming = TextTrimming.CharacterEllipsis, VerticalAlignment = VerticalAlignment.Center,
    };

    private static string ScanTime(TimeSpan t) => Loc.F("preferences.plugins.scan.seconds", t.TotalSeconds);
}
