// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// ClapHostBackend — registers CLAP hosting with the plug-in host (notadusk).

#pragma once

namespace nota::pluginhost {
class PluginHostBackendRegistry;
}

namespace nota::pluginhost::detail {

void registerClapHostBackend(PluginHostBackendRegistry& registry);

} // namespace nota::pluginhost::detail
