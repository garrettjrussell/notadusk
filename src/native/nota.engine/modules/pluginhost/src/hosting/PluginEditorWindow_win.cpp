// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// Win32 side of the plug-in editor window: own it by Nota's main window (see WinBridges.h).

#include "hosting/WinBridges.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstring>

namespace nota::pluginhost::detail::win {
namespace {

struct Search {
    HWND self = nullptr;
    HWND found = nullptr;
};

// A visible, unowned top-level window of this UI thread that isn't a JUCE window: the app's own.
bool isAppWindow(HWND h, HWND self) {
    if (h == nullptr || h == self || !IsWindowVisible(h) || GetWindow(h, GW_OWNER) != nullptr) return false;
    if (GetWindowThreadProcessId(h, nullptr) != GetCurrentThreadId()) return false;
    char cls[64] = {};
    GetClassNameA(h, cls, static_cast<int>(sizeof(cls)));
    return std::strncmp(cls, "JUCE", 4) != 0;
}

BOOL CALLBACK findAppWindow(HWND h, LPARAM param) {
    auto* s = reinterpret_cast<Search*>(param);
    if (!isAppWindow(h, s->self)) return TRUE;
    s->found = h;
    return FALSE;
}

} // namespace

void ownByAppWindow(void* hwnd) {
    auto* self = static_cast<HWND>(hwnd);
    if (self == nullptr) return;
    HWND owner = GetForegroundWindow();
    if (!isAppWindow(owner, self)) {
        Search s{self, nullptr};
        EnumThreadWindows(GetCurrentThreadId(), findAppWindow, reinterpret_cast<LPARAM>(&s));
        owner = s.found;
    }
    if (owner == nullptr) return;
    // Owned, and not an app window, so the taskbar groups it under Nota's own button.
    const LONG_PTR ex = GetWindowLongPtrW(self, GWL_EXSTYLE);
    SetWindowLongPtrW(self, GWL_EXSTYLE, (ex & ~static_cast<LONG_PTR>(WS_EX_APPWINDOW | WS_EX_TOPMOST)));
    SetWindowLongPtrW(self, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(owner));
    SetWindowPos(self, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

void activateOwner(void* hwnd) {
    auto* self = static_cast<HWND>(hwnd);
    if (self == nullptr) return;
    HWND owner = GetWindow(self, GW_OWNER);
    if (owner == nullptr || !IsWindowVisible(owner)) return;
    if (IsIconic(owner)) return; // a minimised Nota stays minimised
    SetForegroundWindow(owner);
}

bool isShowing(void* hwnd) {
    auto* self = static_cast<HWND>(hwnd);
    return self != nullptr && IsWindow(self) && IsWindowVisible(self) && !IsIconic(self);
}

} // namespace nota::pluginhost::detail::win
