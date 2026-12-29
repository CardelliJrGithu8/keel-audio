#pragma once

#include <keel/base/log.hpp>
#include <keel/base/roles.hpp>
#include <keel/rt/spsc_queue.hpp>

#include <atomic>
#include <cstdint>

// Deferred logging channel for realtime threads (RS-2: no formatting on the realtime side).
// The realtime thread enqueues fixed records pointing at static message text; Control drains and
// formats them into the base log. Overflow drops records and counts them.

namespace keel::rt {

class RtLog {
public:
    struct Record {
        base::LogLevel level;
        uint32_t line;
        const char* file;    ///< static storage or nullptr
        const char* message; ///< static storage
        int64_t a;
        int64_t b;
        double f;
    };

    RtLog() noexcept = default;
    RtLog(const base::NonRealtime& nrt, uint32_t capacity) noexcept : queue_(nrt, capacity) {}

    /// Realtime: enqueues a record. `message` and `file` must point at static storage.
    void log(base::LogLevel level, const char* message, int64_t a = 0, int64_t b = 0, double f = 0.0,
             const char* file = nullptr, uint32_t line = 0) noexcept KEEL_RT {
        if (!queue_.emplace(Record{level, line, file, message, a, b, f})) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
        }
    }

    /// Control: formats and forwards pending records to the base log; returns the count.
    uint32_t drain(const base::NonRealtime& nrt) noexcept;

    [[nodiscard]] uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }
    [[nodiscard]] uint32_t pending() const noexcept { return queue_.size(); }
    [[nodiscard]] bool valid() const noexcept { return queue_.valid(); }

private:
    SpscQueue<Record> queue_;
    std::atomic<uint64_t> dropped_{0};
};

} // namespace keel::rt
