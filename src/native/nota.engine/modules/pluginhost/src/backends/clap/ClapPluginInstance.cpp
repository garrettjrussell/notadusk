// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// A hosted CLAP plug-in (notadusk). Threads follow the CLAP rules: the instance is made, its
// state saved and loaded, its editor opened and its timers run on the main thread; process()
// runs on the audio thread and is the only place parameter changes reach the plug-in (as
// events). The plug-in's own edits come back as output events and reach Nota's listener from
// the main thread (idleEditor), through a ring, so the audio thread never calls out.

#include "backends/clap/ClapPluginInstance.h"

#include "backends/clap/ClapEvents.h"
#include "backends/clap/ClapModule.h"
#include "nota/dsp/PluginContracts.h"
#include "nota/dsp/rt/TransportInfo.h"
#include "nota/pluginhost/IHostedPluginInstance.h"

#include <clap/clap.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace nota::pluginhost::detail::clap {
namespace {

thread_local bool t_inAudio = false;

#if defined(_WIN32)
constexpr const char* kWindowApi = CLAP_WINDOW_API_WIN32;
#elif defined(__APPLE__)
constexpr const char* kWindowApi = CLAP_WINDOW_API_COCOA;
#else
constexpr const char* kWindowApi = CLAP_WINDOW_API_X11;
#endif

struct ParamInfo {
    clap_id id = 0;
    void* cookie = nullptr;
    double min = 0.0;
    double max = 1.0;
    double def = 0.0;
    std::string name;
};

class ClapPluginInstance final : public IHostedPluginInstance {
  public:
    ClapPluginInstance() {
        host_.clap_version = CLAP_VERSION;
        host_.host_data = this;
        host_.name = "Nota";
        host_.vendor = "Nota";
        host_.url = "";
        host_.version = "1.0";
        host_.get_extension = &ClapPluginInstance::hostGetExtension;
        host_.request_restart = [](const clap_host_t*) {};
        host_.request_process = [](const clap_host_t*) {};
        host_.request_callback = [](const clap_host_t* h) { self(h)->wantsCallback_.store(true); };
        outEvents_.ctx = this;
        outEvents_.try_push = &ClapPluginInstance::tryPushOut;
        inEvents_.reserve(4096);
    }

    ~ClapPluginInstance() override {
        detachNativeEditor();
        release();
        if (plugin_ != nullptr) plugin_->destroy(plugin_);
        plugin_ = nullptr;
        module_.reset();
    }

    bool open(const dsp::PluginDescriptor& plugin, double sampleRate, int32_t maxBlockSize, std::string* error) {
        desc_ = plugin;
        mainThread_ = std::this_thread::get_id();
        std::string err;
        module_ = ClapModule::acquire(plugin.fileOrIdentifier, err);
        if (!module_) return fail(error, err);
        const clap_plugin_factory_t* f = module_->factory();
        const char* pickedId = nullptr;
        const uint32_t count = f->get_plugin_count != nullptr ? f->get_plugin_count(f) : 0;
        for (uint32_t i = 0; i < count; ++i) {
            const clap_plugin_descriptor_t* d = f->get_plugin_descriptor(f, i);
            if (d == nullptr || d->id == nullptr) continue;
            if (clapIdHash(d->id) == plugin.uniqueId || (count == 1 && pickedId == nullptr)) pickedId = d->id;
        }
        if (pickedId == nullptr) return fail(error, "this CLAP plug-in is no longer in its file");
        plugin_ = f->create_plugin(f, &host_, pickedId);
        if (plugin_ == nullptr) return fail(error, "the CLAP plug-in could not be created");
        if (!plugin_->init(plugin_)) {
            plugin_->destroy(plugin_);
            plugin_ = nullptr;
            return fail(error, "the CLAP plug-in failed to initialise");
        }
        params_ = ext<clap_plugin_params_t>(CLAP_EXT_PARAMS);
        state_ = ext<clap_plugin_state_t>(CLAP_EXT_STATE);
        gui_ = ext<clap_plugin_gui_t>(CLAP_EXT_GUI);
        latencyExt_ = ext<clap_plugin_latency_t>(CLAP_EXT_LATENCY);
        tailExt_ = ext<clap_plugin_tail_t>(CLAP_EXT_TAIL);
        timerExt_ = ext<clap_plugin_timer_support_t>(CLAP_EXT_TIMER_SUPPORT);
        name_ = plugin_->desc != nullptr && plugin_->desc->name != nullptr ? plugin_->desc->name : plugin.name;
        if (desc_.name.empty()) desc_.name = name_;
        desc_.formatName = "CLAP";
        desc_.format = dsp::PluginFormatKind::Clap;
        loadParams();
        configureBuses(false);
        prepare(sampleRate, maxBlockSize);
        return true;
    }

