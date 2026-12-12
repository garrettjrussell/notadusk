// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.

#include "hosting/PluginGuard.h"

#include "nota/dsp/PluginContracts.h"
#include "nota/dsp/rt/TransportInfo.h"
#include "nota/pluginhost/IHostedPluginInstance.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace nota::pluginhost::detail {
namespace {

struct Hook {
    CrashState* state = nullptr;
    std::function<void()> fn;
};

struct Registry {
    std::mutex mx;
    std::map<std::string, std::shared_ptr<CrashState>> byPath; // the live state of each binary
    std::vector<std::shared_ptr<CrashState>> all;              // every state made (never freed)
    std::vector<std::weak_ptr<Hook>> hooks;
};

Registry& registry() {
    static Registry* r = new Registry(); // never destroyed: guarded windows may outlive statics
    return *r;
}

std::string normalisedPath(const std::string& p) {
    std::string out = p;
    for (auto& c : out) { c = c == '/' ? '\\' : static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }
    while (!out.empty() && out.back() == '\\') out.pop_back();
    return out;
}

// Forwards every call to the real instance under the guard. Once crashed, it answers from what
// it last knew (name, state) or with nothing, and never touches the plug-in again.
class GuardedInstance final : public IHostedPluginInstance {
  public:
    GuardedInstance(std::unique_ptr<IHostedPluginInstance> inner, std::shared_ptr<CrashState> s)
        : inner_(std::move(inner)), s_(std::move(s)) {
        guardedCall(*s_, [this] {
            name_ = inner_->name();
            formatId_ = inner_->formatId();
            identifier_ = inner_->identifier();
            descriptor_ = inner_->descriptor();
        });
    }

    ~GuardedInstance() override {
        // A crashed plug-in is left as it is: its destructor would run on broken state.
        if (s_->crashed.load(std::memory_order_acquire) || !guardedCall(*s_, [this] { inner_.reset(); })) {
            (void)inner_.release();
        }
    }

    const std::shared_ptr<CrashState>& state() const noexcept { return s_; }
    bool hasCrashed() const noexcept override { return s_->crashed.load(std::memory_order_acquire); }
    bool callGuarded(void (*fn)(void*), void* ctx) override {
        return guardedCall(*s_, [fn, ctx] { fn(ctx); });
    }

    std::string name() const override { return name_; }
    std::string formatId() const override { return formatId_; }
    std::string identifier() const override { return identifier_; }
    dsp::PluginDescriptor descriptor() const override { return descriptor_; }

    bool isParallelRenderSafe() const override {
        return get(false, [&] { return inner_->isParallelRenderSafe(); });
    }
    int32_t minProcessChannels(int32_t n) const override {
        return get(0, [&] { return inner_->minProcessChannels(n); });
    }

    bool prepare(double sr, int32_t maxBlock) override {
        return get(false, [&] { return inner_->prepare(sr, maxBlock); });
    }
    void release() override {
        guardedCall(*s_, [&] { inner_->release(); });
    }
    bool configureBuses(bool sc) override {
        return get(false, [&] { return inner_->configureBuses(sc); });
    }

    double sampleRate() const noexcept override {
        return get(0.0, [&] { return inner_->sampleRate(); });
    }
    int32_t latencySamples() const override {
        return get(0, [&] { return inner_->latencySamples(); });
    }
    double tailSeconds() const override {
        return get(0.0, [&] { return inner_->tailSeconds(); });
    }
    int32_t mainInputChannelCount() const override {
        return get(0, [&] { return inner_->mainInputChannelCount(); });
    }
    int32_t mainOutputChannelCount() const override {
        return get(0, [&] { return inner_->mainOutputChannelCount(); });
    }
    int32_t totalInputChannelCount() const override {
        return get(0, [&] { return inner_->totalInputChannelCount(); });
    }
    int32_t totalOutputChannelCount() const override {
        return get(0, [&] { return inner_->totalOutputChannelCount(); });
    }
    bool hasSidechain() const override {
        return get(false, [&] { return inner_->hasSidechain(); });
    }
    int32_t sidechainChannelOffset() const override {
        return get(0, [&] { return inner_->sidechainChannelOffset(); });
    }
    int32_t sidechainChannelCount() const override {
        return get(0, [&] { return inner_->sidechainChannelCount(); });
    }

