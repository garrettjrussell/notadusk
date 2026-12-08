// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// The instrument key: a keyboard key after record-arm on an instrument track's header that
// opens the track's instrument without a trip to the Detail panel. A hosted plug-in's own
// window opens and closes from it (lit while shown); a built-in instrument, which has no
// window of its own, is shown in the Detail panel instead, as a header double-click does.

using System;
using System.Collections.Generic;
using Avalonia.Controls;
using Avalonia.Input;
using Nota.Application.Localization;

namespace Nota.App;

public sealed partial class ArrangementView
{
    // Instrument keys on the headers now, re-read a few times a second: the plug-in window's own
    // close button (or MCP) hides it behind our back, so the key can't trust its last click.
    private readonly List<Action> _instrumentKeys = new();
    private long _instrumentKeysNextSync;

    private Control InstrumentKey(int trackId)
    {
        var glyph = new Glyph(GlyphKind.Keyboard, 12);
        var chip = HeaderKey(glyph);
        bool? shownLast = null;

        void Paint()
        {
            bool shown = InstrumentWindowShown(trackId);
            if (shown == shownLast) return;
            shownLast = shown;
            chip.Background = shown ? NotaPalette.Accent : NotaPalette.Well;
            glyph.Foreground = shown ? NotaPalette.InkOn(NotaPalette.Accent) : NotaPalette.TextSecondary;
            ToolTip.SetTip(chip, shown ? Loc.T("arrangement.instrument_key.close") : Loc.T("arrangement.instrument_key.open"));
        }
        Paint();
        _instrumentKeys.Add(Paint);

        chip.PointerPressed += (_, e) =>
        {
            if (!e.GetCurrentPoint(chip).Properties.IsLeftButtonPressed) return;
            e.Handled = true;   // the key, not the header: no reselect, no rebuild under the click
            OpenInstrument(trackId);
            Paint();
        };
        return chip;
    }

    // A hosted plug-in toggles its own window; a built-in (or a plug-in whose window won't
    // open) shows the track's devices in the Detail panel.
    private void OpenInstrument(int trackId)
    {
        if (_engine is not { } eng) return;
        if (IsPluginInstrument(trackId))
        {
            try
            {
                if (eng.PluginEditorIsOpen(trackId, -1)) { eng.ClosePluginEditor(trackId, -1); return; }
                eng.OpenPluginEditor(trackId, -1);
                if (eng.PluginEditorIsOpen(trackId, -1)) return;
            }
            catch { /* the plug-in is gone or not loaded: fall back to its card */ }
        }
        if (SelTrackId != trackId) SelectTrackFromOutside(trackId);
        TrackDevicesRequested?.Invoke(trackId);
    }

    private bool IsPluginInstrument(int trackId)
    {
        try { return _engine is { } eng && eng.TrackInstrumentPluginId(trackId).Length > 0; }
        catch { return false; }
    }

    private bool InstrumentWindowShown(int trackId)
    {
        if (_engine is not { } eng || !IsPluginInstrument(trackId)) return false;
        try { return eng.PluginEditorIsOpen(trackId, -1); }
        catch { return false; }
    }

    // From UpdateMeters (~30 Hz), by elapsed time: four times a second is enough for a window.
    private void SyncInstrumentKeys()
    {
        long now = Environment.TickCount64;
        if (now < _instrumentKeysNextSync) return;
        _instrumentKeysNextSync = now + 250;
        foreach (var paint in _instrumentKeys) paint();
    }
}
