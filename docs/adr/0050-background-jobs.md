# ADR-0050 — Background jobs: a shared, reference-counted pool of Worker threads with owner-scoped job groups

Status: accepted (2026-09-25), the owner's choice of option B, asked in the framework session when Spectral Scrambler
asked for background work (the sixth of its asks, `products/spectralscrambler/docs/KEEL_AUDIT.md` §2.6). Proposed on
2026-09-16 in answer to High Wired Nerves' request for a non-realtime job queue in `keel::base` (the product was called
MYCELIUM until 2026-09-16; `products/highwirednerves/docs/KEEL_INTEGRATION.md` §6, on branch `work/highwirednerves`),
and amended the same day after that session's review. Built in `keel::base` on 2026-09-25: see "Implemented" at the end.
Amends: docs/ARCHITECTURE.md §4 (the Worker role), docs/REALTIME_SAFETY.md (RS-1, RS-14).

## Context

Keel's thread-role table has a **Worker** role: non-realtime threads for "file loading, preset scanning, FFT plan
building, graph compilation, IR preparation". The framework never built a pool for it.

**What exists**
- `rt::WorkerPool` is the opposite kind of pool. Its workers are realtime threads (MMCSS Pro Audio) that run block
  work as `rt::TaskSet` levels with bounded waits.
- `base::Thread` is a joinable thread that runs a function pointer with a context.
- `base::Mutex` and `base::LockGuard` wrap a standard mutex.
- `base` has no condition variable, no owning callable type and no queue.
- No framework thread runs inside a plug-in bundle. The threads the runtime libraries (`keel/`, `formats/`,
  `devices/`, `app/`) start are `rt::WorkerPool`'s realtime workers, created only by the standalone host; the
  devices backends' per-stream `base::Thread` (WASAPI and null), used only by the standalone host; and
  `rt::testing::ControlledWorker`, which is test-only. `audiofile::WavePageCache` and `sampler::StreamSampler`
  launch no thread: they expose `service(nrt, maxPages)` for a non-realtime caller the product supplies
  (StreamSampler's offline render calls it inline), and today only Keel's tests, its sampler benchmark and an SDK
  fixture call it. Outside the runtime libraries, `tools/installer`'s Setup wizard has a `std::thread` of its own.
  (Corrected on 2026-09-24: this line used to name a hand-written `WavePageCache` worker, which never existed.)

**Who asks**
- High Wired Nerves generates and auditions patches off the UI and audio threads. It will use a product-local queue
  for MY1 to MY3 and wants Keel's at MY4.
- EARTHQUAKE's offline listener, AUDITOR, links `keel::base` only.
- Inside the framework, preset scanning, impulse-response preparation and sample decoding run today on whichever
  thread asks.

**Constraints a design must meet**
1. **Plug-in lifecycle.** A host loads and unloads a plug-in's DLL and may hold a hundred instances at once. Threads
   must not outlive the last instance, must not be joined from `DllMain` (the loader lock), and must not grow with the
   instance count without a bound.
2. **Realtime boundary.** A job never runs on, blocks, or allocates for a realtime thread. Its results reach the audio
   thread only through `rt` primitives (`Handoff`, `Mailbox`), never by a job writing into state the audio thread
   reads.
3. **Owners go away.** An editor closes, an instance is destroyed, a patch is replaced. Pending work must be
   cancellable, and destroying an owner must wait only for that owner's running job, with a bound.
4. **Determinism.** Offline rendering must not depend on job timing, so an offline path needs a way to wait for its
   jobs.
5. **The rules already in force.** No exceptions (a job is `noexcept`); no static locals or thread-local storage on
   realtime paths; every blocking API takes the `base::NonRealtime` token.

**Evidence on unloading (measured 2026-09-24)**

Constraint 1 names the loader lock. Probes measured what it and the C runtime do to a DLL's threads at unload; their
sources, build lines and output are in `docs/reviews/2026-09-24-unload/`. They ran only on Windows 11 (10.0.26200)
with MSVC 14.44 and UCRT 10.0.26100, with the static C runtime (`/MT`), which is how Keel builds bundles by default
(`cmake/keel_options.cmake:179`); an installed SDK's runtime or a preset's own `CMAKE_MSVC_RUNTIME_LIBRARY` can
make it the dynamic one (`:171-180`). The dynamic C runtime (`/MD`), macOS (`dlclose` with live threads) and Linux
are NOT VERIFIED.
- **Detach runs under the loader lock.** The thread that runs `DLL_PROCESS_DETACH`, and the one that runs the DLL's
  static destructors, owns the loader lock. A join of a `CreateThread` worker from either did not complete: a 3000 ms
  bounded wait timed out, with or without `DisableThreadLibraryCalls`.
- **A thread the C runtime starts pins its DLL.** `_beginthreadex` takes a reference on the module that contains the
  thread's procedure and releases it through `FreeLibraryAndExitThread` when the thread ends (UCRT
  `ucrt/startup/thread.cpp:132-139` and `:260-267`). That covers threads whose procedure is inside the plug-in:
  `base::Thread` (`keel/base/src/windows/thread_windows.cpp:175`) and `std::thread` (MSVC's `_Invoke`,
  `include/thread:56,79`). With such a thread running, `FreeLibrary` returned at once, `DLL_PROCESS_DETACH` did not
  run and the module stayed mapped: an unjoined pool leaks the module instead of crashing. The reference is only
  attempted, and a thread whose attempt failed ends with a plain `ExitThread` and pins nothing (read in the UCRT's
  source, not measured). A `CreateThread`
  thread takes no reference: the module unmapped under it and the process died with `0xC0000005`.
