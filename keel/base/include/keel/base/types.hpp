#pragma once

#include <cstdint>

// Frame and channel arithmetic types shared by every module above `base` (docs/adr/0018).
//
// Block-local frame counts and offsets are unsigned: they index spans and views, never go
// negative, and the sign-conversion diagnostics stay quiet at every boundary. Absolute sample
// positions are signed 64-bit so that hosts may start before zero and floor arithmetic on the
// control grid stays exact (docs/REALTIME_SAFETY.md RS-12b). `dsp` keeps a signed 32-bit frame
// type of its own for the arithmetic inside its units; the conversion happens where a unit meets
// a block.

namespace keel::base {

/// Block-local frame counts and offsets.
using Frames = std::uint32_t;

/// Absolute frame position counted from the start of processing. Never wraps in practice.
using SamplePosition = std::int64_t;

/// Channel counts and indices.
using ChannelCount = std::uint32_t;

} // namespace keel::base
