#pragma once

#include <cstdint>

// Why state is being saved or loaded (docs/ARCHITECTURE.md §4 `processor`, ADR-0010). Formats that
// distinguish contexts (CLAP state contexts, VST3 stream attributes) pass them through; the others
// use Project. Products may, for instance, keep window geometry out of presets or drop cached
// analysis when duplicating. The values are written into saved state, so a new one goes last.

namespace keel::processor {

enum class StateContext : std::uint8_t {
    Preset,    ///< a user preset: portable, no session-specific data
    Duplicate, ///< copying the instance inside the same session
    Project,   ///< the host's session file
    /// An undo snapshot (processor::History, docs/UNDO.md): the state before and after a bracketed
    /// change, kept in memory, short-lived and taken often - two whole copies for every preset a
    /// person steps through. Write what the person can undo, which for most products is everything
    /// they write for a project, and leave out what they cannot and what is expensive to copy:
    /// recorded audio, a learned memory. A load in this context must keep whatever the tree leaves
    /// out, because it restores an edit, not a session; data derived from what the tree does restore
    /// (a cache, a table built from a shape) is rebuilt as in any other load, never kept. The
    /// instance saves every parameter in it, as for a project, and leaves the editor's size out in
    /// both directions; History takes a step back through Instance::loadStep, which puts back only
    /// the parameters the step changed. No format adapter passes it and nothing writes it to disk.
    /// Asked for by A Moment In Time, 2026-09-23: a 10-second
    /// take held while stepping through 100 presets would have put 770 MB into the undo stack, and
    /// undoing a preset load would have put back an older take over one recorded since.
    Undo,
};

[[nodiscard]] constexpr const char* toString(StateContext context) noexcept {
    switch (context) {
    case StateContext::Preset:
        return "preset";
    case StateContext::Duplicate:
        return "duplicate";
    case StateContext::Project:
        return "project";
    case StateContext::Undo:
        return "undo";
    }
    return "unknown";
}

} // namespace keel::processor
