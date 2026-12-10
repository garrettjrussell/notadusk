// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// WinBridges — pure C++ declarations for the Win32 bridges implemented in *_win.cpp.

#pragma once

namespace nota::pluginhost::detail::win {

// Makes a plug-in editor window (an HWND) an owned window of Nota's main window: it stays
// above Nota but not above other apps, minimises with it, and gets no taskbar button of its
// own. Does nothing if no main window is found.
void ownByAppWindow(void* hwnd);

// Hands activation back to the window's owner before it hides. Left to itself, Windows may
// activate another app when an active owned window hides, which sends Nota behind it.
void activateOwner(void* hwnd);

// True while the window is on screen: it exists, is shown and isn't minimised (alone, or with
// its owner). Safe from any thread.
bool isShowing(void* hwnd);

} // namespace nota::pluginhost::detail::win
