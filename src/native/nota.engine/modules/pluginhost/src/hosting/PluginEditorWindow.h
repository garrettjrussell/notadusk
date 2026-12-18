// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// PluginEditorWindow — hosts JUCE editors, native OS child views (VST2/CLAP/LV2), or generic parameter UI.

#pragma once

#include "nota/dsp/rt/SpscRingBuffer.h"
#include "nota/pluginhost/IHostedPluginInstance.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace nota::pluginhost::detail {

struct GuiNote {
    bool on = false;
    int32_t pitch = 0;
    float velocity = 0.0f;
};
using GuiNoteQueue = dsp::SpscRingBuffer<GuiNote, 256>;

// Nota's own controls for a hosted plug-in, as knobs in its window's title bar: the dry/wet
// (0..1, effects only) and the output gain (dB).
struct HostControls {
    std::function<float()> getMix;
    std::function<void(float)> setMix;
    std::function<float()> getGain;
    std::function<void(float)> setGain;
};

class PluginEditorWindow : public juce::DocumentWindow {
  public:
    std::function<void(int32_t, float)> onNoteOn;
    std::function<void(int32_t)> onNoteOff;
    std::function<void()> onHide;

    // The controls that can be set get a knob in the title bar.
    explicit PluginEditorWindow(IHostedPluginInstance& p, const HostControls& controls = {});
    ~PluginEditorWindow() override;

    void closeButtonPressed() override {
        if (onHide) onHide();
        releaseHeldKeys();
        hide();
    }

    // Hides the window, handing activation back to Nota first on Windows (WinBridges.h).
    void hide();
    // Shows it again, re-owned by the Nota window in front now on Windows.
    void reshow();

#if defined(_WIN32)
    // No taskbar button of its own: the window is owned by Nota's (WinBridges.h), and this keeps
    // a recreated peer from asking for one again.
    int getDesktopWindowStyleFlags() const override {
        return juce::DocumentWindow::getDesktopWindowStyleFlags() & ~juce::ComponentPeer::windowAppearsOnTaskbar;
    }
#endif

    void resized() override;
    bool keyPressed(const juce::KeyPress& key) override;
    bool keyStateChanged(bool isKeyDown) override;

    void activeWindowStatusChanged() override {
        juce::DocumentWindow::activeWindowStatusChanged();
        if (!isActiveWindow()) releaseHeldKeys();
    }

  private:
    void installKeyMonitor();
    void removeKeyMonitor();
    void releaseHeldKeys();

    std::map<int, int32_t> held_;
    std::shared_ptr<void> keyMonitor_;
    std::unique_ptr<juce::LookAndFeel_V4> titleLook_;     // the title bar Nota draws for the knobs
    std::vector<std::unique_ptr<juce::Component>> knobs_; // its knobs, left to right
};

struct EditorHost {
    ~EditorHost();

    std::unique_ptr<PluginEditorWindow> window;
    std::function<void(int32_t, float)> onNoteOn;
    std::function<void(int32_t)> onNoteOff;
    std::function<void(std::vector<uint8_t>)> onPreview;
    // The device already has a picture of its window: the first one is kept.
    std::function<bool()> hasPreview;
    std::function<void(bool)> onOpenChanged;
    HostControls controls;

    void open(IHostedPluginInstance& p);
    void close();
    // The plug-in crashed: hide the window and let it go without destroying it.
    void abandon();
    // Open and on screen: a minimised editor (its own minimise button) counts as closed, so the
    // track's instrument key doesn't stay lit for a window nobody can see.
    bool isOpen() const noexcept;
    void setSimulatedOpenForTest(bool open) { applyOpenState(open); }

  private:
    void applyOpenState(bool nowOpen);
    void snapshot();
    void snapshotSoon(int attempt);
    std::atomic<bool> open_{false};
    std::atomic<void*> hwnd_{nullptr}; // the editor window's native handle, for isOpen from any thread
    std::shared_ptr<int> life_ = std::make_shared<int>(0); // expires with the host: guards delayed snapshots
};

} // namespace nota::pluginhost::detail
