// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// ClapModule — one loaded .clap file, shared by every instance made from it (notadusk).
// CLAP wants clap_entry.init once per load and deinit once before unload; the cache keeps
// a module alive while any instance holds it.

#pragma once

#include "nota/core/DynamicModule.h"

#include <clap/clap.h>

#include <cstdint>
#include <memory>
#include <string>

namespace nota::pluginhost::detail::clap {

class ClapModule {
  public:
    ClapModule() = default;
    ~ClapModule();
    ClapModule(const ClapModule&) = delete;
    ClapModule& operator=(const ClapModule&) = delete;

    /// The loaded, initialised module for `path` (shared), or null with `error` set.
    static std::shared_ptr<ClapModule> acquire(const std::string& path, std::string& error);

    [[nodiscard]] const clap_plugin_factory_t* factory() const noexcept { return factory_; }

  private:
    core::DynamicModule module_;
    const clap_plugin_entry_t* entry_ = nullptr;
    const clap_plugin_factory_t* factory_ = nullptr;
};

/// FNV-1a of a CLAP plug-in id: the catalog's unique id for it (the scanner computes the same).
[[nodiscard]] int32_t clapIdHash(const char* id) noexcept;

} // namespace nota::pluginhost::detail::clap
