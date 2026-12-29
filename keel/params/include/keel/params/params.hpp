#pragma once

// Umbrella header for the Parameter/Automation System
// (docs/architecture/07-interfaces-param-state.md, Part A; modules/param/README.md).
//
// Include this to get the whole module; include the individual headers when a translation unit
// only needs part of it (a host adapter that maps ids to the host's own parameter space needs
// id.h and layout.h, not the runtime set).
//
//   id.h             stable identity: the id text plus its frozen compile-time FNV-1a hash
//   mapping.h        the pure normalized <-> plain conversion, one per parameter
//   descriptor.h     the immutable description of one parameter, plus format/parse
//   layout.h         the immutable ordered collection of descriptors, with id lookup

#include <keel/params/spec.hpp>
#include <keel/params/id.hpp>
#include <keel/params/table.hpp>
#include <keel/params/mapping.hpp>

namespace keel::params {

/// Module identity, for smoke tests and diagnostics.
[[nodiscard]] const char* moduleName() noexcept;

}  // namespace keel::params
