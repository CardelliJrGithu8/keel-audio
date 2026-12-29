#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>

#include <cstdint>

// The process's pool of Worker threads, which every JobGroup in the binary shares
// (docs/adr/0050-background-jobs.md; the jobs themselves are in job_group.hpp).
//
// Lifetime. The pool has no threads until a group opens. The first open starts them, the last
// close waits for every running job and joins them, and the next open starts them again, so a
// binary whose owners are all gone has no thread left running its code and a plug-in's DLL can be
// unloaded. The threads never register as realtime, run below normal priority by default, and are
// a fixed number however many groups are open. There is one pool per binary: Keel's libraries are
// static, so each plug-in bundle and each executable has its own.
//
// The only process-wide state is one constant-initialised object inside job_pool.cpp. Its
// destructor, which runs under the loader lock when a DLL unloads, never stops or joins a thread.
//
// Threads: configure() and snapshot() are non-realtime, from any thread.

namespace keel::base {

struct JobPoolOptions {
    /// Worker threads. 0: the default, min(2, hardware threads). Any other value is clamped to
    /// 1..min(hardware threads, JobPool::kMaxThreads).
    uint32_t threads = 0;
    /// Below-normal OS priority (the default, ADR-0050 rule 9); false leaves the threads at normal
    /// priority, for a tool or a standalone app that wants every core. Never the OS's background mode.
    bool belowNormal = true;
};

/// What the pool is doing, read under its lock. Counts can change as soon as it is read.
struct JobPoolSnapshot {
    uint32_t openGroups = 0;     ///< JobGroups open now
    uint32_t drainingGroups = 0; ///< closed groups whose running jobs have not finished (a close timed out)
    uint32_t liveThreads = 0;    ///< worker threads inside their loop; 0 once the last close joined them
    uint32_t threads = 0;        ///< the thread count of the current start, or of the next one when stopped
    uint32_t pendingJobs = 0;    ///< jobs submitted and not started
    uint32_t runningJobs = 0;    ///< jobs running now
    uint64_t starts = 0;         ///< times the pool has started its threads
    uint64_t threadsStarted = 0; ///< worker threads ever started
    uint64_t jobsRun = 0;        ///< jobs that have run and been destroyed
    uint64_t closeTimeouts = 0;  ///< closes that returned Timeout, the destructor's included
};

class JobPool {
public:
    static constexpr uint32_t kMaxThreads = 64;

    /// Sets the thread count and priority the pool starts with. For tools and standalone apps; a
    /// plug-in keeps the defaults. Succeeds only while no group is open (Busy otherwise), and takes
    /// effect at the next start.
    [[nodiscard]] static Status configure(const NonRealtime& nrt, const JobPoolOptions& options) noexcept;

    /// The pool's counters, for diagnostics and tests.
    [[nodiscard]] static JobPoolSnapshot snapshot(const NonRealtime& nrt) noexcept;
};

} // namespace keel::base
