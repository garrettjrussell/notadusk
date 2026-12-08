// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// The Inserts list on a full Mixer strip: the track's audio effects, top to bottom, so you can
// see what is on each track from the Mixer. It sits above the sends and shows and hides with
// them (the Sends toggle). A click selects the track (the Detail panel follows); a double-click
// opens a plug-in's own window. A bypassed effect is dimmed. Changes to the effect chain
// rebuild the strips (Shape).

using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.Media;
using Nota.Application.Localization;

namespace Nota.App;

public sealed partial class MixerView
{
    private const int InsertRows = 4;
    private const double InsertRowH = 18, InsertsLabelH = 16;
    internal const double InsertsH = InsertsLabelH + InsertRows * (InsertRowH + 2) + 8;

    /// <summary>The inserts list over the sends (or a blank of the sends' height on a strip that
    /// has none), as one section of <see cref="SendsH"/>.</summary>
    private Control InsertsAndSends(int trackId, Control sends)
        => new StackPanel { Children = { InsertsRow(trackId), sends } };

    private Control InsertsRow(int trackId)
    {
        var list = new StackPanel { Spacing = 2 };
        list.Children.Add(new TextBlock
        {
            Text = Loc.T("mixer.inserts"), FontSize = NotaType.Eyebrow, Foreground = TextTertiary,
            Height = InsertsLabelH, VerticalAlignment = VerticalAlignment.Center,
        });
        int n = trackId >= 0 ? SafeDeviceCount(trackId) : 0;
        for (int i = 0; i < Math.Min(n, InsertRows); i++) list.Children.Add(InsertSlot(trackId, i));
        if (n > InsertRows)
            list.Children.Add(new TextBlock { Text = Loc.F("mixer.inserts_more", n - InsertRows), FontSize = NotaType.Caption, Foreground = TextSecondary });
        return new Border
        {
            Height = InsertsH, BorderBrush = BorderInner, BorderThickness = new Thickness(0, 0, 0, 1),
            Padding = new Thickness(7, 3), ClipToBounds = true, Child = list,
        };
    }

    private Control InsertSlot(int trackId, int index)
    {
        string name = _engine.DeviceName(trackId, index);
        bool bypassed = _engine.DeviceBypassed(trackId, index);
        var slot = new Border
        {
            Height = InsertRowH, CornerRadius = NotaRadius.Field, Background = Sunken, Padding = new Thickness(6, 0),
            Cursor = new Cursor(StandardCursorType.Hand),
            Child = new TextBlock
            {
                Text = name, FontSize = NotaType.Caption, VerticalAlignment = VerticalAlignment.Center,
                Foreground = bypassed ? TextDisabled : TextPrimary, TextTrimming = TextTrimming.CharacterEllipsis,
            },
        };
        ToolTip.SetTip(slot, name);
        slot.PointerPressed += (_, e) =>
        {
            if (e.ClickCount != 2 || !e.GetCurrentPoint(slot).Properties.IsLeftButtonPressed) return;
            e.Handled = true;
            try
            {
                if (_engine.TrackDevicePluginId(trackId, index).Length > 0) _engine.OpenPluginEditor(trackId, index);
                else TrackPicked?.Invoke(trackId);
            }
            catch { /* the effect is gone: the next Shape pass rebuilds the list */ }
        };
        return slot;
    }

    private int SafeDeviceCount(int trackId)
    {
        try { return Math.Max(0, _engine.TrackDeviceCount(trackId)); }
        catch { return 0; }
    }

    // Which effects each track holds and whether they're bypassed, for the rebuild check.
    private void AddInsertsShape(ref HashCode h, int trackId)
    {
        int n = SafeDeviceCount(trackId);
        h.Add(n);
        for (int i = 0; i < n; i++)
        {
            h.Add(_engine.TrackDeviceId(trackId, i));
            h.Add(_engine.DeviceBypassed(trackId, i));
        }
    }
}
