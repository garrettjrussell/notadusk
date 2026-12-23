// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// CLAP discovery (notadusk). A .clap file is a shared library exporting `clap_entry`; its
// plug-in factory lists one or more plug-ins. Each becomes a catalog entry whose file is the
// .clap path and whose unique id is a hash of the CLAP plug-in id, so the host can pick the
// same plug-in out of the factory again (ClapPluginInstance).

#include "backends/clap/ClapScanBackend.h"

#include "nota/core/DynamicModule.h"
#include "nota/core/Utf8Path.h"
#include "nota/dsp/PluginContracts.h"
#include "nota/pluginscanner/IPluginFormatBackend.h"
#include "nota/pluginscanner/PluginFormatRegistry.h"
#include "xml/SimpleXml.h"

#include <clap/clap.h>

#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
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

namespace nota::pluginscanner::detail {
namespace {

std::string lowerAscii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool hasClapExtension(const std::filesystem::path& p) {
    return lowerAscii(core::pathToUtf8(p.extension())) == ".clap";
}

void appendUnique(std::vector<std::string>& out, const std::string& path) {
    if (path.empty()) return;
    for (const auto& existing : out) {
        if (existing == path) return;
    }
    out.push_back(path);
}

#if defined(_WIN32)
std::string envVarUtf8(const wchar_t* name) {
    wchar_t buf[2048]{};
    const DWORD n = ::GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0 || n >= std::size(buf)) return {};
    return core::pathToUtf8(std::filesystem::path(buf));
}
#endif

/// CLAP_PATH: extra folders, separated like PATH.
void appendClapPathEnv(std::vector<std::string>& out) {
#if defined(_WIN32)
    const std::string raw = envVarUtf8(L"CLAP_PATH");
    const char sep = ';';
#else
    const char* env = std::getenv("CLAP_PATH");
    const std::string raw = env != nullptr ? env : "";
    const char sep = ':';
#endif
    std::string token;
    for (char c : raw) {
        if (c == sep) {
            appendUnique(out, token);
            token.clear();
        } else {
            token.push_back(c);
        }
    }
    appendUnique(out, token);
}

std::string featureCategory(const char* const* features, bool& isInstrument) {
    isInstrument = false;
    std::string category;
    for (const char* const* f = features; f != nullptr && *f != nullptr; ++f) {
        const std::string_view feat(*f);
        if (feat == CLAP_PLUGIN_FEATURE_INSTRUMENT) isInstrument = true;
        if (!category.empty()) continue;
        if (feat == CLAP_PLUGIN_FEATURE_SYNTHESIZER) category = "Synth";
        else if (feat == CLAP_PLUGIN_FEATURE_SAMPLER)
            category = "Sampler";
        else if (feat == CLAP_PLUGIN_FEATURE_DRUM || feat == CLAP_PLUGIN_FEATURE_DRUM_MACHINE)
            category = "Drum";
        else if (feat == CLAP_PLUGIN_FEATURE_REVERB)
            category = "Reverb";
        else if (feat == CLAP_PLUGIN_FEATURE_DELAY)
            category = "Delay";
        else if (feat == CLAP_PLUGIN_FEATURE_EQUALIZER)
            category = "EQ";
        else if (feat == CLAP_PLUGIN_FEATURE_COMPRESSOR || feat == CLAP_PLUGIN_FEATURE_LIMITER)
            category = "Dynamics";
        else if (feat == CLAP_PLUGIN_FEATURE_DISTORTION)
            category = "Distortion";
        else if (feat == CLAP_PLUGIN_FEATURE_FILTER)
            category = "Filter";
        else if (feat == CLAP_PLUGIN_FEATURE_ANALYZER)
            category = "Analysis";
    }
    if (category.empty()) category = isInstrument ? "Synth" : "Effect";
    return category;
}

const char* orEmpty(const char* s) {
    return s != nullptr ? s : "";
}

class ClapScanBackend final : public IPluginFormatBackend {
  public:
    dsp::PluginFormatDescriptor descriptor() const override { return dsp::clapFormatDescriptor(); }
    bool isFileBased() const override { return true; }
    bool hasDefaultScanPathBackfill() const override { return true; }