- **The last pinning thread runs the unload.** When such a thread exited after `FreeLibrary`, the DLL's static
  destructors ran on it, under the loader lock, and a join of the workers from there waited on itself and timed out.
- **Outside the loader lock a join works.** Stopping and joining before `FreeLibrary`, where a VST3 `ExitDll` or a
  CLAP `deinit` runs, succeeded every time with the lock not held. How long it took is not a property of the join:
  the probe's worker polls its stop flag with `Sleep(1)`, and runs on a loaded machine took from 0 to 78 ms, in
  timer ticks of about 16 ms. Both hooks are empty in Keel today
  (`formats/vst3/include/keel/formats/vst3/plugin.hpp:106`, `formats/clap/include/keel/formats/clap/plugin.hpp:120`),
  and CLAP lets a host call `init` again after `deinit` without unloading (`third_party/clap/include/clap/entry.h`,
  lines 69-71 and 104-107).

What follows for the pool, as constraints on the owner's decision rather than a decision:
- The process-wide pool object never stops or joins in its destructor. That destructor normally runs under the loader
  lock, on the thread that calls `FreeLibrary` or on the thread ending the process; if a worker outlived the last
  close (a leak, or a refused last close), it runs on that worker.
- Starting on the first group and joining at the last group's close, in an instance or editor destructor, is the only
  join point every host guarantees. `ExitDll` and CLAP `deinit` are outside the loader lock too, but not every host
  calls them, so they can carry a Guarded check that no group is open, or be a second place to join, never the only
  one. Since CLAP may call `init` again after `deinit`, the pool must start again cleanly after it has stopped.
- Rule 6 refuses `closeWith` on a pool thread. If the last group is destroyed there all the same (a job holding the
  last shared owner of its owner), the workers stay alive and pin the DLL, and this ADR does not yet say what the pool
  does then. One option, open for the owner: after a refused last close the workers stop themselves once idle, and the
  last to exit runs the detach and the static destructors itself, as measured above.
- The pin is a Windows fact, measured with one toolchain. It must not be used to relax rule 6's wait for every running
  job at the last close: on another platform, or for a thread the C runtime did not start, the module unmaps under the
  job.

Side evidence: MSVC's `std::stop_source` allocates when constructed (`include/stop_token:179`), and `request_stop`
takes a lock and notifies (`include/stop_token:85-113`), which is consistent with `JobContext::cancelled()` being an
atomic read.

## Options

- **A. A queue per owner.** `base::JobQueue` owns its threads (one by default), a locked FIFO and a stop flag. It is
  the simplest to reason about: the owner's destructor stops and joins its threads, which settles constraint 3 by
  construction. Its cost is a thread per owner — per plug-in instance, per editor — and nothing shares work, so a
  hundred instances scanning presets run a hundred scans side by side.
