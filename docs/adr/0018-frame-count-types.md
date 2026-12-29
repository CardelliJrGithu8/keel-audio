# ADR-0018: Frame count types

Status: Accepted (2026-09-04)

## Context

Substrate used a signed 32-bit `Frames` for block-local counts and a signed 64-bit `SampleIndex` for absolute positions, arguing that signed arithmetic keeps floor operations exact for negative positions. Keel's `audio` views and `params` lanes index spans with unsigned 32-bit counts. The ported `dsp` units kept Substrate's signed type. With `events` and `processor` about to define the block contract every product sees, the framework needs one answer.

## Options

- **A. Signed everywhere** (Substrate's choice): `int32_t` counts, `int64_t` positions. Every span index and view construction converts, and `-Wsign-conversion` (an error in Keel's builds) makes every boundary a cast.
- **B. Unsigned block-local counts, signed absolute positions**: `base::Frames = uint32_t`, `base::SamplePosition = int64_t`. Counts never go negative by construction; positions keep the signed floor arithmetic where it is needed (the control grid, tick iteration, host transports that start before zero). `dsp` keeps its signed 32-bit type internally and converts where a unit meets a block.
- **C. Strong types** (`struct Frames { uint32_t value; }` with operators): safest against mixing frames with samples or bytes, at the cost of arithmetic ceremony in every kernel and product.

## Decision

Option B. `base/types.hpp` defines `Frames`, `SamplePosition` and `ChannelCount`; `params`, `events`, `processor`, `render` and `audio` use them. `dsp::Frames` stays signed and private to `dsp`; the seam is documented there and in `processor`. Option C is not taken because the cost lands in exactly the code that must stay readable and fast, and the mixing it prevents has not been a defect class in either code base.

## Consequences

- `params::Frames` becomes an alias of `base::Frames` (same underlying type, no ABI change).
- The tick iterator ported from Substrate takes `SamplePosition` and yields unsigned lengths; its floor arithmetic on negative positions is unchanged.
- Products written against `processor::Block` never see a signed frame count.

## Revisit when

A defect is traced to frames mixed with another unit, which would reopen Option C.
