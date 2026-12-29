# ADR-0027 — Preserve rejected state and record automated host evidence

Status: accepted (M51-A1, 2026-09-11).
Amends: ADR-0015 (errors), ADR-0021 (tooling), ADR-0024 (installed SDK).
Amended 2026-09-24: the incoming parameter values stay visible on the Control thread while
`Model::load` runs, to any code that reads the Instance's `values()` there. A model has no handle to
its Instance of its own: it reads them only if its product handed it one after `Instance::create`
(through `modelAs`), as instance_test's model does. A Moment In Time pointed out that the first
wording promised more than that (2026-09-24). The audio thread receives the new values only when
`Model::load` returns successfully; a refusal leaves the
parameters as they were. `Instance::loadState` keeps the parameter batch open across `Model::load`
and cancels it on a refusal (`ValueStore::cancelBatch`), which puts back the value the audio side
holds, host automation that reached it during the load included, and touches no parameter the load
did not write. The cost, on success: host automation that reaches the audio thread while
`Model::load` runs, on a parameter the load wrote, is overwritten when the batch closes. What the
model itself changed before refusing is still the product's, as the Decision says; so is an edit
its `Model::load` sent to the host through `values().set()` before refusing: the cancel puts the
value back in the plug-in but withdraws nothing already queued to the host, and a refusal asks for
no rescan.

## Context

M51 needs reproducible lifecycle and compatibility evidence. `keel validate` already drives the
model simulator and external format validators, but console output alone does not identify the
binary tested or distinguish an unavailable validator from completed host coverage.

A new regression reproduced a state-load failure: parameters were applied before model-schema
migration. A rejected future version or missing migration therefore changed the current values.
The prior `Instance::load` comment allowed this partial update, but it is unsuitable for those
preflight failures when reopening a saved project.

## Decision

Validate the envelope and migrate a copy of the model tree before applying any parameter batch.
Rejection at this stage preserves model state, parameter values, dirty edits and host-rescan count.
After preflight, preserve the existing ordering: parameters are available before `Model::load` runs.
Do not claim a generic transaction for arbitrary product code: a failure inside `Model::load` may
still leave partial changes. Solving that needs a separate staged-load contract and migration plan.

Extend `render::simulateAll` with rejected-state checks and a configurable number of simulated
reconfigure/reset/deactivate/reactivate cycles. Exercise 44.1/48/96 kHz, capacities 64/257/512 and
zero/one/full blocks, checking all output buses. Return the host to its requested configuration.
No DSP arithmetic, parameter IDs, model IDs or serialized-state version is changed.

Add `keel validate --report <new-directory> --cycles <n>` as an optional evidence collector over
the existing renderer and validator launchers. Keep a log for each executed step, SHA-256 hashes
of the renderer/bundles/selected validator, product identity, SDK version, caller-project revision,
OS/machine/configuration and exit/timeout results. Pin the discovered validator path for that run.
The version-1 schema is installed beside the Python CLI, using
[JSON Schema draft 2020-12](https://json-schema.org/draft/2020-12) (checked 2026-09-11).

`pass` means all requested automated validation steps executed successfully; `partial` means some
passed and some were skipped; `not-run` means none passed and none failed; any failed setup or
validation step makes the run `fail`. Partial coverage exits zero, while fail/not-run exit four.
A missing requested bundle or broken explicitly configured validator is a failure. An unavailable
optional validator is a skip. A validator's own exit code three is still a failure, not an inferred
missing-tool condition. Logs retain any internal exclusions made by the external validator.

Reports explicitly leave real-DAW, editor, device and released-product state compatibility
unverified. Caller-project revision is not substituted for an unknown SDK revision. Unknown tool
versions are null; executable hashes identify the actual bits. A Release renderer records that its
allocation guard was not compiled in. The collector does not publish reports or modify a host setup.

## Verification and limits

The failure was reproduced before fixing it. C++ regression coverage exercises JSON and binary
loads in all three state contexts, future schemas and missing migrations, stable old-format IDs,
and a hand-authored version-1 state fixture independent of the current serializer. This is a wire
contract fixture, not an artifact from a released product. Existing model/adapter suites continue
to exercise the state paths through the format boundaries.

Python checks cover verdict accounting, no-tests runs, missing artifacts, missing validators,
subprocess failures/timeouts (including a wrapper's child process), denied-cleanup reporting,
report-directory preservation and hashing of bundle resources. Windows tree cleanup uses `taskkill`
for the step's exact PID with `/T`; OS-denied cleanup is reported, not silently discarded.
The installed SDK smoke collects effect/instrument reports in Guarded and Release.

This slice does not complete M51-A or M51-B: archived released-product fixtures, richer adapter
scenarios, generic product-load transactions, editor lifecycle and real-DAW acceptance remain.
Windows validation results and the ledger are recorded in docs/hosts/README.md. Mac work requiring
iterative native testing remains deferred per the owner's instruction.
