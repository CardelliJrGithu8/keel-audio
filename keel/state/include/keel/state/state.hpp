#pragma once

// Umbrella header for the Preset/State System (docs/architecture/02-modules.md and
// docs/architecture/07-interfaces-param-state.md, part C).
//
// The module owns a typed, ordered tree of values plus versioned serialization: Tree/Value/
// Blob, the Serializable interface and its Schema, the Migrations registry, two lossless
// codecs (readable JSON for presets on disk, compact binary for host session chunks), the
// Preset envelope with its metadata and AssetRefs, and a diagnostics list for the
// unknown-key/missing-key reports that a load must never treat as fatal.
//
// THREAD ROLE FOR THE WHOLE MODULE: message thread only. Everything here allocates, and the
// codecs read and write streams. Nothing in `state` may be called from process(), reset() or
// a worker job, and nothing in it touches audio-thread state (document 04; document 02,
// "state does not do"). A product captures state on the message thread and publishes the
// result to the audio thread through the core real-time primitives.
//
// The module uses no exceptions and no RTTI. The JSON library it is built on does throw;
// every exception is contained inside the codec's translation unit and converted to a
// keel::base::Result, so nothing here propagates one.
//
// Include this header for convenience, or the individual ones for a smaller compile.

#include <keel/state/binary_codec.hpp>
#include <keel/state/blob.hpp>
#include <keel/state/diagnostics.hpp>
#include <keel/state/json_codec.hpp>
#include <keel/state/migrations.hpp>
#include <keel/state/preset.hpp>
#include <keel/state/serializable.hpp>
#include <keel/state/tree.hpp>

namespace keel::state {

/// Module identity, mostly for smoke tests and diagnostics.
[[nodiscard]] const char* moduleName() noexcept;

}  // namespace keel::state