- **B (recommended). A shared pool with owner-scoped groups.** Worker threads, shared by everything in the process,
  start when the first group is opened and are joined when the last group closes. The count is bounded (a small
  fixed default, clamped to the hardware thread count). Each owner opens a `JobGroup`: it submits jobs, cancels its
  own pending jobs, waits (with a deadline) for its running job, and closes on destruction. The pool's lifetime is
  the lifetime of its groups, so an unloading DLL whose instances are gone has no threads left, and joining happens
  in the destructor of the last instance or editor, which a host calls outside `DllMain`.
- **C. No framework queue.** Document the pattern (a `base::Thread`, a locked queue, a stop flag) and let each
  product write its own. It costs the framework nothing today, but each product pays for the lifecycle, cancellation
  and shutdown work again, and the framework's own Worker-role tasks keep running on the calling thread.

## Proposed decision

B, in `keel::base` (Ring 0: it needs threads, a lock and a condition variable, and nothing above them). The shape
below is a proposal to argue with, not a finished API. It was amended on 2026-09-16 after High Wired Nerves' review
(`products/highwirednerves/docs/KEEL_INTEGRATION.md` §6 on `work/highwirednerves` - read with `git show`; cited by
path rather than by hash because that branch is rebased and a hash on it dies), which checked it against
that product's MY4 workload:
- one long-lived group per plug-in instance;
- compiles at Normal priority, under 5 ms each;
- per request, 8 to 24 generation candidates of under 2 ms each, 4 to 6 audition renders of under 40 ms each, and about
  56 short analysis renders.

```cpp
namespace keel::base {

enum class JobPriority : uint8_t { Background, Normal };  // queue order only (rules 4 and 9)

struct JobPoolOptions {
    uint32_t threads = 0;       // 0: the default, min(2, hardware threads)
    bool belowNormal = true;    // the OS thread priority (rule 9)
};

struct JobGroupOptions {
    uint32_t maxConcurrent = 1;                // clamped to the pool's thread count
    Milliseconds closeDeadline = Milliseconds{2000};
};

/// What a running job can ask. Both members are realtime-safe (atomic reads), so a job may
/// call them inside a realtime scope it opened for an offline render (rule 1).
class JobContext {
public:
    [[nodiscard]] bool cancelled() const noexcept KEEL_RT;  // a cancel of its group or batch after it was submitted
    [[nodiscard]] uint32_t slot() const noexcept KEEL_RT;   // 0..maxConcurrent-1, unique among the group's running jobs
};

/// A job: a move-only callable `void(JobContext&) noexcept` (rule 3).
class MoveOnlyJob;

/// Names a subset of one group's jobs, so part of the group's work can be cancelled (rule 5). A copyable
/// id: submit copies it, and destroying a JobBatch object neither dangles nor cancels anything.
class JobBatch;

/// The process's pool, one per binary (Keel's libraries are static). Configuring it is for tools
/// and standalone apps, and only while no group is open; a plug-in keeps the defaults.
class JobPool {
public:
    static Status configure(const NonRealtime& nrt, const JobPoolOptions& options);
};

/// One owner's jobs on the shared pool. Every member is non-realtime. The destructor calls
/// closeWith() with the group's closeDeadline.
class JobGroup {
public:
    static Result<JobGroup> open(const NonRealtime& nrt, const JobGroupOptions& options = {});
    [[nodiscard]] JobBatch batch(const NonRealtime& nrt);
    Status submit(const NonRealtime& nrt, MoveOnlyJob job, JobPriority priority = JobPriority::Normal,
                  JobBatch batch = {});  // a default JobBatch names no batch
    // cancel: the batch's pending jobs; cancelPending: all of them. Running jobs see cancelled().
    void cancel(const NonRealtime& nrt, const JobBatch& batch) noexcept;
    void cancelPending(const NonRealtime& nrt) noexcept;
    // True once no job of the group is pending or running.
    [[nodiscard]] bool waitIdle(const NonRealtime& nrt, Milliseconds deadline) noexcept;
    [[nodiscard]] Status closeWith(const NonRealtime& nrt, Milliseconds deadline) noexcept;
};

} // namespace keel::base
```

