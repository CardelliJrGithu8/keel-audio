#pragma once

#include <keel/base/roles.hpp>

#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <utility>

// Non-realtime logging. Realtime threads use the deferred rt log channel instead.

namespace keel::base {

enum class LogLevel : uint8_t {
    Trace,
    Debug,
    Info,
    Warning,
    Error,
};

using LogSink = void (*)(LogLevel level, std::string_view message, void* context) noexcept;

/// Installs a sink; nullptr restores the default (stderr). Threads: Control.
void setLogSink(LogSink sink, void* context) noexcept;

/// Messages below the minimum level are dropped before formatting.
void setLogLevel(LogLevel minimum) noexcept;
LogLevel logLevel() noexcept;

const char* logLevelName(LogLevel level) noexcept;

void log(const NonRealtime& nrt, LogLevel level, std::string_view message) noexcept;

template <class... Args>
void logf(const NonRealtime& nrt, LogLevel level, std::format_string<Args...> format, Args&&... args) {
    if (level < logLevel()) {
        return;
    }
    const std::string message = std::format(format, std::forward<Args>(args)...);
    log(nrt, level, message);
}

} // namespace keel::base
