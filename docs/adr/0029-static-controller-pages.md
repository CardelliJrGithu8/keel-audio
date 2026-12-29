# ADR-0029 — Declare permanent controller pages in the product Spec

Status: accepted (M54-B implementation, 2026-09-11; real-host acceptance remains open).
Amends: ADR-0010 (format adapters), ADR-0024/0025 (SDK and renderer).

## Context

Parameter groups describe an entire parameter table. Hardware controllers also need a compact,
product-chosen set of controls in a deliberate slot order. CLAP provides that facility through
remote-control pages, but products should not need CLAP types or host callbacks to describe them.

The reference is the pinned [CLAP 1.2.10 public specification](https://github.com/free-audio/clap/blob/1.2.10/include/clap/ext/remote-controls.h).
The implementation uses the vendored header and has compile-time checks for slot count, invalid ID
and label capacity. No dependency or vendored source changes are needed.

## Decision

Append optional `Spec::controllerPages`: a span of static `ControllerPage` declarations with explicit
32-bit page IDs, name, section and eight parameter-ID slots. Empty IDs denote holes. Pages must have
at least one mapped parameter. Reject invalid identities and labels through `processor::isValid`;
the CLAP factory checks that before creating the instance. Text remains subject to the same UTF-8
precondition as other product labels. ID lookup checks text and hash together. Framework bypass
references are valid only when that parameter exists in the augmented instance table.

Publish the stable `clap.remote-controls/2` interface only for products with pages. Enumeration
indices are ordering, never identity. Read declarations on the main thread, copy into host-owned
output, and retain no caller pointers. Device pages remain fixed across activation and preset loads;
therefore no host remote-controls lookup, change notification or suggested-page policy is needed.
Dynamic/preset-specific pages would need a separate lifetime, publication and notification design.

PolySynth and generated effect/instrument scaffolds use this declaration. Export the same metadata
through renderer JSON for tooling and SDK verification. Other adapters may consume it later; this
change does not introduce VST3 controller mapping, new parameter IDs, DSP changes or state revisions.
Rebuild SDK consumers because adding a Spec member changes its C++ binary layout.

## Verification and remaining acceptance

Processor rejection tests and the CLAP extension-presence test were run and failed before the
implementation. Coverage includes sparse slots, explicit IDs, custom bypass resolution, malformed
declarations, main-thread checks, preset/lifecycle stability, host-extension fallback and no dynamic
notifications. The Windows subprocess probe loads real bundles through their exported C ABI and
checks pages against renderer metadata; SDK smoke runs it for both generated products/configurations.

The review of 2026-09-14 re-ran the four Windows build/test legs, AddressSanitizer and the SDK leg,
with the external validators installed; STATE.md records the counts.
Supporting DAW and
external-validator evidence must be recorded separately before claiming host acceptance. No Mac
execution is claimed.