**Rules**
1. **Worker threads.** Jobs run on threads in the Worker role of docs/REALTIME_SAFETY.md. The role exists in the
   documents, not as a type. The threads never register as realtime, so a job may construct `base::NonRealtime` and
   call any non-realtime API. A job may open a realtime scope (`rt::RealtimeScope`) for an offline render, so that
   the RT guard applies the realtime rules to that render as it does in `render`. It must close the scope before it
   returns, and after every job the pool checks, in Guarded builds, that its thread is not registered as realtime.
   `submit` takes the token, so a job cannot submit from inside its scope.
2. **Pool lifetime.** Opening the first group starts the pool; closing the last group stops and joins it (rule 6).
   The count of live groups is the only process-wide state, and it lives inside the pool object, not in a
   function-local static. `JobPool::configure` succeeds only while no group is open.
3. **Jobs own what they touch.** A job is a move-only `void(JobContext&) noexcept` callable. Captures larger than the
   small buffer are heap-allocated, which is allowed: submitting is non-realtime by its signature. A job captures by
   value or by shared ownership, never a reference or pointer into its owner's state, because a job can outlive its
   group (rule 6).
4. **Order, fairness and concurrency.**
   - The pool starts every Normal job before any Background job.
   - Within a priority it takes groups in turn, so a group that submits a thousand jobs does not starve a group that
     submits one.
   - Within a group, jobs of the same priority start in submission order.
   - A group runs at most `maxConcurrent` jobs at once (default 1). `JobContext::slot()` numbers them, so a group can
     keep per-slot scratch, such as one offline engine per slot, without thread-local storage.
   - The jobs are independent. This is a queue, not a task graph.
   - Fairness acts only between job starts. Keep one job's work to tens of milliseconds, and split longer work into
     jobs: High Wired Nerves submits one job per audition render, never one two-second job.
   - A steady flow of Normal jobs starves Background jobs by design. Normal is for short interactive work.
5. **Cancellation.** `cancelPending` drops the group's jobs that have not started, and `cancel(batch)` drops only that
   batch's. A cancel reaches only jobs submitted before it, so an owner can cancel one request's work and at once
   submit the next request's jobs to the same group, and those do not start cancelled. Cancelling a batch whose jobs
   have all finished does nothing. A running job sees `cancelled()` for its group or its batch and is expected to
   return soon. It is never
   interrupted: checking `cancelled()` at intervals its author can bound is part of writing a job, and the
   framework's own jobs check at least every 10 ms of work.
6. **Closing.** `closeWith` cancels the group's jobs and waits up to its deadline for every running one.
   - **A group that is not the last.** On an overrun, `closeWith` reports `Timeout`. The pool keeps running the job,
     which owns what it touches (rule 3), and discards the group's slot when the job finishes.
   - **The last group.** Its close must not leave a thread running the binary's code once the last owner is gone,
     because the host may unload the DLL. It waits for every running job in the pool, including jobs that earlier
     closes left running, whatever the deadline. It then joins the threads, and reports `Timeout` when the wait
     outran the deadline.
   - Either way, prompt cancellation (rule 5) is what keeps a close short.
   - **Never from a pool thread.** `closeWith`, `waitIdle` and a group's destructor are refused on a pool worker
     thread. The last close would otherwise join the thread doing the join, and a job waiting for its own group
     never finishes. Guarded builds report the call; Release returns an error without joining.
7. **Results.** Getting a result to the audio thread is the owner's business, through the `rt` primitives. The queue
   knows nothing of instances, plans or the audio thread.
8. **Offline rendering.** Only a driver with its own non-realtime loop can wait for a job before rendering the block
   that uses the job's result: `render`, a lab tool, the standalone app's export. It calls `waitIdle`, so its render
   never depends on how fast a thread was. A plug-in cannot wait: a host's offline bounce runs the realtime process
   callback, which has no `NonRealtime` token. A plug-in's rendered output therefore never depends on when a job
   finishes. Whatever shapes the audio is prepared synchronously where it is loaded, as High Wired Nerves decided for
   host state and presets (its D-024).
