#pragma once

// What the DSP-unit, graph-node and processor conformance templates share (docs/REALTIME_SAFETY.md RS-9, RS-12,
// RS-12b): the block plans, a deterministic signal and bitwise comparison. Since 2026-10-06 it is part of the
// measurement kit in keel/testing (the DSP roadmap's E1), unchanged and pinned bit for bit; the templates and every
// product's conformance test keep reading it here, under the names they always used, with what this header always
// brought in.

#include <keel/base/types.hpp>
#include <keel/dsp/rng.hpp>
#include <keel/testing/block_plans.hpp>

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace keel::conformance {

using keel::testing::BlockPlan;
using keel::testing::conformanceNoise;
using keel::testing::conformanceSignal;
using keel::testing::describeSizes;
using keel::testing::firstDifferentBits;
using keel::testing::largestPrimeAtMost;
using keel::testing::sameBits;
using keel::testing::seededBelow;
using keel::testing::standardBlockPlans;

} // namespace keel::conformance
