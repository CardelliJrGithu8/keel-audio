# ADR-0009: Opt-in multicore execution with host thread-pool cooperation

Status: Accepted (2026-09-03)

## Context

R-PERF-05 asks for multicore processing that is never mandatory. Hosts already parallelise across plugins; intra-plugin workers compete with host threads and, on macOS, must join the host's audio workgroup to be scheduled correctly. Output must not depend on thread count (RS-12).

## Options

- **A. Always parallel.** Oversubscription in real sessions; non-deterministic reductions unless carefully ordered; small graphs lose.
- **B. Opt-in `Executor` policies: Serial (default), OwnPool (K realtime workers), HostPool (host-provided threads, e.g. CLAP thread-pool); the serial plan is always valid; adaptive fallback to serial for the next block after attributed deadline misses; deterministic fixed-order reductions.**
- **C. Never.** Leaves heavy instruments and granular engines without a path to scale.

## Decision

Option B. Tasks come from the plan's partition with atomic dependency counters and a ready ring; the audio thread participates and runs unclaimed ready tasks itself; workers spin bounded then park; wakes go through `rt::wakeWorker`, one per worker per block, and that function is the single sanitizer-disabled scope in the framework. Worker sources are abstracted by `rt::WorkerSource` (own pool or host pool).

Activation rule: OwnPool is used only if every worker obtained realtime scheduling (MMCSS on Windows, time-constraint policy plus a workgroup on macOS, `SCHED_FIFO` on Linux); otherwise the executor is Serial and reports through telemetry. On macOS a workgroup is available from AU (render-context observer) and from CoreAudio devices in standalone; CLAP and VST3 expose none, so OwnPool is off by default there and HostPool is preferred where the host offers one. Workgroup changes arrive on the render thread; workers rejoin at park time.

Completion rule: the audio thread never blocks in the kernel. It spins for the remaining block budget on tasks claimed by workers; if a worker is still running when the budget is spent, the block is emitted with that task's subtree silent, the miss is counted, and the task's outputs and generation stay untouched until the worker signals completion. Task-boundary buffers are task-owned and workers use per-worker scratch, so an abandoned task cannot corrupt the next block. HostPool on CLAP maps each level of the dependency DAG to one host execution request, because that request is flat and blocks until all tasks finish.

Accumulation is chunk-owned and reduced in chunk order, so results are identical for any worker count (RS-12).

## Consequences

- Effects default to serial; instruments and engines enable pools per product after benchmarking.
- Determinism costs some reduction efficiency; measured in M10.
- Host-pool cooperation differs per format; the `Executor` abstraction hides the worker source.

## Revisit when

Hosts standardise workgroup or thread-pool APIs across formats, or benchmarks show adaptive fallback is triggered too often to be useful.

## Implementation notes (M10, 2026-09-05)

Implemented as `rt::TaskSet` / `rt::Executor` / `rt::WorkerPool` / `rt::wakeWorkers`, the graph compiler's task partition and chunk-owned rendering in the poly synth (docs/MULTICORE.md). Two refinements of the decision above:

- Tasks run level by level (every task of a level depends only on earlier levels; one atomic claim counter and one completion counter per level) instead of through a ready ring with dependency counters. The CLAP host pool is flat (one `request_exec` per level), the barrier costs one atomic per participant, and audio graphs are wide at one or two levels. The ring remains the option if a benchmark ever shows the barrier as the cost.
- An abandoned block is emitted silent as a whole rather than with the stalled task's subtree alone silent, and the plan is neither adopted nor run again while the stalled job holds tasks. The per-subtree rule needs task-owned outputs the consumers can be steered away from; it is recorded as future work.

The activation rule, the completion rule (spin for the remaining budget, never a kernel wait on the audio thread, one wake per block through the single allowed call) and chunk-owned reductions are as decided.

- 2026-09-05 (M13): every barrier wait is bounded. Workers wait at most 500 ms at a level barrier and the audio thread applies its budget on the serial path too; a starved claimer costs skipped blocks, never a hang (found by the rt stress test's watchdog under a game load).
- 2026-10-01: the workers' bound is a pool setting, `WorkerPool::Config::barrierNanos` (500 ms by default, at most an hour, still a bound), so that the determinism tests can put both deadlines out of a scheduler's reach: the convolver's failed on both Guarded legs of one gate under load, and reproductions abandoned blocks through each of the two deadlines (docs/TESTING.md, executor suites under load).
- 2026-09-07 (M27, from the external review in docs/CODEX_REVIEW.md): abandonment is job-wide (`TaskSet::run` returns false to every participant once any participant gave the job up, so a worker's barrier timeout is never reported as a completed block); a serial block starts a job of its own (`TaskSet::beginSerial`), so an abandoned job's cancellation does not outlive its block; and a dispatched worker holds the set until it has left (`TaskSet::hold`/`release`, the pool dispatching one set at a time, `Handoff::reclaim` asking a retired plan whether it is releasable). The review's probe had shown a heap use-after-free when a worker was parked between taking a plan's task set and entering it while the plan was retired and reclaimed; the generation scheme had covered the audio thread only.