9. **Thread priority.** The pool's threads run below normal priority by default (`THREAD_PRIORITY_BELOW_NORMAL` on
   Windows, the platform's equivalent elsewhere). They never run in background mode, which also lowers I/O and memory
   priority and would starve file loading. `JobPriority` orders the queue and nothing else. A tool or standalone app
   may choose the thread count and normal priority through `JobPool::configure`: a 10 000-patch lab run wants every
   core.
10. **Floating-point state.** Owners share threads, so a job that changes the floating-point control state (MXCSR
    on x86-64, FPCR on AArch64: denormal flags, rounding) would change the next job's numbers, and offline analysis
    would depend on which job ran first. Each pool thread saves the control state when it starts and restores it
    after every job, which costs nanoseconds. Guarded builds also report a job that left it changed. A
    `DenormalGuard` inside a job remains the job's business.

## Test plan

- **Ordering, priority and fairness:** two groups, one flooding; Normal jobs of either group start before Background
  jobs.
- **Concurrency:** `maxConcurrent = 2` runs two of a group's jobs at once and never three. Slots are unique among
  running jobs. `waitIdle` and `closeWith` cover every running job.
- **Cancellation:** `cancelPending` drops pending jobs, and a running job observes `cancelled()`. Cancelling a batch
  drops its pending jobs and flags its running job, and leaves the group's other jobs to run. A job submitted right
  after a cancel does not start cancelled. Cancelling a finished batch, or after the JobBatch object was destroyed,
  does nothing.
- **Calls from a pool thread:** `waitIdle` and `closeWith` from inside a job are refused and reported in Guarded
  builds, and nothing deadlocks.
- **Floating-point state:** a job that sets denormal flags and returns leaves the next job on that thread with the
  saved state, and Guarded builds report the change.
- **Closing a group that is not the last:** `closeWith` reports `Timeout` on a job that overruns, and the pool finishes
  that job without touching the closed group.
- **Closing the last group while a job overruns:** the close returns only after the job finishes, reports the overrun,
  and leaves no worker thread, observed through a test hook counting live workers.
- **Realtime scope in a job:** a job that opens and closes a scope runs normally. A job that returns inside a scope is
  reported in Guarded builds. `submit` inside a `rt::RealtimeScope` is refused by the RT guard.
- **Ownership:** owners destroyed while their jobs run, under AddressSanitizer, with jobs that own their captures.
- **Configuration and priority:** `JobPool::configure` succeeds before the first group and is refused while one is
  open. The worker threads report below-normal priority.
- **Stress:** eight groups submitting, cancelling and closing concurrently, many rounds, under AddressSanitizer
  (ThreadSanitizer needs a Linux or macOS machine).
- **Unload shape:** a scenario test opens groups from several simulated instances, one of them with an overrunning job,
  destroys them all, and finds no worker left through the live-worker hook, which is the main assertion. Optionally, a
  real-DLL variant loads a test DLL linking the pool, does the same, calls `FreeLibrary`, and requires
  `GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, path)` to fail: a surviving worker keeps the module
  mapped (Evidence on unloading), and without that flag the check itself would take a reference and pin it.

## Consequences

- **A place for the Worker role.** Preset scanning, impulse-response preparation, decoding and product analysis get a
  shared, bounded pool. A product that streams with `WavePageCache` or `StreamSampler` could call `service()` from
  a job instead of from a thread of its own.
- **One new process-wide object.** It is reference-counted by groups, and each owner holds its group explicitly.
- **Changes in `base`.** `base` gains a condition variable wrapper and a move-only callable type, both usable
  outside the queue.
- **A duty for job authors.** Jobs check `cancelled()` promptly and own their captures. A slow job slows only its own
  owner's close, except the last close in the process, which waits for it.
- **High Wired Nerves' migration.** Its product-local queue for MY1 to MY3 has the same shape: `submit`,
  `cancelPending`, `waitIdle`, `closeWith` and `JobContext::cancelled`. Moving to `JobGroup` at MY4 is mechanical.
  Its generation stays deterministic on the product's side: fixed counts per request, seeds derived per candidate
  index, and ties broken by index, never by completion order or worker count.

## Revisit when

- A product needs job dependencies (a job that starts when others finish), fan-in or parallel loops over data. Those
  are task-graph features; do not grow this queue into one. Progress reporting, delivery to the UI thread and
  pre-emptive cancellation were also asked about and left to products: High Wired Nerves reads progress from atomics
  on its editor's timer and delivers results through its own queue.
