#include <keel/base/log.hpp>

#include <atomic>
#include <cstdio>

namespace keel::base {

namespace {

void defaultSink(LogLevel level, std::string_view message, void* /*context*/) noexcept {
    std::fprintf(stderr, "[keel %s] %.*s\n", logLevelName(level), static_cast<int>(message.size()),
                 message.data());
    std::fflush(stderr);
}

struct SinkState {
    LogSink sink;
    void* context;
};

std::atomic<LogSink> gSink{&defaultSink};
std::atomic<void*> gContext{nullptr};
std::atomic<LogLevel> gLevel{LogLevel::Info};

} // namespace

void setLogSink(LogSink sink, void* context) noexcept {
    gContext.store(context, std::memory_order_release);
    gSink.store(sink != nullptr ? sink : &defaultSink, std::memory_order_release);
}

void setLogLevel(LogLevel minimum) noexcept { gLevel.store(minimum, std::memory_order_release); }

LogLevel logLevel() noexcept { return gLevel.load(std::memory_order_acquire); }

const char* logLevelName(LogLevel level) noexcept {
    switch (level) {
    case LogLevel::Trace:
        return "trace";
    case LogLevel::Debug:
        return "debug";
    case LogLevel::Info:
        return "info";
    case LogLevel::Warning:
        return "warning";
    case LogLevel::Error:
        return "error";
    }
    return "unknown";
}

void log(const NonRealtime& /*nrt*/, LogLevel level, std::string_view message) noexcept {
    if (level < logLevel()) {
        return;
    }
    gSink.load(std::memory_order_acquire)(level, message, gContext.load(std::memory_order_acquire));
}

} // namespace keel::base
