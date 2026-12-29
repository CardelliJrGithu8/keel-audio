#pragma once

#include <keel/base/types.hpp>
#include <keel/events/event.hpp>
#include <keel/events/transport.hpp>
#include <keel/params/automation_inbox.hpp>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

// Everything scripted for a render, in absolute time (the same space as Block::position). The
// renderer converts entries to block-relative events and automation points as it goes.
// Non-realtime data; allocates freely.

namespace keel::render {

struct TimedEvent {
    base::SamplePosition time = 0;
    events::Event event{}; ///< `frame` is rewritten by the renderer
};

struct TimedAutomation {
    base::SamplePosition time = 0;
    std::uint32_t param = 0; ///< index into the instance's parameter table
    float value = 0.0f;      ///< plain value or plain delta (Modulation)
    params::PointKind kind = params::PointKind::Value;
    params::NoteScope scope{};
};

struct Timeline {
    std::vector<TimedEvent> events;
    std::vector<TimedAutomation> automation;
    std::optional<events::Transport> transport; ///< at the start of the render; positions advance per block

    void noteOn(base::SamplePosition time, std::int16_t key, float velocity = 1.0f, std::int16_t channel = 0,
                std::int32_t id = events::NoteId::kAny) {
        events.push_back(TimedEvent{time, events::Event::makeNoteOn(0, events::NoteId{id, 0, channel, key}, velocity)});
    }
    void noteOff(base::SamplePosition time, std::int16_t key, float velocity = 0.5f, std::int16_t channel = 0,
                 std::int32_t id = events::NoteId::kAny) {
        events.push_back(TimedEvent{time, events::Event::makeNoteOff(0, events::NoteId{id, 0, channel, key}, velocity)});
    }
    void point(base::SamplePosition time, std::uint32_t param, float value,
               params::PointKind kind = params::PointKind::Value) {
        automation.push_back(TimedAutomation{time, param, value, kind, {}});
    }

    /// Stable sort of both lists by time (events at the same time keep their order).
    void sort() {
        std::stable_sort(events.begin(), events.end(),
                         [](const TimedEvent& a, const TimedEvent& b) { return a.time < b.time; });
        std::stable_sort(automation.begin(), automation.end(),
                         [](const TimedAutomation& a, const TimedAutomation& b) { return a.time < b.time; });
    }

    [[nodiscard]] bool isSorted() const noexcept {
        return std::is_sorted(events.begin(), events.end(),
                              [](const TimedEvent& a, const TimedEvent& b) { return a.time < b.time; }) &&
               std::is_sorted(automation.begin(), automation.end(),
                              [](const TimedAutomation& a, const TimedAutomation& b) { return a.time < b.time; });
    }

    [[nodiscard]] bool empty() const noexcept { return events.empty() && automation.empty(); }
};

} // namespace keel::render
