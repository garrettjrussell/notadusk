// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// Where a scanned plug-in lives on disk, and the installed program that can remove it
// (notadusk). The file comes from the plug-in catalog (plugins.xml in Nota's data folder): a
// plug-in id is "<format>-<name>-<file hash>-<unique id>", and each catalog entry carries its
// format, name, unique id and file. Uninstallers come from the programs Windows lists under
// Installed apps (the registry's Uninstall keys), matched by install folder or by name.

using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Runtime.Versioning;
using System.Xml.Linq;
using Nota.Infrastructure;

namespace Nota.App;

internal static class PluginFiles
{
    private static readonly object Gate = new();
    private static DateTime _loadedAt;
    private static List<(string Format, string Name, string Uid, string File)> _entries = new();

    /// <summary>The plug-in's file or bundle folder, or null when the catalog doesn't know it.</summary>
    public static string? FileOf(string pluginId)
    {
        if (!TryParseId(pluginId, out string format, out string name, out string uid)) return null;
        var entries = Entries();
        var hit = entries.FirstOrDefault(e => e.Format == format && e.Name == name && string.Equals(e.Uid, uid, StringComparison.OrdinalIgnoreCase));
        if (hit.File is null) hit = entries.FirstOrDefault(e => e.Format == format && e.Name == name);
        return string.IsNullOrEmpty(hit.File) ? null : hit.File;
    }

    private static bool TryParseId(string id, out string format, out string name, out string uid)
    {
        format = name = uid = "";
        int first = id.IndexOf('-'), last = id.LastIndexOf('-');
        if (first <= 0 || last <= first) return false;
        int hash = id.LastIndexOf('-', last - 1);
        if (hash <= first) return false;
        format = id[..first];
        name = id[(first + 1)..hash];
        uid = id[(last + 1)..];
        return name.Length > 0;
    }

    private static List<(string Format, string Name, string Uid, string File)> Entries()
    {
        string path = Path.Combine(NotaPaths.DataDir, "plugins.xml");
        lock (Gate)
        {
            try
            {
                var stamp = File.GetLastWriteTimeUtc(path);
                if (stamp == _loadedAt && _entries.Count > 0) return _entries;
                var doc = XDocument.Load(path);
                _entries = doc.Descendants("PLUGIN")
                    .Select(p => ((string?)p.Attribute("format") ?? "", (string?)p.Attribute("name") ?? "",
                        (string?)p.Attribute("uniqueId") ?? "", (string?)p.Attribute("file") ?? ""))
                    .ToList();
                _loadedAt = stamp;
            }
            catch { }
            return _entries;
        }
    }

    public enum Presence { Installed, Missing, Leftover }

    /// <summary>Whether the plug-in is really still on disk. A VST3 bundle folder counts only
    /// when the plug-in binary is still inside it: an uninstaller that leaves files "to be
    /// removed manually" often leaves the empty bundle folder behind (Leftover).</summary>
    public static Presence Check(string file)
    {
        try
        {
            if (File.Exists(file)) return Presence.Installed;
            if (!Directory.Exists(file)) return Presence.Missing;
            if (!file.EndsWith(".vst3", StringComparison.OrdinalIgnoreCase)) return Presence.Installed;
            string contents = Path.Combine(file, "Contents");
            if (!Directory.Exists(contents)) return Presence.Leftover;
            bool binary = Directory.EnumerateFiles(contents, "*.vst3", SearchOption.AllDirectories).Any()
                       || Directory.EnumerateFiles(contents, "*.dll", SearchOption.AllDirectories).Any()
                       || Directory.Exists(Path.Combine(contents, "MacOS"));
            return binary ? Presence.Installed : Presence.Leftover;
        }
        catch { return Presence.Installed; }   // can't look inside: don't call it gone
    }

    /// <summary>Opens the file manager with the plug-in selected.</summary>
    public static bool Reveal(string path)
    {
        try
        {
            if (OperatingSystem.IsWindows())
                Process.Start(new ProcessStartInfo("explorer.exe", $"/select,\"{path}\"") { UseShellExecute = true });
            else if (OperatingSystem.IsMacOS())
                Process.Start("open", new[] { "-R", path });
            else
                Process.Start("xdg-open", Path.GetDirectoryName(path) ?? path);
            return true;
        }
        catch { return false; }
    }

    // ---- uninstallers (Windows) ---------------------------------------------------------

    public sealed record Uninstaller(string DisplayName, string Publisher, string Command);

    /// <summary>The installed program that looks like it installed this plug-in (at most one): one
    /// installed into the plug-in's own folder, or named after the plug-in. Empty off Windows.</summary>
    public static IReadOnlyList<Uninstaller> FindUninstallers(string pluginName, string vendor, string? file)
    {
        if (!OperatingSystem.IsWindows()) return Array.Empty<Uninstaller>();
        try { return Find(pluginName, vendor, file); }
        catch { return Array.Empty<Uninstaller>(); }
    }

