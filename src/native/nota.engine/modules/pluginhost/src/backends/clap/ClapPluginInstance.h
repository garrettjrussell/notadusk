// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// ClapPluginInstance — a hosted CLAP plug-in behind IHostedPluginInstance (notadusk).

#pragma once

#include "nota/dsp/PluginContracts.h"
#include "nota/pluginhost/IHostedPluginInstance.h"

#include <cstdint>
#include <memory>
#include <string>

namespace nota::pluginhost::detail::clap {

[[nodiscard]] std::unique_ptr<IHostedPluginInstance> createClapPluginInstance(
    const dsp::PluginDescriptor& plugin, double sampleRate, int32_t maxBlockSize, std::string* error);

} // namespace nota::pluginhost::detail::clap