    std::string name() const override { return name_; }
    std::string formatId() const override { return "CLAP"; }
    std::string identifier() const override { return desc_.identifier; }
    dsp::PluginDescriptor descriptor() const override { return desc_; }

    bool isParallelRenderSafe() const override {
        static const bool serial = [] {
            const char* v = std::getenv("NOTA_SERIAL_CLAP");
            return v != nullptr && v[0] == '1';
        }();
        return !serial;
    }
    int32_t minProcessChannels(int32_t) const override { return 0; }

    bool configureBuses(bool wantSidechain) override {
        if (plugin_ == nullptr) return false;
        inPorts_.clear();
        outPorts_.clear();
        if (const auto* ports = ext<clap_plugin_audio_ports_t>(CLAP_EXT_AUDIO_PORTS)) {
            for (int dir = 0; dir < 2; ++dir) {
                const bool isInput = dir == 0;
                const uint32_t n = ports->count(plugin_, isInput);
                for (uint32_t i = 0; i < n; ++i) {
                    clap_audio_port_info_t info{};
                    if (!ports->get(plugin_, i, isInput, &info)) continue;
                    (isInput ? inPorts_ : outPorts_).push_back(static_cast<int32_t>(info.channel_count));
                }
            }
        } else {
            if (!desc_.isInstrument) inPorts_.push_back(2);
            outPorts_.push_back(2);
        }
        totalInputs_ = sum(inPorts_);
        totalOutputs_ = sum(outPorts_);
        mainInputs_ = inPorts_.empty() ? 0 : std::min(2, inPorts_[0]);
        mainOutputs_ = outPorts_.empty() ? 0 : std::min(2, outPorts_[0]);
        hasSidechain_ = wantSidechain && inPorts_.size() > 1 && inPorts_[1] > 0;
        scOffset_ = hasSidechain_ ? inPorts_[0] : -1;
        scCount_ = hasSidechain_ ? std::min(2, inPorts_[1]) : 0;

        // Notes as MIDI when the plug-in takes MIDI (CCs and pitch bend come through too),
        // otherwise as CLAP note events.
        useMidi_ = true;
        if (const auto* notes = ext<clap_plugin_note_ports_t>(CLAP_EXT_NOTE_PORTS)) {
            clap_note_port_info_t info{};
            if (notes->count(plugin_, true) > 0 && notes->get(plugin_, 0, true, &info)) {
                useMidi_ = (info.supported_dialects & CLAP_NOTE_DIALECT_MIDI) != 0;
            }
        }
        return true;
    }

    bool prepare(double sampleRate, int32_t maxBlockSize) override {
        if (plugin_ == nullptr) return false;
        if (active_) release();
        sampleRate_ = sampleRate > 0.0 ? sampleRate : 44100.0;
        blockSize_ = std::clamp(maxBlockSize, 1, 8192);
        allocateBuffers();
        if (!plugin_->activate(plugin_, sampleRate_, 1, static_cast<uint32_t>(blockSize_))) return false;
        active_ = true;
        latency_.store(latencyExt_ != nullptr ? static_cast<int32_t>(latencyExt_->get(plugin_)) : 0);
        return true;
    }

    void release() override {
        if (plugin_ == nullptr || !active_) return;
        if (processing_) {
            // The audio thread is quiet while Nota releases a device; stop_processing belongs to it.
            t_inAudio = true;
            plugin_->stop_processing(plugin_);
            t_inAudio = false;
            processing_ = false;
        }
        plugin_->deactivate(plugin_);
        active_ = false;
    }

    double sampleRate() const noexcept override { return sampleRate_; }
    int32_t latencySamples() const override { return latency_.load(); }
    double tailSeconds() const override {
        if (tailExt_ == nullptr || plugin_ == nullptr || sampleRate_ <= 0.0) return 0.0;
        const uint32_t tail = tailExt_->get(plugin_);
        if (tail == 0 || tail >= 0x7fffffffu) return 0.0;
        return static_cast<double>(tail) / sampleRate_;
    }
    int32_t mainInputChannelCount() const override { return mainInputs_; }
    int32_t mainOutputChannelCount() const override { return mainOutputs_; }
    int32_t totalInputChannelCount() const override { return totalInputs_; }
    int32_t totalOutputChannelCount() const override { return totalOutputs_; }
    bool hasSidechain() const override { return hasSidechain_; }
    int32_t sidechainChannelOffset() const override { return scOffset_; }
    int32_t sidechainChannelCount() const override { return scCount_; }