    [SupportedOSPlatform("windows")]
    private static IReadOnlyList<Uninstaller> Find(string pluginName, string vendor, string? file)
    {
        string name = Squash(pluginName), maker = Squash(vendor);
        string fileFull = file is { Length: > 0 } ? Path.GetFullPath(file).TrimEnd('\\') + "\\" : "";
        var scored = new List<(int Score, Uninstaller U)>();
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var (hive, keyPath) in new[]
        {
            (Microsoft.Win32.Registry.LocalMachine, @"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall"),
            (Microsoft.Win32.Registry.LocalMachine, @"SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall"),
            (Microsoft.Win32.Registry.CurrentUser, @"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall"),
        })
        {
            using var root = hive.OpenSubKey(keyPath);
            if (root is null) continue;
            foreach (string sub in root.GetSubKeyNames())
            {
                using var k = root.OpenSubKey(sub);
                if (k is null) continue;
                string display = k.GetValue("DisplayName") as string ?? "";
                string command = k.GetValue("UninstallString") as string ?? "";
                if (display.Length == 0 || command.Length == 0) continue;
                if (k.GetValue("SystemComponent") is int sc && sc == 1) continue;
                string publisher = k.GetValue("Publisher") as string ?? "";
                string location = (k.GetValue("InstallLocation") as string ?? "").Trim('"').TrimEnd('\\');

                int score = 0;
                // Installed into the folder the plug-in sits in (a VST3 under its own vendor folder).
                // A shared folder doesn't count: many installers register plain "C:\Program Files"
                // or the VST3 folder itself, and every plug-in sits under those.
                if (fileFull.Length > 0 && location.Length > 3 && !IsSharedFolder(location)
                    && fileFull.StartsWith(location + "\\", StringComparison.OrdinalIgnoreCase))
                    score = 3;
                string d = Squash(display);
                if (name.Length >= 3 && d.Contains(name)) score = Math.Max(score, maker.Length > 0 && (Squash(publisher).Contains(maker) || d.Contains(maker)) ? 3 : 2);
                if (score == 0) continue;
                if (!seen.Add(display + "|" + command)) continue;
                scored.Add((score, new Uninstaller(display, publisher, command)));
            }
        }
        // Only the plug-in's own uninstaller: the best match, the shortest name among equals.
        return scored.OrderByDescending(s => s.Score).ThenBy(s => s.U.DisplayName.Length).Take(1).Select(s => s.U).ToList();
    }

    private static readonly HashSet<string> SharedNames = new(StringComparer.OrdinalIgnoreCase)
    {
        "Program Files", "Program Files (x86)", "Common Files", "VST3", "VST", "VST2", "VSTPlugins",
        "VST Plugins", "Steinberg", "CLAP", "Plugins", "Plug-ins", "Audio", "Vstplugins64",
    };

    // A drive root or a folder many products share (Program Files, Common Files\VST3, …).
    private static bool IsSharedFolder(string location)
    {
        string trimmed = location.TrimEnd('\\', '/');
        string leaf = Path.GetFileName(trimmed);
        return leaf.Length == 0 || trimmed.Length <= 3 || SharedNames.Contains(leaf);
    }

    // Letters and digits only, lower case: "Pro-Q 3" and "FabFilter Pro-Q 3 v3.2" compare.
    private static string Squash(string s) => new string(s.Where(char.IsLetterOrDigit).Select(char.ToLowerInvariant).ToArray());

    /// <summary>Starts the program's own uninstaller (Windows asks for permission if it needs it).</summary>
    public static bool RunUninstaller(Uninstaller u)
    {
        if (!OperatingSystem.IsWindows()) return false;
        try
        {
            var (exe, args) = SplitCommand(Environment.ExpandEnvironmentVariables(u.Command.Trim()));
            Process.Start(new ProcessStartInfo(exe, args) { UseShellExecute = true });
            return true;
        }
        catch { return false; }
    }

    // "C:\Path\unins000.exe" /x   or   MsiExec.exe /X{GUID}   or   C:\Path\uninstall.exe /S
    private static (string Exe, string Args) SplitCommand(string cmd)
    {
        if (cmd.StartsWith('"'))
        {
            int end = cmd.IndexOf('"', 1);
            if (end > 0) return (cmd[1..end], cmd[(end + 1)..].Trim());
        }
        int exe = cmd.IndexOf(".exe", StringComparison.OrdinalIgnoreCase);
        if (exe > 0) return (cmd[..(exe + 4)], cmd[(exe + 4)..].Trim());
        int space = cmd.IndexOf(' ');
        return space > 0 ? (cmd[..space], cmd[(space + 1)..]) : (cmd, "");
    }

    /// <summary>Windows' Installed apps page, for a plug-in no uninstaller matched.</summary>
    public static void OpenInstalledApps()
    {
        try
        {
            if (OperatingSystem.IsWindows()) Process.Start(new ProcessStartInfo("ms-settings:appsfeatures") { UseShellExecute = true });
        }
        catch { }
    }
}
