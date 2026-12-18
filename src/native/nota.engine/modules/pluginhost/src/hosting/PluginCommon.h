// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// PluginCommon — SDK-free shared hosting helpers (channel layout, transport step, catalog lookups).

#pragma once

#include "nota/dsp/PluginContracts.h"
#include "nota/dsp/rt/TransportInfo.h"
#include "nota/pluginhost/IHostedPluginInstance.h"
#include "nota/pluginhost/PluginHostBackendRegistry.h"

#include <array>
#include <vector>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>

namespace nota::pluginhost::detail {

constexpr int32_t kMaxChans = 64;
constexpr int32_t kNoAllocChans = 31;
constexpr int32_t kPluginMaxBlock = 4096;

void appendMidiPreservingReleases(std::vector<dsp::HostedMidiEvent>& dst, const dsp::HostedMidiEvent& event) noexcept;

class HostedProcessBuffer {
  public:
    static constexpr int32_t framesPerCall = 64;
    void prepare(int32_t parameterCount);
    void setRenderParameter(int32_t index, float value);
    void process(IHostedPluginInstance& plugin, float* const* channels, int32_t channelCount, int32_t frames,
        const dsp::HostedMidiEvent* events, int32_t eventCount, const dsp::TransportInfo& time);
    void flush(IHostedPluginInstance& plugin);

  private:
    std::array<std::array<float, framesPerCall>, kMaxChans> samples_{};
    std::vector<dsp::HostedMidiEvent> midi_;
    std::vector<float> desired_;
    std::vector<uint8_t> dirty_;
    std::vector<int32_t> changed_;
    dsp::TransportInfo start_{};
    int32_t position_ = 0, processed_ = 0, channelCount_ = 0;
};

// The host gain of a hosted plug-in, glided over each piece so turning the knob doesn't click.
class HostGain {
  public:
    // Starts at the target on the first piece after this, not with a fade.
    void reset() noexcept { current_ = -1.0f; }

    // Calls fn(frame, gain) for every frame; not at all when the gain is and stays at 0 dB and
    // skipUnity is set.
    template <typename Fn> void run(float targetDb, int32_t frames, bool skipUnity, Fn&& fn) noexcept {
        const float target = targetDb == 0.0f ? 1.0f : std::pow(10.0f, targetDb * 0.05f);
        if (current_ < 0.0f) current_ = target;
        const float from = current_;
        current_ = target;
        if (frames <= 0 || (skipUnity && from == 1.0f && target == 1.0f)) return;
        const float step = (target - from) / static_cast<float>(frames);
        for (int32_t i = 0; i < frames; ++i) fn(i, from == target ? target : from + step * static_cast<float>(i + 1));
    }

  private:
    float current_ = -1.0f;
};

int32_t pluginChannelPtrs(int32_t totalIn, int32_t totalOut, float* const* storagePtrs, int32_t haveChans, float* spare,
    int32_t frames, int32_t minChans, float* (&ptrs)[kMaxChans]);

void advanceTransport(dsp::TransportInfo& ti, int32_t frames, double sr);
void updateGlobalAudioWorkgroup(PluginHostBackendRegistry& registry, void* osWorkgroup);

bool catalogDescriptionByIndex(const std::shared_ptr<dsp::IPluginCatalog>& catalog, int32_t catalogIndex,
    bool instrumentOnly, dsp::PluginDescriptor& out);
bool catalogDescriptionById(const std::shared_ptr<dsp::IPluginCatalog>& catalog, const std::string& identifier,
    bool instrumentOnly, dsp::PluginDescriptor& out);
dsp::PluginDescriptor catalogDescriptionOf(
    const std::shared_ptr<dsp::IPluginCatalog>& catalog, const IHostedPluginInstance& p);

std::unique_ptr<IHostedPluginInstance> createHostedPluginInstance(PluginHostBackendRegistry& registry,
    const dsp::PluginDescriptor& desc, double sr, int32_t maxBlock, std::string* error = nullptr);

} // namespace nota::pluginhost::detail