    std::vector<std::string> defaultSearchPaths() const override {
        std::vector<std::string> out;
#if defined(__APPLE__)
        if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
            appendUnique(out, (std::filesystem::path(home) / "Library" / "Audio" / "Plug-Ins" / "CLAP").string());
        }
        appendUnique(out, "/Library/Audio/Plug-Ins/CLAP");
#elif defined(_WIN32)
        if (const std::string cpf = envVarUtf8(L"CommonProgramFiles"); !cpf.empty()) {
            appendUnique(out, core::pathToUtf8(core::utf8ToPath(cpf) / "CLAP"));
        }
        if (const std::string lad = envVarUtf8(L"LOCALAPPDATA"); !lad.empty()) {
            appendUnique(out, core::pathToUtf8(core::utf8ToPath(lad) / "Programs" / "Common" / "CLAP"));
        }
#else
        if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
            appendUnique(out, (std::filesystem::path(home) / ".clap").string());
        }
        appendUnique(out, "/usr/lib/clap");
#endif
        appendClapPathEnv(out);
        return out;
    }

    std::vector<std::string> discoverCandidates(
        const std::vector<std::string>& searchPaths, const std::string& onlyDir) const override {
        std::vector<std::string> roots;
        if (!onlyDir.empty()) roots.push_back(onlyDir);
        else
            roots = searchPaths;

        std::vector<std::string> out;
        std::set<std::string> seen;
        std::error_code ec;
        for (const auto& root : roots) {
            if (root.empty()) continue;
            const std::filesystem::path rootPath = core::utf8ToPath(root);
            if (!std::filesystem::exists(rootPath, ec)) continue;
            if (!std::filesystem::is_directory(rootPath, ec)) {
                if (hasClapExtension(rootPath) && seen.insert(core::pathToUtf8(rootPath)).second) {
                    out.push_back(core::pathToUtf8(rootPath));
                }
                continue;
            }
            std::filesystem::recursive_directory_iterator it(
                rootPath, std::filesystem::directory_options::skip_permission_denied, ec);
            for (const std::filesystem::recursive_directory_iterator end; it != end; it.increment(ec)) {
                if (ec) {
                    ec.clear();
                    continue;
                }
                const auto& entryPath = it->path();
                if (!hasClapExtension(entryPath)) continue;
                // A .clap is a file on Windows and Linux, a bundle folder on macOS: either way, one candidate.
                const bool isDir = it->is_directory(ec);
                if (isDir) it.disable_recursion_pending();
                if (isDir || it->is_regular_file(ec)) {
                    const std::string utf8 = core::pathToUtf8(entryPath);
                    if (seen.insert(utf8).second) out.push_back(utf8);
                }
            }
        }
        return out;
    }

    bool candidateExists(const std::string& candidateId) const override {
        std::error_code ec;
        return !candidateId.empty() && std::filesystem::exists(core::utf8ToPath(candidateId), ec);
    }

    int64_t candidateTimestampMs(const std::string& candidateId) const override {
        if (candidateId.empty()) return 0;
        const std::filesystem::path p = core::utf8ToPath(candidateId);
        std::error_code ec;
        if (!p.is_absolute() || !std::filesystem::exists(p, ec)) return 0;
        const auto mtime = std::filesystem::last_write_time(p, ec);
        if (ec) return 0;
        return static_cast<int64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(mtime.time_since_epoch()).count());
    }

    std::string candidateDisplayName(const std::string& candidateId) const override {
        if (candidateId.empty()) return {};
        return core::pathToUtf8(core::utf8ToPath(candidateId).stem());
    }

    bool probeInWorker(
        const std::string& candidateId, std::vector<dsp::PluginDescriptor>& outDescriptors) const override {
        if (candidateId.empty()) return false;
        core::DynamicModule mod;
        std::string err;
        if (!mod.open(candidateId, core::isDirectoryUtf8(candidateId), err)) return false;
        const auto* entry = static_cast<const clap_plugin_entry_t*>(mod.symbol("clap_entry"));
        if (entry == nullptr || entry->init == nullptr || entry->get_factory == nullptr) return false;
        if (!clap_version_is_compatible(entry->clap_version)) return false;
        if (!entry->init(candidateId.c_str())) return false;

        const auto* factory = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
        if (factory != nullptr && factory->get_plugin_count != nullptr && factory->get_plugin_descriptor != nullptr) {
            const uint32_t count = factory->get_plugin_count(factory);
            for (uint32_t i = 0; i < count && i < 512; ++i) {
                const clap_plugin_descriptor_t* d = factory->get_plugin_descriptor(factory, i);
                if (d == nullptr || d->id == nullptr || d->id[0] == '\0') continue;
                dsp::PluginDescriptor desc;
                bool isInstrument = false;
                desc.category = featureCategory(d->features, isInstrument);
                desc.name = d->name != nullptr && d->name[0] != '\0' ? d->name : candidateDisplayName(candidateId);
                desc.descriptiveName = orEmpty(d->description);
                desc.formatName = "CLAP";
                desc.format = dsp::PluginFormatKind::Clap;
                desc.manufacturerName = orEmpty(d->vendor);
                desc.version = orEmpty(d->version);
                desc.fileOrIdentifier = candidateId;
                desc.uniqueId = clapIdHash(d->id);
                desc.deprecatedUid = desc.uniqueId;
                desc.isInstrument = isInstrument;
                desc.numInputChannels = isInstrument ? 0 : 2;
                desc.numOutputChannels = 2;
                desc.hasSharedContainer = count > 1;
                desc.identifier = computePluginIdentifier(desc);
                outDescriptors.push_back(std::move(desc));
            }
        }
        if (entry->deinit != nullptr) entry->deinit();
        return true;
    }

  private:
    /// FNV-1a of the CLAP plug-in id; the host computes the same (ClapPluginInstance).
    static int32_t clapIdHash(const char* id) {
        uint32_t h = 2166136261u;
        for (const char* p = id; *p != '\0'; ++p) {
            h ^= static_cast<uint8_t>(*p);
            h *= 16777619u;
        }
        return static_cast<int32_t>(h == 0 ? 1u : h);
    }
};

} // namespace

void registerClapFormatBackend(PluginFormatRegistry& registry) {
    registry.registerBackend(std::make_shared<ClapScanBackend>());
}

} // namespace nota::pluginscanner::detail