- Hosts are found to join threads from `DllMain`.

## Implemented (2026-09-25)

Built in `keel::base` as the proposed decision describes, except where listed below. The sketch was "a proposal to
argue with, not a finished API"; this is where the argument landed.

**What exists**
- `keel/base/job_group.hpp`: `JobPriority`, `JobGroupOptions`, `JobContext`, `MoveOnlyJob`, `JobBatch` and `JobGroup`
  (`open`, `batch`, `submit`, `cancel`, `cancelPending`, `waitIdle`, `closeWith`, the destructor, `isOpen`,
  `maxConcurrent`).
- `keel/base/job_pool.hpp`: `JobPoolOptions`, `JobPool::configure`, and `JobPool::snapshot`, whose `JobPoolSnapshot`
  counts open and draining groups, live threads, the thread count, pending and running jobs, starts, threads started,
  jobs run and close timeouts.
- `keel/base/owned_function.hpp`: `OwnedFunction<R(Args...)>` and `OwnedFunction<R(Args...) noexcept>`. `MoveOnlyJob`
  is `OwnedFunction<void(JobContext&) noexcept>`.
- `keel/base/condition_variable.hpp`: `ConditionVariable`, used with `base::Mutex`; its waits are checked by the RT
  guard as a blocking call, as `Mutex::lock` is checked as a lock.
- Smaller additions: `Milliseconds` (`clock.hpp`), `BaseError::Timeout` and `BaseError::WrongThread` (`result.hpp`),
  `ThreadPriority::BelowNormal` (`thread.hpp`).