    void process(float* const* channels, int32_t numChannels, int32_t frames, const dsp::HostedMidiEvent* midi,
        int32_t numMidi, const dsp::TransportInfo* transport) override {
        if (!guardedCall(*s_, [&] { inner_->process(channels, numChannels, frames, midi, numMidi, transport); })) {
            // The block it faulted in may hold anything: send silence instead.
            for (int32_t c = 0; c < numChannels; ++c) {
                if (channels[c] != nullptr) std::fill_n(channels[c], frames, 0.0f);
            }
        }
    }

    int32_t paramCount() const override {
        return get(0, [&] { return inner_->paramCount(); });
    }
    std::string paramId(int32_t i) const override {
        return get(std::string{}, [&] { return inner_->paramId(i); });
    }
    std::string paramName(int32_t i) const override {
        return get(std::string{}, [&] { return inner_->paramName(i); });
    }
    std::string paramText(int32_t i) const override {
        return get(std::string{}, [&] { return inner_->paramText(i); });
    }
    float paramDefault(int32_t i) const override {
        return get(0.0f, [&] { return inner_->paramDefault(i); });
    }
    float paramGet(int32_t i) const override {
        return get(0.0f, [&] { return inner_->paramGet(i); });
    }
    void paramSet(int32_t i, float v) override {
        guardedCall(*s_, [&] { inner_->paramSet(i, v); });
    }
    int32_t paramIndexOfId(const std::string& id) const override {
        return get(-1, [&] { return inner_->paramIndexOfId(id); });
    }
    void setListener(IHostedPluginListener* l) override {
        listener_ = l;
        guardedCall(*s_, [&] { inner_->setListener(l); });
    }
    IHostedPluginListener* listener() const noexcept override { return listener_; }

    void paramEditFromEditor(int32_t i, float v) override {
        guardedCall(*s_, [&] { inner_->paramEditFromEditor(i, v); });
    }
    void beginParamGesture(int32_t i) override {
        guardedCall(*s_, [&] { inner_->beginParamGesture(i); });
    }
    void endParamGesture(int32_t i) override {
        guardedCall(*s_, [&] { inner_->endParamGesture(i); });
    }

    // The last state read or written is kept, so a project saved after a crash keeps the
    // plug-in's settings and a reload can bring them back.
    std::vector<uint8_t> getState() const override {
        std::vector<uint8_t> st;
        if (guardedCall(*s_, [&] { st = inner_->getState(); })) {
            const std::lock_guard<std::mutex> lock(stateMx_);
            lastState_ = st;
            return st;
        }
        const std::lock_guard<std::mutex> lock(stateMx_);
        return lastState_;
    }
    void setState(const uint8_t* data, int32_t size) override {
        if (data != nullptr && size > 0) {
            const std::lock_guard<std::mutex> lock(stateMx_);
            lastState_.assign(data, data + size);
        }
        guardedCall(*s_, [&] { inner_->setState(data, size); });
    }

    bool hasEditor() const override {
        return get(false, [&] { return inner_->hasEditor(); });
    }
    bool preferredEditorSize(int32_t& w, int32_t& h) override {
        return get(false, [&] { return inner_->preferredEditorSize(w, h); });
    }
    bool attachNativeEditor(void* parent, EditorResizeCallback onResize) override {
        const bool ok = get(false, [&] { return inner_->attachNativeEditor(parent, std::move(onResize)); });
        if (ok) win::guardPluginWindows(parent);
        return ok;
    }
    void detachNativeEditor() override {
        guardedCall(*s_, [&] { inner_->detachNativeEditor(); });
    }
    void idleEditor() override {
        guardedCall(*s_, [&] { inner_->idleEditor(); });
    }
    void updateAudioWorkgroup(void* wg) override {
        guardedCall(*s_, [&] { inner_->updateAudioWorkgroup(wg); });
    }
    void* nativeJuceInstance() override { return hasCrashed() ? nullptr : inner_->nativeJuceInstance(); }