    void process(float* const* channels, int32_t numChannels, int32_t frames, const dsp::HostedMidiEvent* midiEvents,
        int32_t numMidiEvents, const dsp::TransportInfo* transport) override {
        if (plugin_ == nullptr || !active_ || channels == nullptr || frames <= 0) return;
        const int32_t n = std::min(frames, blockSize_);
        t_inAudio = true;
        if (!processing_) processing_ = plugin_->start_processing(plugin_);

        inEvents_.clear();
        pushPendingParams();
        pushMidi(midiEvents, numMidiEvents, n);

        const int32_t inCopy = std::min(totalInputs_, numChannels);
        for (int32_t c = 0; c < static_cast<int32_t>(inStorage_.size()); ++c) {
            float* dst = inStorage_[static_cast<size_t>(c)].data();
            if (c < inCopy && channels[c] != nullptr) std::copy_n(channels[c], n, dst);
            else
                std::fill_n(dst, n, 0.0f);
        }
        for (auto& ch : outStorage_) std::fill_n(ch.data(), n, 0.0f);

        clap_event_transport_t tr{};
        fillTransport(tr, transport);
        clap_process_t proc{};
        proc.steady_time = steadyTime_;
        proc.frames_count = static_cast<uint32_t>(n);
        proc.transport = &tr;
        proc.audio_inputs = inBufs_.data();
        proc.audio_inputs_count = static_cast<uint32_t>(inBufs_.size());
        proc.audio_outputs = outBufs_.data();
        proc.audio_outputs_count = static_cast<uint32_t>(outBufs_.size());
        proc.in_events = inEvents_.list();
        proc.out_events = &outEvents_;
        if (processing_) plugin_->process(plugin_, &proc);
        steadyTime_ += n;
        t_inAudio = false;

        const int32_t outCopy = std::min(totalOutputs_, numChannels);
        for (int32_t c = 0; c < outCopy; ++c) {
            if (channels[c] != nullptr) std::copy_n(outStorage_[static_cast<size_t>(c)].data(), n, channels[c]);
        }
    }

    int32_t paramCount() const override { return static_cast<int32_t>(paramInfo_.size()); }
    std::string paramId(int32_t index) const override {
        return valid(index) ? "clap-" + std::to_string(paramInfo_[static_cast<size_t>(index)].id) : std::string{};
    }
    std::string paramName(int32_t index) const override {
        if (!valid(index)) return {};
        const auto& p = paramInfo_[static_cast<size_t>(index)];
        return p.name.empty() ? "Param " + std::to_string(index + 1) : p.name;
    }
    std::string paramText(int32_t index) const override {
        if (!valid(index) || params_ == nullptr || params_->value_to_text == nullptr) return {};
        const auto& p = paramInfo_[static_cast<size_t>(index)];
        char buf[128]{};
        if (!params_->value_to_text(plugin_, p.id, plain(p, paramGet(index)), buf, sizeof(buf))) return {};
        return buf;
    }
    float paramDefault(int32_t index) const override {
        return valid(index)
                   ? normalized(paramInfo_[static_cast<size_t>(index)], paramInfo_[static_cast<size_t>(index)].def)
                   : 0.0f;
    }
    float paramGet(int32_t index) const override {
        return valid(index) ? values_[static_cast<size_t>(index)].load(std::memory_order_relaxed) : 0.0f;
    }
    void paramSet(int32_t index, float normalizedValue) override {
        if (!valid(index)) return;
        const float v = std::clamp(normalizedValue, 0.0f, 1.0f);
        values_[static_cast<size_t>(index)].store(v, std::memory_order_relaxed);
        pending_[static_cast<size_t>(index)].store(true, std::memory_order_release);
        anyPending_.store(true, std::memory_order_release);
    }
    int32_t paramIndexOfId(const std::string& id) const override {
        if (id.rfind("clap-", 0) != 0) return -1;
        char* end = nullptr;
        const unsigned long raw = std::strtoul(id.c_str() + 5, &end, 10);
        if (end == id.c_str() + 5 || *end != '\0') return -1;
        const auto it = indexOf_.find(static_cast<clap_id>(raw));
        return it != indexOf_.end() ? it->second : -1;
    }
    void setListener(IHostedPluginListener* listener) override { listener_.store(listener, std::memory_order_release); }
    IHostedPluginListener* listener() const noexcept override { return listener_.load(std::memory_order_acquire); }

