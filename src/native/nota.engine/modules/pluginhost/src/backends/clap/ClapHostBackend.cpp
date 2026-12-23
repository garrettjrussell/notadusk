// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.

#include "backends/clap/ClapHostBackend.h"

#include "backends/clap/ClapPluginInstance.h"
#include "nota/core/DynamicModule.h"
#include "nota/core/Utf8Path.h"
#include "nota/dsp/PluginContracts.h"
#include "nota/pluginhost/IHostedPluginInstance.h"
#include "nota/pluginhost/IPluginHostBackend.h"
#include "nota/pluginhost/PluginHostBackendRegistry.h"

#include <cstdint>
#include <memory>
#include <string>

namespace nota::pluginhost::detail {
namespace {

class ClapHostBackend final : public IPluginHostBackend {
  public:
    dsp::PluginFormatDescriptor descriptor() const override { return dsp::clapFormatDescriptor(); }

    bool supports(const dsp::PluginDescriptor& plugin) const override {
        return plugin.format == dsp::PluginFormatKind::Clap || plugin.formatName == "CLAP";
    }

    // The background loader only maps the file; clap_entry.init runs on the main thread.
    bool preloadBinary(const dsp::PluginDescriptor& plugin, std::string& error) const override {
        if (plugin.fileOrIdentifier.empty()) return true;
        return core::DynamicModule::warm(
            plugin.fileOrIdentifier, core::isDirectoryUtf8(plugin.fileOrIdentifier), error);
    }

    std::unique_ptr<IHostedPluginInstance> createInstance(const dsp::PluginDescriptor& plugin, double sampleRate,
        int32_t maxBlockSize, std::string* error) const override {
        return clap::createClapPluginInstance(plugin, sampleRate, maxBlockSize, error);
    }
};

} // namespace

void registerClapHostBackend(PluginHostBackendRegistry& registry) {
    registry.registerBackend(std::make_shared<ClapHostBackend>());
}

} // namespace nota::pluginhost::detail
