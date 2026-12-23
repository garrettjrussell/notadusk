// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// ClapScanBackend — finds .clap files and lists the plug-ins each one holds (notadusk).

#pragma once

namespace nota::pluginscanner {
class PluginFormatRegistry;
}

namespace nota::pluginscanner::detail {

void registerClapFormatBackend(PluginFormatRegistry& registry);

} // namespace nota::pluginscanner::detail
