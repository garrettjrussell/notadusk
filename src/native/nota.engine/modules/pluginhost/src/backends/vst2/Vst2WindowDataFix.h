// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.

#pragma once

namespace nota::pluginhost::detail::vst2 {

/// Works around a 64-bit bug in old IPlug plug-ins (PG-8X): their text-entry box stores a pointer
/// with the 32-bit SetWindowLongA, which cuts it in half and crashes the host on the next message.
/// Redirects that one import of the plug-in's own module; call after loading, before the editor
/// opens. @p codeAddress is any function inside the module. No-op outside 64-bit Windows.
void fixTruncatedWindowData(const void* codeAddress) noexcept;

} // namespace nota::pluginhost::detail::vst2
