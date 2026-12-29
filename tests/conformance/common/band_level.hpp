#pragma once

// The band-limited level the conformance templates' liveness checks use (RS-9, docs/TESTING.md). Since 2026-10-06
// it is part of the measurement kit in keel/testing (the DSP roadmap's E1), unchanged; the templates and every
// product's conformance test keep reading it here, under the names they always used.

#include <keel/testing/band_level.hpp>

namespace keel::conformance {

using keel::testing::bandLevelDb;
using keel::testing::bandWindowFrames;
using keel::testing::kSilentDb;

} // namespace keel::conformance