- The implementation: `keel/base/src/job_pool.cpp` (the threads, their lifetime and the queue), `job_group.cpp` (the
  owner's side), `job_pool_internal.hpp` and `condition_variable.cpp`.

**Where it departs from the sketch, and why**
1. `MoveOnlyJob` is an alias of a general owning callable, because the Consequences promised one usable outside the
   queue. A callable of up to 48 bytes whose move cannot throw is stored inline; any other is moved to the heap by a
   nothrow `new`, and a failed allocation leaves the job empty, which `submit` refuses. Rule 3's `noexcept` is a
   constraint of the type: a lambda without `noexcept` does not convert to a job.
2. `base` had no duration type, so `Milliseconds` is a small struct. `ConditionVariable` takes absolute deadlines on
   `monotonicNanos()`, so a loop of waits never stretches the time it was given.
3. Two error codes: `Timeout` (rule 6) and `WrongThread` (the refusals below).
4. The test plan's "hook counting live workers" is the public `JobPool::snapshot`: a product may read it for
   diagnostics, and the tests hold the pool's lifetime to it.
5. `open` is refused on a pool thread as well as `waitIdle`, `closeWith` and the destructor. A group opened in a job
   could only be closed from a pool thread, which rule 6 refuses, and an open that waited for the last close's join
   would wait for the job that is asking.
6. The destructor on a pool thread, which "Evidence on unloading" left open for the owner, takes the option named
   there. It withdraws the group without waiting (the pending jobs are dropped and destroyed on that thread, the
   running ones flagged) and checked builds report it. When it was the last group, the threads leave once idle,
   unjoined, and the next open joins them before it starts new ones. If the binary unloads first, the last of them to
   exit runs the unload itself, as docs/reviews/2026-09-24-unload measured for a `_beginthreadex` thread; the
   destructor of the pool's process-wide holder then runs on that thread and touches no thread (item 13). NOT VERIFIED
   with this pool inside a real DLL. Rejected: leaving the threads idle until a later open and close, which would keep them running
   this binary's code, and a DLL mapped, for as long as the process lives.
7. An open made while the last close is joining the threads, or while retired threads are being joined, waits for the
   join, because a new group cannot share threads that are being joined. A host that creates an instance on one thread
   while it destroys the last one on another therefore waits, at most, for the jobs that close is waiting for.
8. Rule 4's order is work-conserving: among the jobs that can start, every Normal job starts before any Background
   job, so a group at its `maxConcurrent` never keeps a thread idle while another group has Background work. Groups
   take turns in one ring per priority: a group with new work joins at the back, the group whose job has just started
   goes to the back, and a group at its limit keeps its place, so it is first once one of its jobs finishes. A job
   waits for at most one start of each other group of its priority that is ahead of it.
9. Rule 10 compares MXCSR's bits 6 to 15 (0xFFC0) and restores the whole register. Bits 0 to 5 are sticky exception
   flags that ordinary arithmetic sets, so comparing them would report every job that rounded a result. FPCR is
   compared whole. The state is restored in every build and a change is reported in checked builds, like every
   report here: through the assert handler, where `KEEL_EXPECT` is active.
10. Rule 1's check runs in every build, as soon as the job returns and before its captures are destroyed. A thread left
    registered is unregistered, so neither the captures' destructors nor the next job run as realtime code, and
    checked builds report it.
11. `submit` on a realtime thread is refused before any lock is taken, with `WrongThread`, and reported through the RT
    guard as a blocking call (RS-13: degrade, never block). The other members rely on the token and on `Mutex`'s own
    guard check.
12. A job's captures are destroyed on its worker before the job counts as finished, so once `waitIdle` or `closeWith`
    has seen a job finish, nothing of it is left. The jobs a cancel or a close drops are destroyed on the thread that
    dropped them, outside the pool's lock, since their captures run their owners' code.
13. Rule 2's object is a constant-initialised namespace-scope object in `job_pool.cpp`, not a function-local static.
    It holds the mutex, the phase, the counts and a pointer to the runtime block (the condition variables, 64 worker
    slots, the rings), which the first open allocates and the binary keeps. The state is never destroyed: the
    destructor of the union that holds it, which runs at unload, frees the runtime block when no thread is alive and
    does nothing else. So it never stops, wakes or joins a thread, and never destroys a mutex a live thread may hold,
    as a live thread could when an executable returns from `main` while a group it leaked still has threads.
14. Threads: min(2, hardware threads) by default, a configured count clamped to 1..min(hardware threads, 64), named
    `keel-jobs-N`. `ThreadPriority::BelowNormal` is `THREAD_PRIORITY_BELOW_NORMAL` on Windows. On POSIX it returns
    `Unsupported` (not implemented, NOT VERIFIED), and the pool then runs at the priority its threads inherit.
15. `waitIdle` on a closed group returns true at once: the handle no longer sees a job its close left running, and
    only the process's last close waits for that job. `JobContext` has a public constructor, so a product's tests can
    call a job directly. The header says that a `JobGroup` must never live in a plug-in's static object: its
    destructor would run under the loader lock, where the last close's join cannot complete.

**The two products that asked**
- High Wired Nerves (MY4, `KEEL_INTEGRATION.md` §6): one group per instance with `maxConcurrent = 2` (MY-RT-11),
  whose two running jobs both `waitIdle` and `closeWith` wait for; compiles at Normal priority and generation
  candidates, audition renders and analysis at Background; a `JobBatch` per request, whose cancel reaches only that
  request's earlier jobs, so the next request's jobs, submitted at once, do not start cancelled; `slot()` to index one
  offline engine per slot; a realtime scope inside a job for an offline render; below-normal priority and never
  background mode; `JobPool::configure` for the lab's run. Its declared costs (compiles under 5 ms, candidates under
  2 ms, audition renders under 40 ms, the analysis renders shorter) are already the job sizes rule 4 asks for, so with
  the default two threads a Normal compile in another instance waits for at most one running job, as that session's
  review of the amendment said. NOT MEASURED in the product: MY4's gate is theirs to run.
- Spectral Scrambler (`KEEL_AUDIT.md` §2.6) asked for a wait primitive, so that a worker sleeps until work arrives
  rather than polling. The pool's threads do exactly that, on a `ConditionVariable` (a waiter that slept 125 ms tested
  its condition twice), and an owner that has to wait for its own work calls `waitIdle` with a deadline; a thread the
  product keeps of its own can sleep on the same `ConditionVariable`. Its render thread becomes a group with
  `maxConcurrent = 1`: each new request cancels the previous request's batch (dropped if still pending, flagged if
  running, and the render abandons itself on `cancelled()`) and submits the next. The 150 ms debounce stays with the
  editor's timer, which submits once 150 ms have passed since the last change, because a job that sleeps would hold one
  of the pool's two threads. Its three-thread pool for the eight mutation renders and the per-key renders becomes a
  group with `maxConcurrent = 3`, which a plug-in's default pool clamps to two. Results reach the editor as they do
  today, through what the editor's timer reads (rule 7).

