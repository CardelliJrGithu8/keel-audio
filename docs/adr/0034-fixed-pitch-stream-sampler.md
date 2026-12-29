# ADR-0034 — Opt in to fixed-pitch streamed sampler voices

Status: accepted (M56-B2 sampler/SRC integration, 2026-09-12). Experimental since the review of 2026-09-14.

## Context and options

The native-rate sampler (ADR-0032) and measured rational converter (ADR-0033) need an integration
that distinguishes audible position, filter lookahead and output-time note/envelope clocks.
Offline resampling alone would not supply live voices; reading a whole FIR window for every
output multiplies cache work. Stream bounded chunks through one converter per voice/channel.

## Decision

Append rational pitch terms to Region and opt-in `Config::enableRateConversion`, default false.
Prepare the combined file/output/pitch ratio on Control; deduplicate immutable non-unity plans.
Keep the original strict-rate default and bit-exact unity-source-step path. Check total table,
state and scratch budgets. Reprepare/file replacement still requires stopping reader and worker.

Each voice/channel has a fixed converter; each voice has a fixed missing-source prefix ring.
All voices reuse one 256-frame planar input buffer. Converter `restart` borrows an already-owned
immutable plan and resets history/phase without allocation. It does not implement continuous
pitch transitions. Plan and cache ownership introduce no new thread primitive.

Read only the source required for output and FIR lookahead, ending feeds at page/region boundaries.
Each feed is a complete hit or miss. Honor converter consumed/produced counts identically across
channels; report internal no-progress errors instead of retrying without a bound. One-shots flush
zero padding and stop after ceil(remainingSource / sourceIncrement) output frames. Loops wrap the
feed cursor without resetting history or phase, including one-frame loops and release tails.

Events/envelopes use output frames. The first filtered sample belongs at the note event; cached
future data supplies its lookahead. No extra scheduling delay is inserted. A cold cache supplies
zeros and advances time. Seek resets history/phase at its absolute frame, preserves envelope and
identity, and starts with zero left padding. Voice observers report the audible cursor/fraction.

Report missing source reads separately from output frames whose FIR support intersects missing
history. The latter is conservative, including zero-weight endpoints and muted envelopes; partly
starved filtered output may remain audible. Loading pages later does not repair missing history.
A fixed prefix ring provides O(1) queries; preparation checks its capacity against filter/feed size.

## Consequences and evidence

Appended public fields change aggregate layouts; external consumers must rebuild. No parameter,
plugin identity or state schema changes. Region pitch remains fixed: no bend/tuning expression,
automatic key-range map, velocity layer, asset retirement or parallel voice reader is added.
Hard boundaries and discontinuous loops may ring/click. Pitched streams retain the converter's
2^48 source-frame limit; a restart begins a fresh interval. The scalar path has a measured CPU
cost but no disk deadline guarantee.

Tests cover resident-SRC equivalence, tiny blocks/loops/one-shots, extreme ratios, output-time
envelopes, fractional cursors, seek/retrigger/steal/move, budgets/deduplication, missing-history
recovery and a preloaded processor callback. A deliberately unreset seek fails 32 checks. An
installed C/E/G renderer checks prepared pitch ratios, stereo signals and exact block replays.
Warm-cache mono one/eight-voice benchmarks record cost separately from disk servicing.

## Revisit when

Add continuous pitch only with measured transition bandwidth, phase and history rules. Add
crossfades with explicit extra memory/CPU budgets. Asset cancellation, retirement, persistence
and real-host instrument acceptance remain separate work.
