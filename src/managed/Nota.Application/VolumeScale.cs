// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// The travel of a track / master volume fader (notadusk): up to +15 dB, on a dB scale so 0 dB
// sits at three quarters of the travel instead of near the start. The top quarter spans
// 0 … +15 dB evenly; below unity the travel runs evenly in dB down to −60 dB, and the very bottom
// is silence. The value stays a linear gain (what the engine and projects store); only the
// fader's position goes through this scale.

using System;

namespace Nota.Application;

public static class VolumeScale
{
    public const double MaxDb = 15.0, MinDb = -60.0, UnityPos = 0.75;

    /// <summary>The loudest gain a volume fader reaches: +15 dB, ×5.62.</summary>
    public static readonly double MaxGain = Math.Pow(10.0, MaxDb / 20.0);

    /// <summary>A fader position (0..1) for a linear gain.</summary>
    public static double ToPos(double gain)
    {
        if (!(gain > 0)) return 0;
        double db = 20.0 * Math.Log10(gain);
        if (db <= MinDb) return 0;
        return db >= 0 ? Math.Min(1.0, UnityPos + db / MaxDb * (1.0 - UnityPos)) : UnityPos * (1.0 - db / MinDb);
    }

    /// <summary>The linear gain at a fader position (0..1).</summary>
    public static double ToGain(double pos)
    {
        pos = Math.Clamp(pos, 0.0, 1.0);
        if (pos <= 1e-4) return 0;
        double db = pos >= UnityPos ? (pos - UnityPos) / (1.0 - UnityPos) * MaxDb : MinDb * (1.0 - pos / UnityPos);
        return Math.Pow(10.0, db / 20.0);
    }
}