**Evidence** (2026-09-25; the commit that built it has the numbers and the failing output of each injection)
- `keel_base_tests` passes on MSVC and clang-cl, each in Guarded and Release, with warnings as errors (and
  `-Wfunction-effects` on clang-cl), and under AddressSanitizer (`win-clangcl-asan`, through ctest). 26 tests are new:
  3 for `OwnedFunction`, 3 for `ConditionVariable`, 11 for the queue (`keel/base/tests/job_group_test.cpp`) and 9 for
  the pool's lifetime (`keel/base/tests/job_pool_test.cpp`). Between them they cover every item of the test plan
  above, the real-DLL variant excepted.
- Every new test was fault-injected: 32 edits to the code it guards, each rebuilt, seen to fail, and restored byte for
  byte. One did not fail the first time - a `waitIdle` that ignored running jobs - and showed that its test waited
  while its jobs were still queued, where nothing wakes a waiter when a job merely starts; the test was fixed and the
  injection then failed it. A running job that held no reference to its closed group was caught by AddressSanitizer as
  a heap-use-after-free.
- A real plug-in DLL unloaded with the pool in it, the test plan's optional variant: checked on 2026-09-25, after
  the landing. Spectral Scrambler's model opens a group when it is created, so its pool's threads start with the first
  instance. `keel-vst3-editor-probe` on its Release VST3 built at `908acb5d` loaded it, attached its editor, released,
  finalised and freed it, and reported the module "unmapped after FreeLibrary": the threads had been joined at the
  last close (the framework session's run). Spectral Scrambler's session ran the same probe with its group leaked on
  purpose, and it failed - "still mapped after FreeLibrary - a thread or a reference outlived the bundle" - so the
  probe sees a pool that outlives its plug-in. Before that, what covered it was
  `job_pool_unload_shape_leaves_no_worker_once_every_owner_is_gone` (five simulated instances, one with an
  overrunning job, and no live thread once the last one is destroyed), with the loader-lock and C-runtime behaviour
  that docs/reviews/2026-09-24-unload measured without the pool. Still NOT VERIFIED: POSIX, which has not been built;
  ARM64's FPCR; ThreadSanitizer and RealtimeSanitizer, which need a Linux or macOS machine.
- Measured in a product (Spectral Scrambler's session, 2026-09-25, Release, a 3:26 MP3, three runs): its mutation
  board fills in 0.38-0.41 s on the pool's two threads, against 0.28-0.34 s on the three private threads the pool
  replaced - what rule 9's default costs a product that had more threads of its own. And one suggested mapping did not
  survive: the render thread's debounce could not move to the editor's timer, because automation must render with no
  editor open. The render thread stayed, and woke every 20 ms to look for work. It need not have: `rt::wakeWorkers`
  and `rt::parkOn` (keel/rt/wake.hpp) let the audio thread wake a thread parked on an epoch it bumps, with one bounded
  call per block. The header and RS-5 had presented them for realtime workers only; both now say a thread that is not
  realtime may park on the audio thread that way (docs/REALTIME_SAFETY.md, RS-5), and
  `wake_a_plain_thread_parked_on_the_audio_thread_is_woken_by_it_and_misses_no_post` holds it. It fails when the
  wake is removed from `rt::wakeWorkers` (no round woken, no post taken) and when the audio thread's side allocates.
  Spectral Scrambler's render thread parks that way since `b2e1b7da`, woken by the audio thread at most once a block,
  by commands and by its jobs' results, and it looks on its own only while its debounce runs out. Its session's
  `spectralscrambler_plugin_worker_sleeps_until_it_is_handed_something` counts 0 looks in an idle second, and 33 with
  the 20 ms tick put back.
- Not built: the Guarded check at VST3's `ExitDll` and CLAP's `deinit` that no group is open, which "Evidence on
  unloading" suggested. It belongs to the format adapters.
