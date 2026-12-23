// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.

#include "backends/clap/ClapModule.h"

#include "nota/core/DynamicModule.h"
#include "nota/core/Utf8Path.h"

#include <clap/clap.h>

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace nota::pluginhost::detail::clap {
namespace {

std::mutex& cacheMutex() {
    static std::mutex m;
    return m;
}

std::map<std::string, std::weak_ptr<ClapModule>>& cache() {
    static std::map<std::string, std::weak_ptr<ClapModule>> c;
    return c;
}

} // namespace

ClapModule::~ClapModule() {
    if (entry_ != nullptr && entry_->deinit != nullptr) entry_->deinit();
    entry_ = nullptr;
    factory_ = nullptr;
    module_.close();
}

std::shared_ptr<ClapModule> ClapModule::acquire(const std::string& path, std::string& error) {
    const std::lock_guard<std::mutex> lock(cacheMutex());
    if (auto existing = cache()[path].lock()) return existing;

    auto mod = std::make_shared<ClapModule>();
    if (!mod->module_.open(path, core::isDirectoryUtf8(path), error)) {
        if (error.empty()) error = "failed to open CLAP binary";
        return nullptr;
    }
    const auto* entry = static_cast<const clap_plugin_entry_t*>(mod->module_.symbol("clap_entry"));
    if (entry == nullptr || entry->init == nullptr || entry->get_factory == nullptr) {
        error = "CLAP entry point (clap_entry) not found";
        return nullptr;
    }
    if (!clap_version_is_compatible(entry->clap_version)) {
        error = "CLAP version not supported";
        return nullptr;
    }
    if (!entry->init(path.c_str())) {
        error = "CLAP entry init failed";
        return nullptr;
    }
    mod->entry_ = entry;
    mod->factory_ = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    if (mod->factory_ == nullptr) {
        error = "CLAP plug-in factory missing";
        return nullptr; // the destructor deinits
    }
    cache()[path] = mod;
    return mod;
}

int32_t clapIdHash(const char* id) noexcept {
    uint32_t h = 2166136261u;
    for (const char* p = id; p != nullptr && *p != '\0'; ++p) {
        h ^= static_cast<uint8_t>(*p);
        h *= 16777619u;
    }
    return static_cast<int32_t>(h == 0 ? 1u : h);
}

} // namespace nota::pluginhost::detail::clap
