# ADR-0028 — Exercise the product walkthrough from the installed scaffold

Status: accepted (M63-A1, 2026-09-11).
Amends: ADR-0021 (tooling), ADR-0024/0025 (SDK and renderer), ADR-0027 (evidence).

## Context

An installed-SDK developer could build an effect or instrument but still needed to assemble input,
notes, automation, preset loading, state capture and packaging commands for an audible first run.
The SDK smoke used its own profiler scenarios, leaving the documented user path untested.

Running the new walkthrough exposed a real defect: `render::runScenario` decoded a preset file and
passed the outer envelope straight to `Instance::load`. It rejected `.keelpreset` while the app and
plug-in loaders accepted that same file through `Instance::loadBytes`.

## Decision

Extend the existing `keel new` templates with `scenarios/preview.json` and `preview.py`. The script
drives the selected CLI against a built product: exports parameter identity, generates noise for an
effect or supplies notes for an instrument, loads a factory preset, renders automation, saves state
and statistics, and collects automated validation evidence. It requires a new output directory.
Optional Release packaging requires both formats and the standalone app, and reads name/version
from the built model. It neither builds a product nor installs, signs or publishes artifacts.

Keep the runnable sample in the scaffold. The SDK leg (`scripts/sdk_smoke.py`, run locally before a change lands; its CI job has not yet
run on a hosted runner) compiles the generated models,
editors and tests, then runs that generated script for the effect and instrument in Guarded and
Release. There is no second generator or tutorial-only DSP implementation. Install the short
`GETTING_STARTED.md` guide with the SDK and explain the parameter/editor/state path in that guide.

Make the renderer use `Instance::loadBytes` for both binary and JSON input. This shares preset
envelope validation and migration with the other entry points. Keep `--save-state` as bare instance
state; do not introduce a second named-preset writer or change an ID, schema version or DSP path.

## Evidence and limits

The scaffold regression failed before the new files existed. The C++ preset regression and all
four initial SDK walkthroughs failed before the loader fix. The regression now verifies that JSON
and binary preset envelopes change output before the first processed sample, and rejects a future
preset version. Existing tests retain bare JSON/binary state compatibility.

The SDK walkthrough checks nonzero finite output, Guarded counters, final automation values by
stable ID, refusal to overwrite an existing preview, and Release archives containing both formats,
VST3 metadata and the app. It removes automation before reopening state in two fresh processes,
checks preserved values and compares the resulting WAV bytes. Dated results are in docs/SDK.md.

This is same-SDK state reopening, not a two-version upgrade test. M63-A still needs a scripted SDK
upgrade exercise and an independent developer's walkthrough. Validation reports remain `partial`
with explicit external-validator skips. Editor compilation does not establish interactive editor,
DAW or hardware acceptance. Mac work requiring iterative native testing remains deferred.