  private:
    template <class T, class F> T get(T fallback, F&& f) const {
        T out = fallback;
        if (!guardedCall(*s_, [&] { out = f(); })) return fallback;
        return out;
    }

    std::unique_ptr<IHostedPluginInstance> inner_;
    std::shared_ptr<CrashState> s_;
    std::string name_, formatId_, identifier_;
    dsp::PluginDescriptor descriptor_;
    IHostedPluginListener* listener_ = nullptr;
    mutable std::mutex stateMx_;
    mutable std::vector<uint8_t> lastState_;
};

} // namespace

#if !defined(_WIN32)
bool runGuarded(void (*fn)(void*), void* ctx, uint32_t* code) {
    if (code != nullptr) *code = 0;
    fn(ctx);
    return true;
}

namespace win {
void guardPluginWindows(void*) {}
} // namespace win
#endif

std::shared_ptr<CrashState> crashStateFor(const dsp::PluginDescriptor& desc) {
    const std::string path = normalisedPath(desc.fileOrIdentifier.empty() ? desc.identifier : desc.fileOrIdentifier);
    auto& r = registry();
    const std::lock_guard<std::mutex> lock(r.mx);
    auto& slot = r.byPath[path];
    // A binary that crashed starts over (a reload is the user's call); its old instances stay crashed.
    if (!slot || slot->crashed.load(std::memory_order_acquire)) {
        slot = std::make_shared<CrashState>();
        slot->name = desc.name.empty() ? desc.fileOrIdentifier : desc.name;
        slot->path = path;
        r.all.push_back(slot);
    }
    return slot;
}

std::vector<std::shared_ptr<CrashState>> allCrashStates() {
    auto& r = registry();
    const std::lock_guard<std::mutex> lock(r.mx);
    return r.all;
}

std::shared_ptr<void> onCrashOnUiThread(const std::shared_ptr<CrashState>& s, std::function<void()> fn) {
    auto h = std::make_shared<Hook>();
    h->state = s.get();
    h->fn = std::move(fn);
    auto& r = registry();
    const std::lock_guard<std::mutex> lock(r.mx);
    r.hooks.push_back(h);
    return h;
}

void serviceCrashGuards() {
    std::vector<std::shared_ptr<Hook>> due;
    {
        auto& r = registry();
        const std::lock_guard<std::mutex> lock(r.mx);
        r.hooks.erase(
            std::remove_if(r.hooks.begin(), r.hooks.end(), [](const std::weak_ptr<Hook>& w) { return w.expired(); }),
            r.hooks.end());
        for (const auto& s : r.all) {
            if (!s->crashed.load(std::memory_order_acquire) || s->serviced.exchange(true)) continue;
            for (const auto& w : r.hooks) {
                if (auto h = w.lock(); h && h->state == s.get()) due.push_back(h);
            }
        }
    }
    for (const auto& h : due) {
        if (h->fn) h->fn();
    }
    // New windows of hosted plug-ins (timer windows, editors' children), looked for once a second.
    static auto next = std::chrono::steady_clock::time_point{};
    if (const auto now = std::chrono::steady_clock::now(); now >= next) {
        next = now + std::chrono::seconds(1);
        win::guardPluginWindows(nullptr);
    }
}

std::string takeCrashNotice() {
    std::string out;
    auto& r = registry();
    const std::lock_guard<std::mutex> lock(r.mx);
    for (const auto& s : r.all) {
        if (!s->crashed.load(std::memory_order_acquire) || s->noticed.exchange(true)) continue;
        if (!out.empty()) out += '\n';
        out += s->name;
    }
    return out;
}

std::unique_ptr<IHostedPluginInstance> guardInstance(
    std::unique_ptr<IHostedPluginInstance> inner, std::shared_ptr<CrashState> s) {
    if (!inner) return nullptr;
    return std::make_unique<GuardedInstance>(std::move(inner), std::move(s));
}

std::shared_ptr<CrashState> crashStateOf(IHostedPluginInstance& p) {
    auto* g = dynamic_cast<GuardedInstance*>(&p);
    return g != nullptr ? g->state() : nullptr;
}

} // namespace nota::pluginhost::detail
