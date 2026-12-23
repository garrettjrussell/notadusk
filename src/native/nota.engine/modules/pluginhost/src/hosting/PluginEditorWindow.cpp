// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.

#include "hosting/PluginEditorWindow.h"

#include "nota/dsp/Device.h"

#include "hosting/EditorSnapshot.h"
#include "hosting/MacBridges.h"
#include "hosting/PluginGuard.h"
#include "hosting/WinBridges.h"
#include "nota/core/EditorKeys.h"
#include "nota/pluginhost/IHostedPluginInstance.h"

#include <cmath>
#include <cstddef>
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_extra/juce_gui_extra.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nota::pluginhost::detail {
namespace {

#if !defined(__APPLE__)
int32_t editorKeyCode(const juce::KeyPress& key) {
    const int code = key.getKeyCode();
    static const int fkeys[] = {juce::KeyPress::F1Key, juce::KeyPress::F2Key, juce::KeyPress::F3Key,
        juce::KeyPress::F4Key, juce::KeyPress::F5Key, juce::KeyPress::F6Key, juce::KeyPress::F7Key,
        juce::KeyPress::F8Key, juce::KeyPress::F9Key, juce::KeyPress::F10Key, juce::KeyPress::F11Key,
        juce::KeyPress::F12Key, juce::KeyPress::F13Key, juce::KeyPress::F14Key, juce::KeyPress::F15Key,
        juce::KeyPress::F16Key, juce::KeyPress::F17Key, juce::KeyPress::F18Key, juce::KeyPress::F19Key,
        juce::KeyPress::F20Key, juce::KeyPress::F21Key, juce::KeyPress::F22Key, juce::KeyPress::F23Key,
        juce::KeyPress::F24Key};
    for (int i = 0; i < 24; ++i) {
        if (code == fkeys[i]) return 0xF704 + i;
    }
    if (code == juce::KeyPress::upKey) return 0xF700;
    if (code == juce::KeyPress::downKey) return 0xF701;
    if (code == juce::KeyPress::leftKey) return 0xF702;
    if (code == juce::KeyPress::rightKey) return 0xF703;
    if (code == juce::KeyPress::homeKey) return 0xF729;
    if (code == juce::KeyPress::endKey) return 0xF72B;
    if (code == juce::KeyPress::pageUpKey) return 0xF72C;
    if (code == juce::KeyPress::pageDownKey) return 0xF72D;
    if (code == juce::KeyPress::deleteKey) return 0xF728;
    if (code == juce::KeyPress::backspaceKey) return 0x7F;
    if (code == juce::KeyPress::returnKey) return '\r';
    if (code == juce::KeyPress::escapeKey) return 0x1B;
    if (code == juce::KeyPress::tabKey) return '\t';
    if (code == juce::KeyPress::spaceKey) return ' ';
    const auto ch = key.getTextCharacter();
    return ch > 0x20 && ch != 0x7F ? static_cast<int32_t>(ch) : 0;
}
#endif

/// Native child view wrapper for non-JUCE backends (VST2, CLAP, LV2).
class NativeEditorContainer final : public juce::Component, private juce::Timer {
  public:
    explicit NativeEditorContainer(IHostedPluginInstance& instance) : instance_(instance) {
        int32_t w = 640;
        int32_t h = 400;
        if (instance_.preferredEditorSize(w, h) && w > 0 && h > 0) {
            const double scale = screenScale();
            preferredW_ = std::clamp(static_cast<int>(std::lround(w / scale)), 64, 4096);
            preferredH_ = std::clamp(static_cast<int>(std::lround(h / scale)), 64, 4096);
        }
        setOpaque(true);
        setSize(preferredW_, preferredH_);

#if defined(__APPLE__)
        void* rawContainer = mac::createPluginContainerNsView(preferredW_, preferredH_);
        embedded_.setView(rawContainer);
        mac::releasePluginContainerNsView(rawContainer);
#endif
        embedded_.setBounds(0, 0, preferredW_, preferredH_);
        addAndMakeVisible(embedded_);

        // Register watcher AFTER embedded_ so embedded_ attaches its native NSView/HWND/X11 peer first.
        watcher_ = std::make_unique<PeerWatcher>(*this);
    }

    ~NativeEditorContainer() override {
        watcher_.reset();
        detach();
#if defined(__APPLE__)
        embedded_.setView(nullptr);
#endif
    }

    void paint(juce::Graphics& g) override { g.fillAll(juce::Colours::black); }

    void resized() override {
        if (recursiveResize_) return;
        const juce::ScopedValueSetter<bool> guard(recursiveResize_, true);
        embedded_.setBounds(getLocalBounds());
        syncEmbeddedBounds();
    }

    void childBoundsChanged(juce::Component* child) override {
        if (child != &embedded_ || recursiveResize_ || !attached_) return;
        int32_t rw = 0;
        int32_t rh = 0;
        if (instance_.preferredEditorSize(rw, rh) && rw > 0 && rh > 0) applyEditorSize(rw, rh);
    }

  private:
    class PeerWatcher final : public juce::ComponentMovementWatcher {
      public:
        explicit PeerWatcher(NativeEditorContainer& owner) : juce::ComponentMovementWatcher(&owner), owner_(owner) {}

        void componentPeerChanged() override { owner_.syncAttachment(); }
        void componentVisibilityChanged() override { owner_.syncAttachment(); }
        void componentMovedOrResized(bool, bool) override { owner_.syncEmbeddedBounds(); }

      private:
        NativeEditorContainer& owner_;
    };

    void timerCallback() override {
        if (attached_ && isShowing()) instance_.idleEditor();
    }

    void syncEmbeddedBounds() {
#if defined(__APPLE__)
        embedded_.resizeViewToFit();
#elif defined(_WIN32)
        embedded_.updateHWNDBounds();
#elif defined(__linux__) || defined(__FreeBSD__)
        embedded_.updateEmbeddedBounds();
#endif
    }

    /// Screen pixels per component unit (notadusk). A VST2 or CLAP editor on Windows gives its size
    /// in screen pixels, but JUCE sizes components in scaled units, so at 150% display scaling the
    /// window came out half as big again as the editor, the rest black. 1 elsewhere.
    double screenScale() const {
#if defined(_WIN32)
        if (auto* peer = getPeer()) return std::max(1.0, peer->getPlatformScaleFactor());
        if (auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay())
            return std::max(1.0, display->scale);
#endif
        return 1.0;
    }

    void applyEditorSize(int32_t rawW, int32_t rawH) {
        if (recursiveResize_) return;
        const juce::ScopedValueSetter<bool> guard(recursiveResize_, true);
        const double scale = screenScale();
        const int w = std::clamp(static_cast<int>(std::lround(rawW / scale)), 64, 4096);
        const int h = std::clamp(static_cast<int>(std::lround(rawH / scale)), 64, 4096);
        if (getWidth() != w || getHeight() != h) setSize(w, h);
        embedded_.setBounds(0, 0, w, h);
        if (auto* top = findParentComponentOfClass<juce::DocumentWindow>()) {
            if (top->getContentComponent() == this) top->setContentComponentSize(w, h);
        }
        syncEmbeddedBounds();
    }

    void syncAttachment() {
        auto* peer = getPeer();
        const bool shouldBeAttached = isShowing() && peer != nullptr;
        if (shouldBeAttached && !attached_) {
            attachToHost();
        } else if (!shouldBeAttached && attached_) {
            detach();
        }
    }

    void* nativeParentHandle() const noexcept {
#if defined(__APPLE__)
        return embedded_.getView();
#elif defined(_WIN32)
        return embedded_.getHWND();
#elif defined(__linux__) || defined(__FreeBSD__)
        auto* peer = desktop_.getPeer();
        return peer != nullptr ? peer->getNativeHandle() : nullptr;
#else
        return nullptr;
#endif
    }

    void attachToHost() {
        embedded_.setBounds(getLocalBounds());
        syncEmbeddedBounds();
        void* targetHandle = nativeParentHandle();
        if (targetHandle == nullptr) return;

        attached_ = instance_.attachNativeEditor(
            targetHandle, [safeThis = juce::Component::SafePointer(this)](int32_t nw, int32_t nh) {
                juce::MessageManager::callAsync([safeThis, nw, nh] {
                    if (safeThis == nullptr || !safeThis->attached_) return;
                    safeThis->applyEditorSize(nw, nh);
                });
            });
        if (!attached_) return;

        int32_t rw = 0;
        int32_t rh = 0;
        if (instance_.preferredEditorSize(rw, rh) && rw > 0 && rh > 0) applyEditorSize(rw, rh);
        startTimer(20);
    }

    void detach() {
        stopTimer();
        if (attached_) {
            instance_.detachNativeEditor();
            attached_ = false;
        }
    }

#if defined(_WIN32)
    class WinEmbeddedView final : public juce::HWNDComponent {
      public:
        WinEmbeddedView() {
            setOpaque(true);
            inner_.addToDesktop(0);
            if (auto* peer = inner_.getPeer()) setHWND(peer->getNativeHandle());
        }
        ~WinEmbeddedView() override { setHWND(nullptr); }
        void paint(juce::Graphics& g) override { g.fillAll(juce::Colours::black); }

      private:
        struct Inner final : public juce::Component {
            Inner() { setOpaque(true); }
            void paint(juce::Graphics& g) override { g.fillAll(juce::Colours::black); }
        };
        Inner inner_;
    };
#elif defined(__linux__) || defined(__FreeBSD__)
    class LinuxDesktopView final : public juce::Component {
      public:
        LinuxDesktopView() {
            setOpaque(true);
            addToDesktop(0);
        }
        void paint(juce::Graphics& g) override { g.fillAll(juce::Colours::black); }
    };
#endif

    IHostedPluginInstance& instance_;
    int preferredW_ = 640;
    int preferredH_ = 400;
#if defined(__APPLE__)
    juce::NSViewComponent embedded_;
#elif defined(_WIN32)
    WinEmbeddedView embedded_;
#elif defined(__linux__) || defined(__FreeBSD__)
    LinuxDesktopView desktop_;
    juce::XEmbedComponent embedded_{juce::XEmbedComponentOptions{}
            .withClientWindow(reinterpret_cast<unsigned long>(
                desktop_.getPeer() != nullptr ? desktop_.getPeer()->getNativeHandle() : nullptr))
            .withWantsKeyboardFocus(true)
            .withAllowForeignWidgetToResizeComponent(false)
            .withIgnoreXembedMapped()};
#else
    juce::Component embedded_;
#endif
    std::unique_ptr<PeerWatcher> watcher_;
    bool attached_ = false;
    bool recursiveResize_ = false;
};

/// Clean parameter fallback editor when a non-JUCE plug-in exposes no custom GUI (`hasEditor() == false`).
class GenericHostedPluginEditor final : public juce::Component, private juce::Timer {
  public:
    explicit GenericHostedPluginEditor(IHostedPluginInstance& instance) : instance_(instance) {
        addAndMakeVisible(viewport_);
        viewport_.setViewedComponent(&rows_, false);
        viewport_.setScrollBarsShown(true, false);

        const int32_t total = std::max<int32_t>(0, instance_.paramCount());
        items_.reserve(static_cast<size_t>(total));
        for (int32_t i = 0; i < total; ++i) {
            auto row = std::make_unique<ParamRow>();
            const std::string pName = instance_.paramName(i);
            row->label.setText(pName.empty() ? ("Param " + std::to_string(i + 1)) : pName, juce::dontSendNotification);
            row->label.setColour(juce::Label::textColourId, juce::Colours::lightgrey);
            row->slider.setRange(0.0, 1.0, 0.0001);
            row->slider.setSliderStyle(juce::Slider::LinearHorizontal);
            row->slider.setTextBoxStyle(juce::Slider::TextBoxRight, true, 64, 20);
            row->slider.setValue(static_cast<double>(instance_.paramGet(i)), juce::dontSendNotification);
            ParamRow* raw = row.get();
            row->slider.onDragStart = [this, i, raw] {
                if (updating_) return;
                raw->dragging = true;
                instance_.beginParamGesture(i);
            };
            row->slider.onValueChange = [this, i, raw] {
                if (updating_) return;
                const float val = static_cast<float>(raw->slider.getValue());
                if (raw->dragging) {
                    instance_.paramEditFromEditor(i, val);
                } else {
                    instance_.beginParamGesture(i);
                    instance_.paramEditFromEditor(i, val);
                    instance_.endParamGesture(i);
                }
            };
            row->slider.onDragEnd = [this, i, raw] {
                if (raw->dragging) {
                    raw->dragging = false;
                    instance_.endParamGesture(i);
                }
            };
            rows_.addAndMakeVisible(row->label);
            rows_.addAndMakeVisible(row->slider);
            items_.push_back(std::move(row));
        }
        const int height = std::clamp(static_cast<int>(total) * 32 + 16, 160, 420);
        setSize(420, height);
        startTimerHz(15);
    }

    ~GenericHostedPluginEditor() override {
        stopTimer();
        for (size_t i = 0; i < items_.size(); ++i) {
            if (items_[i]->dragging) {
                items_[i]->dragging = false;
                instance_.endParamGesture(static_cast<int32_t>(i));
            }
        }
    }

    void resized() override {
        viewport_.setBounds(getLocalBounds().reduced(8));
        const int rowW = std::max(200, viewport_.getMaximumVisibleWidth());
        int y = 4;
        for (auto& item : items_) {
            item->label.setBounds(4, y, 140, 24);
            item->slider.setBounds(148, y, std::max(80, rowW - 156), 24);
            y += 30;
        }
        rows_.setSize(rowW, std::max(y + 4, 80));
    }

  private:
    struct ParamRow {
        juce::Label label;
        juce::Slider slider;
        bool dragging = false;
    };

    void timerCallback() override {
        updating_ = true;
        for (size_t i = 0; i < items_.size(); ++i) {
            if (!items_[i]->slider.isMouseButtonDown()) {
                const double val = static_cast<double>(instance_.paramGet(static_cast<int32_t>(i)));
                if (std::abs(items_[i]->slider.getValue() - val) > 1e-6) {
                    items_[i]->slider.setValue(val, juce::dontSendNotification);
                }
            }
        }
        updating_ = false;
    }

    IHostedPluginInstance& instance_;
    juce::Viewport viewport_;
    juce::Component rows_;
    std::vector<std::unique_ptr<ParamRow>> items_;
    bool updating_ = false;
};

class JuceWrapperContent final : public juce::Component {
  public:
    explicit JuceWrapperContent(juce::AudioPluginInstance& inst) {
        if (inst.hasEditor()) { ownedEditor_.reset(inst.createEditorAndMakeActive()); }
        if (ownedEditor_ == nullptr) {
            genericEditor_ = std::make_unique<juce::GenericAudioProcessorEditor>(inst);
            ownedEditor_ = std::move(genericEditor_);
        }
        if (ownedEditor_ != nullptr) {
            addAndMakeVisible(*ownedEditor_);
            setSize(std::max(1, ownedEditor_->getWidth()), std::max(1, ownedEditor_->getHeight()));
        }
    }

    ~JuceWrapperContent() override { removeAllChildren(); }

    void resized() override {
        if (ownedEditor_ != nullptr) ownedEditor_->setBounds(getLocalBounds());
    }

    void childBoundsChanged(juce::Component* child) override {
        if (child == ownedEditor_.get() && ownedEditor_ != nullptr) {
            setSize(std::max(1, ownedEditor_->getWidth()), std::max(1, ownedEditor_->getHeight()));
        }
    }

    bool editorResizable() const {
        if (auto* pe = dynamic_cast<juce::AudioProcessorEditor*>(ownedEditor_.get())) return pe->isResizable();
        return false;
    }

  private:
    std::unique_ptr<juce::AudioProcessorEditor> ownedEditor_;
    std::unique_ptr<juce::GenericAudioProcessorEditor> genericEditor_;
};

/// Nota's own dry/wet for a hosted effect, as a small Mix knob in the window's title bar, so
/// every plug-in gets one whether it has a mix control or not. Follows the device card's knob.
/// The drawn title bar of an effect's window in Nota's colours: a clear Mix knob, and minimise /
/// close buttons that read at any display scale (JUCE's stock ones are faint and small there).
// Set on a window with knobs: the x its name must stop at.
constexpr const char* kTitleRight = "notaTitleRight";

class NotaTitleLook final : public juce::LookAndFeel_V4 {
  public:
    NotaTitleLook()
        : juce::LookAndFeel_V4(ColourScheme(juce::Colour(0xFF1E1F22), juce::Colour(0xFF26282C),
              juce::Colour(0xFF26282C), juce::Colour(0xFF141517), juce::Colour(0xFFE8E9EB), juce::Colour(0xFFFF9F1C),
              juce::Colour(0xFF000000), juce::Colour(0xFFFF9F1C), juce::Colour(0xFFE8E9EB))) {}

    void drawRotarySlider(juce::Graphics& g, int x, int y, int w, int h, float pos, float startAngle, float endAngle,
        juce::Slider& slider) override {
        const auto bounds = juce::Rectangle<float>(
            static_cast<float>(x), static_cast<float>(y), static_cast<float>(w), static_cast<float>(h))
                                .reduced(1.5f);
        const float radius = std::min(bounds.getWidth(), bounds.getHeight()) * 0.5f;
        const auto c = bounds.getCentre();
        const float arcW = std::max(2.0f, radius * 0.2f);
        const float arcR = radius - arcW * 0.5f;
        const float angle = startAngle + pos * (endAngle - startAngle);

        // The track, then the value in orange from the start.
        juce::Path track;
        track.addCentredArc(c.x, c.y, arcR, arcR, 0.0f, startAngle, endAngle, true);
        g.setColour(juce::Colour(0xFF44474D));
        g.strokePath(track, juce::PathStrokeType(arcW, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        const bool bipolar = slider.getProperties().getWithDefault("bipolar", false);
        const float from = bipolar ? 0.5f * (startAngle + endAngle) : startAngle;
        if (std::abs(angle - from) > 0.005f) {
            juce::Path value;
            value.addCentredArc(c.x, c.y, arcR, arcR, 0.0f, std::min(from, angle), std::max(from, angle), true);
            g.setColour(juce::Colour(0xFFFF9F1C));
            g.strokePath(
                value, juce::PathStrokeType(arcW, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }
        // The cap and its pointer.
        const float capR = arcR - arcW * 1.1f;
        g.setColour(juce::Colour(0xFF3A3D42));
        g.fillEllipse(c.x - capR, c.y - capR, capR * 2.0f, capR * 2.0f);
        g.setColour(juce::Colour(0xFF55585E));
        g.drawEllipse(c.x - capR, c.y - capR, capR * 2.0f, capR * 2.0f, 1.0f);
        const auto tip = c.getPointOnCircumference(capR * 0.9f, angle);
        const auto base = c.getPointOnCircumference(capR * 0.25f, angle);
        g.setColour(juce::Colour(0xFFE8E9EB));
        g.drawLine(base.x, base.y, tip.x, tip.y, std::max(1.6f, radius * 0.13f));
    }

    void drawDocumentWindowTitleBar(juce::DocumentWindow& window, juce::Graphics& g, int w, int h, int titleX,
        int titleW, const juce::Image* icon, bool textOnLeft) override {
        const int right = window.getProperties().getWithDefault(kTitleRight, w);
        juce::LookAndFeel_V4::drawDocumentWindowTitleBar(
            window, g, w, h, titleX, std::clamp(right - titleX, 0, std::max(0, titleW)), icon, textOnLeft);
    }

    juce::Button* createDocumentWindowButton(int buttonType) override {
        if (buttonType == juce::DocumentWindow::closeButton) return new TitleButton(true);
        if (buttonType == juce::DocumentWindow::minimiseButton) return new TitleButton(false);
        return juce::LookAndFeel_V4::createDocumentWindowButton(buttonType);
    }

  private:
    class TitleButton final : public juce::Button {
      public:
        explicit TitleButton(bool close) : juce::Button(close ? "close" : "minimise"), close_(close) {}

        void paintButton(juce::Graphics& g, bool over, bool down) override {
            const auto r = getLocalBounds().toFloat();
            if (over || down) {
                g.setColour(close_ ? juce::Colour(down ? 0xFF9E2216 : 0xFFC42B1C)
                                   : juce::Colour(down ? 0xFF33363B : 0xFF3A3D42));
                g.fillRect(r);
            }
            g.setColour(over && close_ ? juce::Colours::white : juce::Colour(0xFFC0C4C9));
            const float s = std::min(r.getWidth(), r.getHeight()) * 0.28f;
            const auto c = r.getCentre();
            if (close_) {
                g.drawLine(c.x - s, c.y - s, c.x + s, c.y + s, 1.6f);
                g.drawLine(c.x - s, c.y + s, c.x + s, c.y - s, 1.6f);
            } else {
                g.drawLine(c.x - s, c.y, c.x + s, c.y, 1.6f);
            }
        }

      private:
        bool close_;
    };
};

class TitleKnob final : public juce::Component, private juce::Timer {
  public:
    static constexpr int kWidth = 118;       // label and knob
    static constexpr int kShortWidth = 70;   // the name alone beside it; the value shows while it turns
    static constexpr int kCompactWidth = 30; // the knob alone, in a very narrow window

    struct Spec {
        double low, high, step, rest; // rest: where a double-click puts it
        double scale;                 // knob units per unit of the stored value
        juce::String name;
        juce::String tooltip;
        juce::String (*text)(double);
    };

    static Spec mix() {
        return {0.0, 100.0, 1.0, 100.0, 100.0, "Mix", "Dry/wet for this plug-in. Double-click for 100 %.",
            [](double v) { return juce::String(juce::roundToInt(v)) + " %"; }};
    }
    static Spec gain() {
        const double most = dsp::Device::kMaxPluginGainDb;
        return {
            -most, most, 0.1, 0.0, 1.0, "Gain", "Extra gain after this plug-in. Double-click for 0 dB.", [](double v) {
                const double shown = std::abs(v) < 0.05 ? 0.0 : v;
                return juce::String(shown > 0.0 ? "+" : "") + juce::String(shown, 1) + " dB";
            }};
    }

    TitleKnob(Spec spec, std::function<float()> get, std::function<void(float)> set)
        : spec_(std::move(spec)), get_(std::move(get)), set_(std::move(set)) {
        label_.setFont(juce::FontOptions(13.0f, juce::Font::bold));
        label_.setColour(juce::Label::textColourId, juce::Colour(0xFFC0C4C9));
        label_.setJustificationType(juce::Justification::centredRight);
        label_.setInterceptsMouseClicks(false, false);
        label_.setBorderSize({});

        knob_.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        knob_.setTextBoxStyle(juce::Slider::NoTextBox, true, 0, 0);
        knob_.setRange(spec_.low, spec_.high, spec_.step);
        knob_.setDoubleClickReturnValue(true, spec_.rest);
        knob_.setMouseDragSensitivity(160);
        knob_.setWantsKeyboardFocus(false);
        knob_.setTooltip(spec_.tooltip);
        // The value arc grows from the middle when the range has a centre.
        knob_.getProperties().set("bipolar", spec_.low < 0.0);
        knob_.setColour(juce::Slider::rotarySliderFillColourId, juce::Colour(0xFFFF9F1C));
        knob_.setColour(juce::Slider::rotarySliderOutlineColourId, juce::Colour(0xFF1A1B1E));
        knob_.setColour(juce::Slider::thumbColourId, juce::Colour(0xFFE8E9EB));
        knob_.setValue(current(), juce::dontSendNotification);
        knob_.onValueChange = [this] {
            if (set_) set_(static_cast<float>(knob_.getValue() / spec_.scale));
            showValue();
        };
        knob_.onDragEnd = [this] { showValue(); };
        showValue();

        addAndMakeVisible(label_);
        addAndMakeVisible(knob_);
        startTimerHz(8);
    }

    ~TitleKnob() override { stopTimer(); }

    void resized() override {
        auto area = getLocalBounds();
        const int side = std::max(18, area.getHeight());
        knob_.setBounds(area.removeFromRight(side).withSizeKeepingCentre(side, side));
        label_.setVisible(getWidth() > kCompactWidth);
        label_.setBounds(area.withTrimmedRight(4));
        showValue();
    }

  private:
    double current() const {
        return get_ ? std::clamp(static_cast<double>(get_()) * spec_.scale, spec_.low, spec_.high) : spec_.rest;
    }

    void showValue() {
        const auto value = spec_.text(knob_.getValue());
        const bool roomy = getWidth() > kShortWidth;
        label_.setText(roomy                       ? spec_.name + " " + value
                       : knob_.isMouseButtonDown() ? value
                                                   : spec_.name,
            juce::dontSendNotification);
    }

    // Picks up changes from the device card or a loaded project while the window is open.
    void timerCallback() override {
        if (knob_.isMouseButtonDown()) return;
        const double v = current();
        if (std::abs(v - knob_.getValue()) > spec_.step * 0.5) {
            knob_.setValue(v, juce::dontSendNotification);
            showValue();
        }
    }

    Spec spec_;
    std::function<float()> get_;
    std::function<void(float)> set_;
    juce::Label label_;
    juce::Slider knob_;
};

} // namespace

PluginEditorWindow::PluginEditorWindow(IHostedPluginInstance& p, const HostControls& controls)
    : juce::DocumentWindow(p.name().empty() ? juce::String("Plugin") : juce::String::fromUTF8(p.name().c_str()),
          juce::Colours::black, juce::DocumentWindow::minimiseButton | juce::DocumentWindow::closeButton) {
    // Nota's knobs sit in the title bar, which Windows' own title bar can't hold: the window
    // draws its own (dark, Nota's colours).
    const bool hasKnobs = controls.setMix || controls.setGain;
    if (hasKnobs) {
        titleLook_ = std::make_unique<NotaTitleLook>();
        setLookAndFeel(titleLook_.get());
        setUsingNativeTitleBar(false);
        setTitleBarHeight(34);
        setTitleBarTextCentred(false);
    } else {
        setUsingNativeTitleBar(true);
    }
    setSize(400, 300);
#if defined(_WIN32)
    // Owned by Nota's main window instead: above Nota only, under its taskbar button (WinBridges.h).
    // Done while still hidden, so the taskbar never gives the window a button of its own.
    win::ownByAppWindow(getWindowHandle());
#else
    // On X11 this recreates the desktop peer, so set it before embedding any native editor windows.
    setAlwaysOnTop(true);
#endif

    bool editorResizable = true;
    std::unique_ptr<juce::Component> content;
    if (auto* juceInst = static_cast<juce::AudioPluginInstance*>(p.nativeJuceInstance())) {
        auto juceContent = std::make_unique<JuceWrapperContent>(*juceInst);
        editorResizable = juceContent->editorResizable();
        content = std::move(juceContent);
    } else if (p.hasEditor()) {
        content = std::make_unique<NativeEditorContainer>(p);
    } else {
        content = std::make_unique<GenericHostedPluginEditor>(p);
    }
    setContentOwned(content.release(), true);
    if (hasKnobs) {
        if (controls.setGain)
            knobs_.push_back(std::make_unique<TitleKnob>(TitleKnob::gain(), controls.getGain, controls.setGain));
        if (controls.setMix)
            knobs_.push_back(std::make_unique<TitleKnob>(TitleKnob::mix(), controls.getMix, controls.setMix));
        for (auto& k : knobs_) Component::addAndMakeVisible(*k);
        resized(); // the window was laid out before the knobs existed
    }

    setResizable(editorResizable, false);
    setTopLeftPosition(80, 80);
    juce::Process::makeForegroundProcess();
#if defined(__APPLE__)
    mac::activateApplication();
#endif
    setVisible(true);
    toFront(true);
    installKeyMonitor();
}

void PluginEditorWindow::resized() {
    juce::DocumentWindow::resized();
    if (knobs_.empty()) return;
    // At the right of the title bar, just before the minimise and close buttons.
    const auto bar = getTitleBarArea();
    int right = bar.getRight();
    for (auto* b : {getMinimiseButton(), getCloseButton()})
        if (b != nullptr && b->isVisible()) right = std::min(right, b->getX());
    right -= 12;
    // A narrow plug-in keeps room for its name: the knobs' labels shorten there, then go.
    const int count = static_cast<int>(knobs_.size());
    const int width = right - count * TitleKnob::kWidth >= 120       ? TitleKnob::kWidth
                      : right - count * TitleKnob::kShortWidth >= 80 ? TitleKnob::kShortWidth
                                                                     : TitleKnob::kCompactWidth;
    for (int i = count; --i >= 0;) {
        auto& k = *knobs_[static_cast<size_t>(i)];
        right -= width;
        k.setBounds(right, bar.getY() + 3, width, bar.getHeight() - 6);
        k.toFront(false);
        right -= 6;
    }
    getProperties().set(kTitleRight, right); // the name stops before them
}

void PluginEditorWindow::hide() {
#if defined(_WIN32)
    if (isVisible()) win::activateOwner(getWindowHandle());
#endif
    setVisible(false);
}

void PluginEditorWindow::reshow() {
#if defined(_WIN32)
    if (!isVisible()) win::ownByAppWindow(getWindowHandle());
#endif
    if (isMinimised()) setMinimised(false);
    setVisible(true);
    toFront(true);
}

PluginEditorWindow::~PluginEditorWindow() {
    removeKeyMonitor();
    releaseHeldKeys();
    clearContentComponent();
    knobs_.clear();
    setLookAndFeel(nullptr);
}

bool PluginEditorWindow::keyPressed(const juce::KeyPress& key) {
#if defined(__APPLE__)
    (void)key;
    return false;
#else
    const auto mods = key.getModifiers();
    if (mods.isCommandDown() || mods.isCtrlDown() || mods.isAltDown() || mods.isShiftDown()) return false;
    const int32_t ch = editorKeyCode(key);
    if (!core::editorkeys::claims(ch)) return false;
    if (held_.count(key.getKeyCode()) == 0) {
        held_[key.getKeyCode()] = core::editorkeys::tokenOf(ch);
        core::editorkeys::push(ch, true);
    }
    return true;
#endif
}

bool PluginEditorWindow::keyStateChanged(bool isKeyDown) {
#if !defined(__APPLE__)
    if (!isKeyDown) {
        for (auto it = held_.begin(); it != held_.end();) {
            if (juce::KeyPress::isKeyCurrentlyDown(it->first)) {
                ++it;
                continue;
            }
            core::editorkeys::push(it->second, false);
            it = held_.erase(it);
        }
    }
#else
    (void)isKeyDown;
#endif
    return false;
}

void PluginEditorWindow::releaseHeldKeys() {
    for (const auto& [code, ch] : held_) core::editorkeys::push(ch, false);
    held_.clear();
}

void PluginEditorWindow::installKeyMonitor() {
#if defined(__APPLE__)
    keyMonitor_ = mac::installEditorKeyMonitor(
        getWindowHandle(), [this](int32_t ch, int code, bool isKeyDown, bool hasMods) -> bool {
            if (!isKeyDown) {
                auto it = held_.find(code);
                if (it == held_.end()) return false;
                core::editorkeys::push(it->second, false);
                held_.erase(it);
                return true;
            }
            if (hasMods) return false;
            if (held_.count(code) != 0) return true;
            if (!core::editorkeys::claims(ch)) return false;
            held_[code] = core::editorkeys::tokenOf(ch);
            core::editorkeys::push(ch, true);
            return true;
        });
#endif
}

void PluginEditorWindow::removeKeyMonitor() {
#if defined(__APPLE__)
    keyMonitor_.reset();
#endif
}

EditorHost::~EditorHost() {
    hwnd_.store(nullptr, std::memory_order_release);
    applyOpenState(false);
}

bool EditorHost::isOpen() const noexcept {
    if (!open_.load(std::memory_order_acquire)) return false;
#if defined(_WIN32)
    if (void* h = hwnd_.load(std::memory_order_acquire); h != nullptr) return win::isShowing(h);
#endif
    return true;
}

void EditorHost::applyOpenState(bool nowOpen) {
    const bool prev = open_.exchange(nowOpen, std::memory_order_acq_rel);
    if (prev != nowOpen && onOpenChanged) onOpenChanged(nowOpen);
}

void EditorHost::open(IHostedPluginInstance& p) {
    if (juce::MessageManager::getInstanceWithoutCreating() == nullptr || p.hasCrashed()) return;
    if (window == nullptr) {
        // Making the window makes the plug-in's editor (its code): under the crash guard.
        struct Make {
            EditorHost* host;
            IHostedPluginInstance* plugin;
            std::unique_ptr<PluginEditorWindow> made;
        } make{this, &p, nullptr};
        const bool ok = p.callGuarded(
            [](void* ctx) {
                auto* m = static_cast<Make*>(ctx);
                m->made = std::make_unique<PluginEditorWindow>(*m->plugin, m->host->controls);
            },
            &make);
        if (!ok) {
            (void)make.made.release(); // half-made around a crashed plug-in: never torn down
            applyOpenState(false);
            return;
        }
        window = std::move(make.made);
        win::guardPluginWindows(window->getWindowHandle());
        window->onNoteOn = onNoteOn;
        window->onNoteOff = onNoteOff;
        window->onHide = [this] {
            snapshot();
            applyOpenState(false);
        };
        hwnd_.store(window->getWindowHandle(), std::memory_order_release);
    } else {
        window->reshow();
    }
    applyOpenState(window != nullptr && window->isVisible());
    // The picture of the window is taken once, shortly after it first opens, when the editor
    // has drawn itself. Hiding it takes one only if there is none yet (closed sooner than that).
    snapshotSoon(0);
}

// Tries again a few times while the window is open: a slow editor is still blank at first.
void EditorHost::snapshotSoon(int attempt) {
    static constexpr std::array<int, 4> kDelaysMs{1500, 1500, 3000, 5000};
    if (attempt >= static_cast<int>(kDelaysMs.size())) return;
    std::weak_ptr<int> alive = life_;
    juce::Timer::callAfterDelay(kDelaysMs[static_cast<size_t>(attempt)], [this, alive, attempt] {
        if (alive.expired() || window == nullptr || !window->isVisible()) return;
        win::guardPluginWindows(window->getWindowHandle()); // windows the editor made since it opened
        if (hasPreview && hasPreview()) return;
        snapshot();
        snapshotSoon(attempt + 1);
    });
}

void EditorHost::abandon() {
    hwnd_.store(nullptr, std::memory_order_release);
    if (window != nullptr) {
        // Hidden and let go, not destroyed: tearing it down would run the crashed plug-in's code.
        window->onHide = nullptr;
        window->hide();
        (void)window.release();
    }
    applyOpenState(false);
}

void EditorHost::close() {
    if (window != nullptr && window->isVisible()) {
        snapshot();
        applyOpenState(false);
        window->hide();
    } else {
        applyOpenState(false);
    }
}

void EditorHost::snapshot() {
    if (!window || !onPreview || (hasPreview && hasPreview())) return;
    auto jpeg = snapshotEditor(*window);
    if (!jpeg.empty()) onPreview(std::move(jpeg));
}

} // namespace nota::pluginhost::detail
