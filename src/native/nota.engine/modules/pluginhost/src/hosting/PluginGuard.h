// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// PluginGuard — in-process crash protection for hosted plug-ins. Every call into a plug-in runs
// under a structured-exception guard (Windows): a fault inside the plug-in marks it crashed
// instead of ending Nota, and from then on Nota never calls into it again (it is left loaded,
// never destroyed — its memory is not to be trusted). The plug-in's own windows on the UI thread
// are guarded the same way. Faults on the plug-in's own threads, or a plug-in that corrupts
// Nota's memory before faulting, are beyond what an in-process guard can catch.

#pragma once

#include "nota/dsp/PluginContracts.h"
#include "nota/pluginhost/IHostedPluginInstance.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

namespace nota::pluginhost::detail {

// One plug-in binary (every instance of it shares the module, and so its fate).
struct CrashState {
    std::string name;
    std::string path; // lower-case, '\\'-separated file or bundle path of the binary
    std::atomic<bool> crashed{false};
    std::atomic<bool> noticed{false};  // the app has been told
    std::atomic<bool> serviced{false}; // the UI-thread clean-up has run
    std::atomic<uint32_t> code{0};     // the exception code
};

// Runs fn(ctx); false (with the exception code) if it faulted. Never throws a fault onward;
// C++ exceptions pass through untouched.
bool runGuarded(void (*fn)(void*), void* ctx, uint32_t* code);

// Runs f() unless the plug-in crashed already; false if it is (or just became) crashed.
template <class F> bool guardedCall(CrashState& s, F&& f) {
    if (s.crashed.load(std::memory_order_acquire)) return false;
    using Fn = std::remove_reference_t<F>;
    uint32_t code = 0;
    if (runGuarded([](void* p) { (*static_cast<Fn*>(p))(); }, &f, &code)) return true;
    s.code.store(code, std::memory_order_relaxed);
    s.crashed.store(true, std::memory_order_release);
    return false;
}

// The shared state for a plug-in binary (made on first use, kept for the session).
std::shared_ptr<CrashState> crashStateFor(const dsp::PluginDescriptor& desc);

// Every plug-in binary seen this session.
std::vector<std::shared_ptr<CrashState>> allCrashStates();

// Called on the UI thread when a crashed plug-in is first seen there (hide its windows, …).
// The returned token unregisters the callback when it is destroyed.
std::shared_ptr<void> onCrashOnUiThread(const std::shared_ptr<CrashState>& s, std::function<void()> fn);

// UI thread, each tick: run crash clean-ups and guard any new windows of hosted plug-ins.
void serviceCrashGuards();

// The names of plug-ins that crashed since the last call, '\n'-separated (empty if none).
std::string takeCrashNotice();

// Wraps a plug-in instance so every call into it is guarded by s.
std::unique_ptr<IHostedPluginInstance> guardInstance(
    std::unique_ptr<IHostedPluginInstance> inner, std::shared_ptr<CrashState> s);

// The crash state guarding p (nullptr for an instance that isn't guarded).
std::shared_ptr<CrashState> crashStateOf(IHostedPluginInstance& p);

namespace win {
// Guards the window procedures of every window on this thread (and under `root`, if given)
// whose code lives in a guarded plug-in's binary. Windows only; a no-op elsewhere.
void guardPluginWindows(void* root);
} // namespace win

} // namespace nota::pluginhost::detail