    std::vector<uint8_t> getState() const override {
        std::vector<uint8_t> out;
        if (state_ == nullptr || plugin_ == nullptr) return out;
        clap_ostream_t os{};
        os.ctx = &out;
        os.write = [](const clap_ostream_t* s, const void* buf, uint64_t size) -> int64_t {
            auto* v = static_cast<std::vector<uint8_t>*>(s->ctx);
            const auto* b = static_cast<const uint8_t*>(buf);
            v->insert(v->end(), b, b + size);
            return static_cast<int64_t>(size);
        };
        if (!state_->save(plugin_, &os)) out.clear();
        return out;
    }

    void setState(const uint8_t* data, int32_t size) override {
        if (state_ == nullptr || plugin_ == nullptr || data == nullptr || size <= 0) return;
        struct Reader {
            const uint8_t* data;
            uint64_t size;
            uint64_t pos;
        } reader{data, static_cast<uint64_t>(size), 0};
        clap_istream_t is{};
        is.ctx = &reader;
        is.read = [](const clap_istream_t* s, void* buf, uint64_t want) -> int64_t {
            auto* r = static_cast<Reader*>(s->ctx);
            const uint64_t n = std::min(want, r->size - r->pos);
            std::memcpy(buf, r->data + r->pos, n);
            r->pos += n;
            return static_cast<int64_t>(n);
        };
        if (state_->load(plugin_, &is)) refreshValues();
    }

    bool hasEditor() const override {
        return gui_ != nullptr && plugin_ != nullptr && gui_->is_api_supported(plugin_, kWindowApi, false);
    }

    bool preferredEditorSize(int32_t& width, int32_t& height) override {
        if (!guiCreated_) return false;
#if defined(_WIN32)
        // The window the plug-in made inside ours is in screen pixels, as Nota expects. Some
        // plug-ins (Odin2) report get_size unscaled instead, which drew them cropped.
        if (HWND child = ::GetWindow(static_cast<HWND>(parentHandle_), GW_CHILD)) {
            RECT r{};
            if (::GetWindowRect(child, &r) && r.right > r.left && r.bottom > r.top) {
                width = static_cast<int32_t>(r.right - r.left);
                height = static_cast<int32_t>(r.bottom - r.top);
                return true;
            }
        }
#endif
        uint32_t w = 0;
        uint32_t h = 0;
        if (!gui_->get_size(plugin_, &w, &h) || w == 0 || h == 0) return false;
        width = static_cast<int32_t>(w);
        height = static_cast<int32_t>(h);
        return true;
    }

    bool attachNativeEditor(void* nativeParentHandle, EditorResizeCallback onResize) override {
        if (!hasEditor() || nativeParentHandle == nullptr) return false;
        if (guiCreated_) detachNativeEditor();
        if (!gui_->create(plugin_, kWindowApi, false)) return false;
        guiCreated_ = true;
        parentHandle_ = nativeParentHandle;
        onResize_ = std::move(onResize);
#if defined(_WIN32)
        const UINT dpi = ::GetDpiForWindow(static_cast<HWND>(nativeParentHandle));
        if (dpi > 0) gui_->set_scale(plugin_, static_cast<double>(dpi) / 96.0);
#endif
        clap_window_t win{};
        win.api = kWindowApi;
#if defined(__linux__) || defined(__FreeBSD__)
        win.x11 = static_cast<clap_xwnd>(reinterpret_cast<uintptr_t>(nativeParentHandle));
#else
        win.ptr = nativeParentHandle;
#endif
        if (!gui_->set_parent(plugin_, &win)) {
            detachNativeEditor();
            return false;
        }
        gui_->show(plugin_);
        return true;
    }

    void detachNativeEditor() override {
        if (guiCreated_ && gui_ != nullptr && plugin_ != nullptr) {
            gui_->hide(plugin_);
            gui_->destroy(plugin_);
        }
        guiCreated_ = false;
        parentHandle_ = nullptr;
        onResize_ = nullptr;
    }

