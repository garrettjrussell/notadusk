# 125 — Plug-in sandbox (out-of-process hosting)

Status: plan, not started. Follows the in-process crash guard (`pluginhost/src/hosting/PluginGuard*`).

## Why

The crash guard catches faults in calls Nota makes into a plug-in, and in the plug-in's windows on
Nota's UI thread. It can't catch:

- a crash on a thread the plug-in made itself;
- heap corruption (Windows ends the process on purpose);
- a plug-in that damages Nota's memory before it faults.

Bitwig handles all of these by running plug-ins in a helper process. When the helper dies, the
track goes silent and Nota keeps running.

## Shape

```
Nota.App ── nota_engine.dll ── pluginhost ──(shared memory + pipe)── nota-pluginhost.exe
                                 RemoteInstance : IHostedPluginInstance        JUCE / VST2 backends
```

- **`nota-pluginhost.exe`**: a new executable, a sibling of `nota-scanworker.exe`, with the same
  JUCE and VST2 backends linked in.
  - It hosts one or more plug-in instances and serves requests over a named pipe.
  - Audio goes through a shared-memory ring.
- **`RemoteInstance`**: the engine-side class. It implements `IHostedPluginInstance`, so
  PluginInstrument, PluginEffect, the loader and the device cards stay unchanged.
  - `createHostedPluginInstance` picks a remote or an in-process instance.
- **Sandbox modes** (Preferences → Plug-ins, plus a per-plug-in override):
  - *Off*: in-process, as today, with the crash guard.
  - *Per plug-in*: one helper process per plug-in binary. This is the default.
  - *Together*: one shared helper process, the cheapest option.
  - *Per instance*: one helper process for each instance, the safest option.

## Stages

Each stage builds, runs and ships on its own.

1. **Process and pipe.** Build the helper process: launch, handshake, heartbeat, shutdown, and
   clean-up when Nota exits.
   - Pipe RPC covers load, prepare, release, parameters, state, latency, bus layout and the
     descriptor.
   - Exit criterion: a remote plug-in loads, and its parameters and state round-trip, with no audio
     yet.
2. **Audio path.**
   - Each instance gets a shared-memory block with audio buffers, MIDI events, transport and
     parameter changes.
   - Signalling per block uses event objects (Windows) or futex/semaphores (Linux, macOS).
   - The audio thread writes the inputs, signals, then waits with a deadline. If the deadline
     passes, it outputs silence for that block and records a dropout. It never blocks
     indefinitely.
   - Exit criterion: instruments and effects play remotely, and sidechain works.
3. **Crash handling.** When the helper dies, mark its instances crashed, using the same
   card, notice and Try again flow as the crash guard.
   - Try again starts a new helper and restores the last state Nota kept.
   - Exit criterion: killing the helper mid-playback silences only those tracks.
4. **Editor windows.**
   - The helper creates the plug-in window. On Windows it is an owned top-level window, with
     Nota's main window as its owner. The HWND is sent across.
   - Nota's title bar and mix knob move into the helper's window. The mix value travels over the
     pipe.
   - Resizing, focus, keyboard forwarding to Nota's computer keyboard, and preview snapshots
     (rendered in the helper, JPEG sent back).
   - macOS and Linux need their own window bridges.
5. **Parameter feedback.** Parameter-change and gesture notifications from the plug-in, used for
   automation write and MIDI learn, flow back as events. Last-touched parameter tracking too.
6. **Performance.**
   - Batch the remote calls that run each block.
   - Run several instances in one helper on one round trip per block.
   - Pin the helper's audio thread to a real-time priority (MMCSS "Pro Audio").
   - Report the added latency, which is one block if the helper runs a block behind. Choosing
     between zero-latency (same block) and one-block pipelined is a per-mode setting.
7. **Settings and UI.**
   - The sandbox mode preference, and a per-plug-in "Run in sandbox" setting in the browser
     right-click menu and on the device card.
   - A crash counter: a plug-in that crashes keeps the sandbox on.

## Risks and open questions

- **Cost per block.** A cross-process wake costs roughly 5–20 µs per round trip. At a 64-sample
  buffer with many plug-ins this adds up, which is why the default mode groups instances by plug-in
  binary.
- **Copy protection** (iLok, PACE): some plug-ins check their host process. They need testing in a
  helper process. The per-plug-in override covers the ones that refuse.
- **Plug-ins that share state across instances**: the per-instance mode breaks them, so it isn't the
  default.
- **Offline render or export**: it must wait for the helper without the real-time deadline.
- **CLAP and LV2**: these come through the same backends, so they get sandboxed automatically.

## Files (expected)

- New: `src/native/nota.engine/apps/pluginhost-worker/` (the executable)
- New: `modules/pluginhost/src/remote/` (`RemoteInstance`, `HelperProcess`, `SharedBlock`, wire
  format)
- Change: `PluginCommon.cpp` (choose remote or local), `PluginEditorWindow*` (remote editor
  bridge), the preferences UI, and the browser and device card menus.
