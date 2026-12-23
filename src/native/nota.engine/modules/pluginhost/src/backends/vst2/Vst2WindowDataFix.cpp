// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.

#include "backends/vst2/Vst2WindowDataFix.h"

#if defined(_WIN64)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <cstring>
#endif

namespace nota::pluginhost::detail::vst2 {

#if defined(_WIN64)
namespace {

// The text box belongs to the same object as the plug-in window it sits in, and that window holds
// the pointer in full. Only when the low halves match is the cut value replaced by the full one.
LONG WINAPI setWindowLongFixed(HWND window, int index, LONG value) {
    if (index == GWLP_USERDATA && value != 0) {
        const HWND parent = ::GetAncestor(window, GA_PARENT);
        DWORD process = 0;
        if (parent != nullptr && ::GetWindowThreadProcessId(parent, &process) != 0 &&
            process == ::GetCurrentProcessId()) {
            const LONG_PTR full = ::GetWindowLongPtrA(parent, GWLP_USERDATA);
            if (static_cast<LONG>(full) == value && full != static_cast<LONG_PTR>(value)) {
                return static_cast<LONG>(::SetWindowLongPtrA(window, index, full));
            }
        }
    }
    return ::SetWindowLongA(window, index, value);
}

} // namespace

void fixTruncatedWindowData(const void* codeAddress) noexcept {
    HMODULE module = nullptr;
    if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            static_cast<LPCWSTR>(codeAddress), &module) == 0) {
        return;
    }
    auto* base = reinterpret_cast<std::uint8_t*>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;
    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.VirtualAddress == 0 || dir.Size == 0) return;

    for (const auto* lib = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); lib->Name != 0;
        ++lib) {
        if (lib->OriginalFirstThunk == 0) continue;
        if (_stricmp(reinterpret_cast<const char*>(base + lib->Name), "user32.dll") != 0) continue;
        const auto* names = reinterpret_cast<const IMAGE_THUNK_DATA*>(base + lib->OriginalFirstThunk);
        auto* slots = reinterpret_cast<IMAGE_THUNK_DATA*>(base + lib->FirstThunk);
        for (; names->u1.AddressOfData != 0; ++names, ++slots) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            const auto* import = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            if (std::strcmp(reinterpret_cast<const char*>(import->Name), "SetWindowLongA") != 0) continue;
            const auto target = reinterpret_cast<ULONGLONG>(&setWindowLongFixed);
            if (slots->u1.Function == target) continue;
            DWORD previous = 0;
            if (::VirtualProtect(&slots->u1.Function, sizeof(target), PAGE_READWRITE, &previous) == 0) continue;
            slots->u1.Function = target;
            ::VirtualProtect(&slots->u1.Function, sizeof(target), previous, &previous);
        }
    }
}
#else
void fixTruncatedWindowData(const void*) noexcept {}
#endif

} // namespace nota::pluginhost::detail::vst2
