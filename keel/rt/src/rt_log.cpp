#include <keel/rt/rt_log.hpp>

namespace keel::rt {

uint32_t RtLog::drain(const base::NonRealtime& nrt) noexcept {
    uint32_t count = 0;
    Record record{};
    while (queue_.pop(record)) {
        if (record.file != nullptr) {
            base::logf(nrt, record.level, "{} [a={}, b={}, f={}] ({}:{})", record.message, record.a, record.b,
                       record.f, record.file, record.line);
        } else {
            base::logf(nrt, record.level, "{} [a={}, b={}, f={}]", record.message, record.a, record.b, record.f);
        }
        ++count;
    }
    const uint64_t dropped = dropped_.exchange(0, std::memory_order_relaxed);
    if (dropped != 0) {
        base::logf(nrt, base::LogLevel::Warning, "{} realtime log records were dropped", dropped);
    }
    return count;
}

} // namespace keel::rt