    void idleEditor() override {
        if (plugin_ == nullptr) return;
        if (wantsCallback_.exchange(false)) plugin_->on_main_thread(plugin_);
        if (wantsLatency_.exchange(false) && latencyExt_ != nullptr) {
            latency_.store(static_cast<int32_t>(latencyExt_->get(plugin_)));
        }
        if (timerExt_ != nullptr) {
            const auto now = std::chrono::steady_clock::now();
            for (auto& t : timers_) {
                if (now - t.last >= std::chrono::milliseconds(t.periodMs)) {
                    t.last = now;
                    timerExt_->on_timer(plugin_, t.id);
                }
            }
        }
        auto* l = listener_.load(std::memory_order_acquire);
        ClapParamNotice notice;
        while (notices_.pop(notice)) {
            if (l == nullptr) continue;
            if (notice.kind == ClapParamNotice::Value) l->onParameterChanged(notice.index, notice.normalized);
            else if (notice.kind == ClapParamNotice::GestureBegin)
                l->onGestureBegin(notice.index);
            else
                l->onGestureEnd(notice.index);
        }
    }

  private:
    struct Timer {
        clap_id id;
        uint32_t periodMs;
        std::chrono::steady_clock::time_point last;
    };

    static ClapPluginInstance* self(const clap_host_t* h) { return static_cast<ClapPluginInstance*>(h->host_data); }
    template <typename T> const T* ext(const char* id) const {
        return plugin_ != nullptr && plugin_->get_extension != nullptr
                   ? static_cast<const T*>(plugin_->get_extension(plugin_, id))
                   : nullptr;
    }
    static bool fail(std::string* error, const std::string& why) {
        if (error != nullptr) *error = why;
        return false;
    }
    static int32_t sum(const std::vector<int32_t>& v) {
        int32_t s = 0;
        for (int32_t x : v) s += std::max(0, x);
        return s;
    }
    bool valid(int32_t index) const { return index >= 0 && index < static_cast<int32_t>(paramInfo_.size()); }
    static double plain(const ParamInfo& p, float norm) { return p.min + (p.max - p.min) * static_cast<double>(norm); }
    static float normalized(const ParamInfo& p, double value) {
        if (p.max <= p.min) return 0.0f;
        return static_cast<float>(std::clamp((value - p.min) / (p.max - p.min), 0.0, 1.0));
    }

    void loadParams() {
        paramInfo_.clear();
        indexOf_.clear();
        if (params_ != nullptr) {
            const uint32_t n = params_->count(plugin_);
            for (uint32_t i = 0; i < n; ++i) {
                clap_param_info_t info{};
                if (!params_->get_info(plugin_, i, &info)) continue;
                if ((info.flags & CLAP_PARAM_IS_HIDDEN) != 0) continue;
                ParamInfo p;
                p.id = info.id;
                p.cookie = info.cookie;
                p.min = info.min_value;
                p.max = info.max_value;
                p.def = info.default_value;
                p.name = info.name;
                indexOf_[p.id] = static_cast<int32_t>(paramInfo_.size());
                paramInfo_.push_back(std::move(p));
            }
        }
        values_ = std::make_unique<std::atomic<float>[]>(paramInfo_.size());
        pending_ = std::make_unique<std::atomic<bool>[]>(paramInfo_.size());
        for (size_t i = 0; i < paramInfo_.size(); ++i) pending_[i].store(false);
        refreshValues();
    }

    void refreshValues() {
        for (size_t i = 0; i < paramInfo_.size(); ++i) {
            const auto& p = paramInfo_[i];
            double v = p.def;
            if (params_ != nullptr) params_->get_value(plugin_, p.id, &v);
            values_[i].store(normalized(p, v), std::memory_order_relaxed);
        }
    }

    void allocateBuffers() {
        const auto frames = static_cast<size_t>(blockSize_);
        inStorage_.assign(static_cast<size_t>(totalInputs_), std::vector<float>(frames, 0.0f));
        outStorage_.assign(static_cast<size_t>(totalOutputs_), std::vector<float>(frames, 0.0f));
        inPtrs_.resize(inStorage_.size());
        outPtrs_.resize(outStorage_.size());
        for (size_t c = 0; c < inStorage_.size(); ++c) inPtrs_[c] = inStorage_[c].data();
        for (size_t c = 0; c < outStorage_.size(); ++c) outPtrs_[c] = outStorage_[c].data();
        auto build = [](std::vector<clap_audio_buffer_t>& bufs, const std::vector<int32_t>& ports,
                         std::vector<float*>& ptrs) {
            bufs.assign(ports.size(), clap_audio_buffer_t{});
            size_t offset = 0;
            for (size_t p = 0; p < ports.size(); ++p) {
                bufs[p].channel_count = static_cast<uint32_t>(std::max(0, ports[p]));
                bufs[p].data32 = ptrs.empty() ? nullptr : ptrs.data() + offset;
                offset += bufs[p].channel_count;
            }
        };
        build(inBufs_, inPorts_, inPtrs_);
        build(outBufs_, outPorts_, outPtrs_);
    }

