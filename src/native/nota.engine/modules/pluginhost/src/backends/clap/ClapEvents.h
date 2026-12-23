// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Egor Khindikaynen (Nota). See LICENSES/ for license terms.
//
// Real-time helpers for CLAP hosting (notadusk): a fixed-capacity input event list handed
// to clap_plugin.process, and a single-producer ring that carries the plug-in's own
// parameter edits from the audio thread to the main thread. Neither allocates after setup.

#pragma once

#include <clap/clap.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace nota::pluginhost::detail::clap {

/// Events for one process call, in time order as added. Capacity is fixed in reserve().
class ClapInputEvents {
  public:
    ClapInputEvents() {
        list_.ctx = this;
        list_.size = &ClapInputEvents::sizeCb;
        list_.get = &ClapInputEvents::getCb;
    }

    void reserve(size_t capacity) { slots_.resize(capacity); }
    void clear() noexcept { count_ = 0; }
    [[nodiscard]] const clap_input_events_t* list() const noexcept { return &list_; }

    template <typename Event> bool push(const Event& ev) noexcept {
        static_assert(sizeof(Event) <= sizeof(Slot));
        if (count_ >= slots_.size()) return false;
        std::memcpy(&slots_[count_], &ev, sizeof(Event));
        ++count_;
        return true;
    }

  private:
    union Slot {
        clap_event_header_t header;
        clap_event_note_t note;
        clap_event_midi_t midi;
        clap_event_param_value_t param;
    };

    static uint32_t CLAP_ABI sizeCb(const clap_input_events_t* l) {
        return static_cast<uint32_t>(static_cast<const ClapInputEvents*>(l->ctx)->count_);
    }
    static const clap_event_header_t* CLAP_ABI getCb(const clap_input_events_t* l, uint32_t index) {
        const auto* self = static_cast<const ClapInputEvents*>(l->ctx);
        return index < self->count_ ? &self->slots_[index].header : nullptr;
    }

    clap_input_events_t list_{};
    std::vector<Slot> slots_;
    size_t count_ = 0;
};

/// What the plug-in reported about a parameter, for the main thread to pass on.
struct ClapParamNotice {
    enum Kind : uint8_t { Value, GestureBegin, GestureEnd };
    Kind kind = Value;
    int32_t index = 0;
    float normalized = 0.0f;
};

/// Single producer (the thread calling process), single consumer (the main thread).
/// A notice that doesn't fit is dropped; the value cache still holds the latest value.
class ClapNoticeRing {
  public:
    bool push(const ClapParamNotice& n) noexcept {
        const size_t head = head_.load(std::memory_order_relaxed);
        const size_t next = (head + 1) % kSize;
        if (next == tail_.load(std::memory_order_acquire)) return false;
        buf_[head] = n;
        head_.store(next, std::memory_order_release);
        return true;
    }
    bool pop(ClapParamNotice& out) noexcept {
        const size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) return false;
        out = buf_[tail];
        tail_.store((tail + 1) % kSize, std::memory_order_release);
        return true;
    }

  private:
    static constexpr size_t kSize = 1024;
    std::array<ClapParamNotice, kSize> buf_{};
    std::atomic<size_t> head_{0};
    std::atomic<size_t> tail_{0};
};

} // namespace nota::pluginhost::detail::clap
