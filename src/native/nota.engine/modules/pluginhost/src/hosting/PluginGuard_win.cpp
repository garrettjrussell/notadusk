// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// PluginGuard on Windows: structured-exception guards around plug-in calls, and around the
// window procedures of plug-ins' own windows (their editors and hidden timer windows), which
// Windows calls from Nota's message loop rather than through any call of ours.

#include "hosting/PluginGuard.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <commctrl.h>
#include <malloc.h>

#include <cctype>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace nota::pluginhost::detail {
namespace {

// Faults a plug-in's bug raises. Anything else (C++ exceptions, debugger breaks, fail-fast)
// goes on as if the guard weren't there.
int filterFault(DWORD code, uint32_t* out) noexcept {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION:
    case EXCEPTION_ILLEGAL_INSTRUCTION:
    case EXCEPTION_PRIV_INSTRUCTION:
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
    case EXCEPTION_INT_OVERFLOW:
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
    case EXCEPTION_DATATYPE_MISALIGNMENT:
    case EXCEPTION_IN_PAGE_ERROR:
    case EXCEPTION_STACK_OVERFLOW:
    case EXCEPTION_FLT_DIVIDE_BY_ZERO:
    case EXCEPTION_FLT_INVALID_OPERATION:
    case EXCEPTION_FLT_OVERFLOW:
    case EXCEPTION_FLT_UNDERFLOW:
    case EXCEPTION_FLT_STACK_CHECK:
        if (out != nullptr) *out = static_cast<uint32_t>(code);
        return EXCEPTION_EXECUTE_HANDLER;
    default: return EXCEPTION_CONTINUE_SEARCH;
    }
}

std::string lowerPath(const wchar_t* w, int n) {
    if (n <= 0) return {};
    const int len = WideCharToMultiByte(CP_UTF8, 0, w, n, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, n, s.data(), len, nullptr, nullptr);
    for (auto& c : s) c = c == '/' ? '\\' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string modulePath(HMODULE m) {
    static std::map<HMODULE, std::string> cache; // UI thread only
    if (m == nullptr) return {};
    if (auto it = cache.find(m); it != cache.end()) return it->second;
    wchar_t buf[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameW(m, buf, static_cast<DWORD>(std::size(buf)));
    return cache[m] = lowerPath(buf, static_cast<int>(n));
}

HMODULE moduleOfAddress(const void* p) {
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        static_cast<LPCWSTR>(p), &m);
    return m;
}

bool underPath(const std::string& module, const std::string& path) {
    if (path.empty() || module.size() < path.size() || module.compare(0, path.size(), path) != 0) return false;
    return module.size() == path.size() || module[path.size()] == '\\';
}

struct WndCall {
    HWND h;
    UINT m;
    WPARAM w;
    LPARAM l;
    LRESULT r;
};

constexpr UINT_PTR kSubclassId = 0x4E6F7461; // "Nota"

LRESULT CALLBACK guardedWndProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR ref) {
    auto* s = reinterpret_cast<CrashState*>(ref);
    if (m == WM_NCDESTROY) RemoveWindowSubclass(h, guardedWndProc, id);
    if (s->crashed.load(std::memory_order_acquire)) {
        // Never back into the plug-in: keep the window quiet until it is gone.
        if (m == WM_PAINT) {
            PAINTSTRUCT ps;
            if (BeginPaint(h, &ps) != nullptr) EndPaint(h, &ps);
            return 0;
        }
        if (m == WM_TIMER) return 0;
        return DefWindowProcW(h, m, w, l);
    }
    WndCall c{h, m, w, l, 0};
    uint32_t code = 0;
    if (runGuarded(
            [](void* p) {
                auto* k = static_cast<WndCall*>(p);
                k->r = DefSubclassProc(k->h, k->m, k->w, k->l);
            },
            &c, &code)) {
        return c.r;
    }
    s->code.store(code, std::memory_order_relaxed);
    s->crashed.store(true, std::memory_order_release);
    ShowWindow(h, SW_HIDE);
    return 0;
}

struct Scan {
    std::vector<std::shared_ptr<CrashState>> states;
};

void guardOne(HWND h, const Scan& scan) {
    if (GetWindowThreadProcessId(h, nullptr) != GetCurrentThreadId()) return;
    // The window's class module, then its window procedure's module: either in a plug-in's binary.
    const auto classMod = reinterpret_cast<HMODULE>(GetClassLongPtrW(h, GCLP_HMODULE));
    const auto procMod = moduleOfAddress(reinterpret_cast<const void*>(GetWindowLongPtrW(h, GWLP_WNDPROC)));
    const std::string a = modulePath(classMod);
    const std::string b = procMod == classMod ? std::string{} : modulePath(procMod);
    for (const auto& s : scan.states) {
        if (s->crashed.load(std::memory_order_acquire)) continue;
        if (underPath(a, s->path) || underPath(b, s->path)) {
            DWORD_PTR existing = 0;
            if (!GetWindowSubclass(h, guardedWndProc, kSubclassId, &existing)) {
                SetWindowSubclass(h, guardedWndProc, kSubclassId, reinterpret_cast<DWORD_PTR>(s.get()));
            }
            return;
        }
    }
}

BOOL CALLBACK guardEach(HWND h, LPARAM p) {
    const auto& scan = *reinterpret_cast<const Scan*>(p);
    guardOne(h, scan);
    EnumChildWindows(
        h,
        [](HWND c, LPARAM q) -> BOOL {
            guardOne(c, *reinterpret_cast<const Scan*>(q));
            return TRUE;
        },
        p);
    return TRUE;
}

} // namespace

bool runGuarded(void (*fn)(void*), void* ctx, uint32_t* code) {
    uint32_t c = 0;
    __try {
        fn(ctx);
    } __except (filterFault(GetExceptionCode(), &c)) {
        if (c == static_cast<uint32_t>(EXCEPTION_STACK_OVERFLOW)) _resetstkoflw();
        if (code != nullptr) *code = c;
        return false;
    }
    if (code != nullptr) *code = 0;
    return true;
}

namespace win {

void guardPluginWindows(void* root) {
    Scan scan;
    for (auto& s : allCrashStates()) {
        if (!s->crashed.load(std::memory_order_acquire) && !s->path.empty()) scan.states.push_back(std::move(s));
    }
    if (scan.states.empty()) return;
    const auto p = reinterpret_cast<LPARAM>(&scan);
    if (root != nullptr) guardEach(static_cast<HWND>(root), p);
    EnumThreadWindows(GetCurrentThreadId(), guardEach, p);
    // Message-only windows (timers, hidden message pumps) aren't listed by EnumThreadWindows.
    for (HWND h = FindWindowExW(HWND_MESSAGE, nullptr, nullptr, nullptr); h != nullptr;
        h = FindWindowExW(HWND_MESSAGE, h, nullptr, nullptr)) {
        guardOne(h, scan);
    }
}

} // namespace win
} // namespace nota::pluginhost::detail