    void pushPendingParams() noexcept {
        if (!anyPending_.exchange(false, std::memory_order_acq_rel)) return;
        for (size_t i = 0; i < paramInfo_.size(); ++i) {
            if (!pending_[i].exchange(false, std::memory_order_acq_rel)) continue;
            const auto& p = paramInfo_[i];
            clap_event_param_value_t ev{};
            ev.header = {static_cast<uint32_t>(sizeof(ev)), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
            ev.param_id = p.id;
            ev.cookie = p.cookie;
            ev.note_id = -1;
            ev.port_index = -1;
            ev.channel = -1;
            ev.key = -1;
            ev.value = plain(p, values_[i].load(std::memory_order_relaxed));
            inEvents_.push(ev);
        }
    }

    void pushMidi(const dsp::HostedMidiEvent* events, int32_t count, int32_t frames) noexcept {
        if (events == nullptr) return;
        for (int32_t i = 0; i < count; ++i) {
            const auto& src = events[i];
            const auto time = static_cast<uint32_t>(std::clamp(src.samplePosition, 0, std::max(0, frames - 1)));
            if (useMidi_) {
                clap_event_midi_t ev{};
                ev.header = {static_cast<uint32_t>(sizeof(ev)), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0};
                ev.port_index = 0;
                ev.data[0] = src.data[0];
                ev.data[1] = src.data[1];
                ev.data[2] = src.data[2];
                inEvents_.push(ev);
                continue;
            }
            const uint8_t status = src.data[0] & 0xF0;
            const bool on = status == 0x90 && src.data[2] > 0;
            const bool off = status == 0x80 || (status == 0x90 && src.data[2] == 0);
            if (!on && !off) continue;
            clap_event_note_t ev{};
            ev.header = {static_cast<uint32_t>(sizeof(ev)), time, CLAP_CORE_EVENT_SPACE_ID,
                static_cast<uint16_t>(on ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF), 0};
            ev.note_id = -1;
            ev.port_index = 0;
            ev.channel = static_cast<int16_t>(src.data[0] & 0x0F);
            ev.key = static_cast<int16_t>(src.data[1] & 0x7F);
            ev.velocity = static_cast<double>(src.data[2]) / 127.0;
            inEvents_.push(ev);
        }
    }

    void fillTransport(clap_event_transport_t& tr, const dsp::TransportInfo* t) const noexcept {
        tr.header = {static_cast<uint32_t>(sizeof(tr)), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0};
        tr.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_HAS_SECONDS_TIMELINE |
                   CLAP_TRANSPORT_HAS_TIME_SIGNATURE;
        tr.tempo = 120.0;
        tr.tsig_num = 4;
        tr.tsig_denom = 4;
        if (t == nullptr) return;
        const auto beats = [](double ppq) {
            return static_cast<clap_beattime>(std::llround(ppq * CLAP_BEATTIME_FACTOR));
        };
        const int32_t num = t->tsNum > 0 ? t->tsNum : 4;
        const int32_t den = t->tsDenom > 0 ? t->tsDenom : 4;
        const double barBeats = static_cast<double>(num) * 4.0 / static_cast<double>(den);
        const double seconds = sampleRate_ > 0.0 ? static_cast<double>(t->timeInSamples) / sampleRate_ : 0.0;
        tr.tempo = t->bpm > 0.0 ? t->bpm : 120.0;
        tr.song_pos_beats = beats(t->ppqPosition);
        tr.song_pos_seconds = static_cast<clap_sectime>(std::llround(seconds * CLAP_SECTIME_FACTOR));
        tr.loop_start_beats = beats(t->ppqLoopStart);
        tr.loop_end_beats = beats(t->ppqLoopEnd);
        const double bar = barBeats > 0.0 ? std::floor(t->ppqPosition / barBeats) : 0.0;
        tr.bar_start = beats(bar * barBeats);
        tr.bar_number = static_cast<int32_t>(bar);
        tr.tsig_num = static_cast<uint16_t>(num);
        tr.tsig_denom = static_cast<uint16_t>(den);
        if (t->isPlaying) tr.flags |= CLAP_TRANSPORT_IS_PLAYING;
        if (t->isLooping) tr.flags |= CLAP_TRANSPORT_IS_LOOP_ACTIVE;
    }

    static bool CLAP_ABI tryPushOut(const clap_output_events_t* list, const clap_event_header_t* ev) {
        auto* me = static_cast<ClapPluginInstance*>(list->ctx);
        if (ev == nullptr || ev->space_id != CLAP_CORE_EVENT_SPACE_ID) return true;
        if (ev->type == CLAP_EVENT_PARAM_VALUE) {
            const auto* pv = reinterpret_cast<const clap_event_param_value_t*>(ev);
            const auto it = me->indexOf_.find(pv->param_id);
            if (it == me->indexOf_.end()) return true;
            const float norm = normalized(me->paramInfo_[static_cast<size_t>(it->second)], pv->value);
            me->values_[static_cast<size_t>(it->second)].store(norm, std::memory_order_relaxed);
            me->notices_.push({ClapParamNotice::Value, it->second, norm});
        } else if (ev->type == CLAP_EVENT_PARAM_GESTURE_BEGIN || ev->type == CLAP_EVENT_PARAM_GESTURE_END) {
            const auto* g = reinterpret_cast<const clap_event_param_gesture_t*>(ev);
            const auto it = me->indexOf_.find(g->param_id);
            if (it == me->indexOf_.end()) return true;
            me->notices_.push({ev->type == CLAP_EVENT_PARAM_GESTURE_BEGIN ? ClapParamNotice::GestureBegin
                                                                          : ClapParamNotice::GestureEnd,
                it->second, 0.0f});
        }
        return true;
    }

    // ---- Host extensions ----------------------------------------------------------------
    static const void* CLAP_ABI hostGetExtension(const clap_host_t*, const char* id);

    static const clap_host_log_t kLog;
    static const clap_host_thread_check_t kThreadCheck;
    static const clap_host_params_t kParams;
    static const clap_host_state_t kState;
    static const clap_host_gui_t kGui;
    static const clap_host_latency_t kLatency;
    static const clap_host_tail_t kTail;
    static const clap_host_timer_support_t kTimers;
    static const clap_host_audio_ports_t kAudioPorts;
    static const clap_host_note_ports_t kNotePorts;

    std::shared_ptr<ClapModule> module_;
    const clap_plugin_t* plugin_ = nullptr;
    clap_host_t host_{};
    const clap_plugin_params_t* params_ = nullptr;
    const clap_plugin_state_t* state_ = nullptr;
    const clap_plugin_gui_t* gui_ = nullptr;
    const clap_plugin_latency_t* latencyExt_ = nullptr;
    const clap_plugin_tail_t* tailExt_ = nullptr;
    const clap_plugin_timer_support_t* timerExt_ = nullptr;
    dsp::PluginDescriptor desc_;
    std::string name_;
    std::thread::id mainThread_;
    double sampleRate_ = 44100.0;
    int32_t blockSize_ = 512;
    std::vector<int32_t> inPorts_;
    std::vector<int32_t> outPorts_;
    int32_t totalInputs_ = 0;
    int32_t totalOutputs_ = 0;
    int32_t mainInputs_ = 0;
    int32_t mainOutputs_ = 0;
    bool hasSidechain_ = false;
    int32_t scOffset_ = -1;
    int32_t scCount_ = 0;
    bool useMidi_ = true;
    bool active_ = false;
    bool processing_ = false;
    bool guiCreated_ = false;
    void* parentHandle_ = nullptr;
    int64_t steadyTime_ = 0;
    std::atomic<int32_t> latency_{0};
    std::atomic<bool> wantsCallback_{false};
    std::atomic<bool> wantsLatency_{false};
    EditorResizeCallback onResize_;
    std::vector<Timer> timers_;
    clap_id nextTimer_ = 1;
    std::vector<ParamInfo> paramInfo_;
    std::unordered_map<clap_id, int32_t> indexOf_;
    std::unique_ptr<std::atomic<float>[]> values_;
    std::unique_ptr<std::atomic<bool>[]> pending_;
    std::atomic<bool> anyPending_{false};
    ClapInputEvents inEvents_;
    clap_output_events_t outEvents_{};
    ClapNoticeRing notices_;
    std::vector<std::vector<float>> inStorage_;
    std::vector<std::vector<float>> outStorage_;
    std::vector<float*> inPtrs_;
    std::vector<float*> outPtrs_;
    std::vector<clap_audio_buffer_t> inBufs_;
    std::vector<clap_audio_buffer_t> outBufs_;
    std::atomic<IHostedPluginListener*> listener_{nullptr};
};

const clap_host_log_t ClapPluginInstance::kLog = {[](const clap_host_t*, clap_log_severity, const char*) {}};

const clap_host_thread_check_t ClapPluginInstance::kThreadCheck = {
    [](const clap_host_t* h) { return std::this_thread::get_id() == self(h)->mainThread_; },
    [](const clap_host_t*) { return t_inAudio; },
};

const clap_host_params_t ClapPluginInstance::kParams = {
    [](const clap_host_t*, clap_param_rescan_flags) {}, [](const clap_host_t*, clap_id, clap_param_clear_flags) {},
    [](const clap_host_t*) {}, // Nota processes every block, so a flush comes with the next one
};

const clap_host_state_t ClapPluginInstance::kState = {[](const clap_host_t*) {}};

const clap_host_gui_t ClapPluginInstance::kGui = {
    [](const clap_host_t*) {},
    [](const clap_host_t* h, uint32_t w, uint32_t hgt) {
        auto* me = self(h);
        if (!me->onResize_) return false;
        me->onResize_(static_cast<int32_t>(w), static_cast<int32_t>(hgt));
        return true;
    },
    [](const clap_host_t*) { return false; },
    [](const clap_host_t*) { return false; },
    [](const clap_host_t*, bool) {},
};

const clap_host_latency_t ClapPluginInstance::kLatency = {
    [](const clap_host_t* h) { self(h)->wantsLatency_.store(true); }};

const clap_host_tail_t ClapPluginInstance::kTail = {[](const clap_host_t*) {}};

const clap_host_timer_support_t ClapPluginInstance::kTimers = {
    [](const clap_host_t* h, uint32_t periodMs, clap_id* id) {
        auto* me = self(h);
        if (id == nullptr) return false;
        *id = me->nextTimer_++;
        me->timers_.push_back({*id, std::max<uint32_t>(periodMs, 15), std::chrono::steady_clock::now()});
        return true;
    },
    [](const clap_host_t* h, clap_id id) {
        auto& timers = self(h)->timers_;
        timers.erase(
            std::remove_if(timers.begin(), timers.end(), [id](const Timer& t) { return t.id == id; }), timers.end());
        return true;
    },
};

const clap_host_audio_ports_t ClapPluginInstance::kAudioPorts = {
    [](const clap_host_t*, uint32_t) { return false; },
    [](const clap_host_t*, uint32_t) {},
};

const clap_host_note_ports_t ClapPluginInstance::kNotePorts = {
    [](const clap_host_t*) -> uint32_t { return CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI; },
    [](const clap_host_t*, uint32_t) {},
};

const void* CLAP_ABI ClapPluginInstance::hostGetExtension(const clap_host_t*, const char* id) {
    if (id == nullptr) return nullptr;
    const std::string_view e(id);
    if (e == CLAP_EXT_LOG) return &kLog;
    if (e == CLAP_EXT_THREAD_CHECK) return &kThreadCheck;
    if (e == CLAP_EXT_PARAMS) return &kParams;
    if (e == CLAP_EXT_STATE) return &kState;
    if (e == CLAP_EXT_GUI) return &kGui;
    if (e == CLAP_EXT_LATENCY) return &kLatency;
    if (e == CLAP_EXT_TAIL) return &kTail;
    if (e == CLAP_EXT_TIMER_SUPPORT) return &kTimers;
    if (e == CLAP_EXT_AUDIO_PORTS) return &kAudioPorts;
    if (e == CLAP_EXT_NOTE_PORTS) return &kNotePorts;
    return nullptr;
}

} // namespace

std::unique_ptr<IHostedPluginInstance> createClapPluginInstance(
    const dsp::PluginDescriptor& plugin, double sampleRate, int32_t maxBlockSize, std::string* error) {
    auto inst = std::make_unique<ClapPluginInstance>();
    if (!inst->open(plugin, sampleRate, maxBlockSize, error)) return nullptr;
    return inst;
}

} // namespace nota::pluginhost::detail::clap
