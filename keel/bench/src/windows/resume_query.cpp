#include <keel/bench/resume.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winevt.h>

#include <string>
#include <vector>

namespace keel::bench {
namespace {

/// Closes an event-log handle when it goes out of scope.
class EventHandle {
public:
    explicit EventHandle(EVT_HANDLE handle) noexcept : handle_(handle) {}
    EventHandle(const EventHandle&) = delete;
    EventHandle& operator=(const EventHandle&) = delete;
    ~EventHandle() {
        if (handle_ != nullptr) {
            EvtClose(handle_);
        }
    }
    [[nodiscard]] EVT_HANDLE get() const noexcept { return handle_; }

private:
    EVT_HANDLE handle_;
};

/// Seconds since 1970-01-01 UTC, from the system clock.
double nowUtcSeconds() noexcept {
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const ULONGLONG ticks = (static_cast<ULONGLONG>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
    constexpr ULONGLONG kTicksFrom1601To1970 = 116444736000000000ULL; // 100 ns ticks
    return static_cast<double>(ticks - kTicksFrom1601To1970) / 1.0e7;
}

} // namespace

Resume lastResume() {
    // Newest first, so the first event read is the last resume.
    const EventHandle query(EvtQuery(nullptr, L"System",
                                     L"*[System[Provider[@Name='Microsoft-Windows-Power-Troubleshooter'] and (EventID=1)]]",
                                     EvtQueryChannelPath | EvtQueryReverseDirection));
    if (query.get() == nullptr) {
        return {};
    }
    EVT_HANDLE raw = nullptr;
    DWORD returned = 0;
    if (!EvtNext(query.get(), 1, &raw, 2000, 0, &returned) || returned == 0) {
        return {}; // none in the log: the machine has not slept since the log began
    }
    const EventHandle event(raw);
    DWORD used = 0;
    DWORD properties = 0;
    EvtRender(nullptr, event.get(), EvtRenderEventXml, 0, nullptr, &used, &properties); // asks the size
    if (used == 0) {
        return {};
    }
    std::vector<wchar_t> wide(used / sizeof(wchar_t) + 1, L'\0');
    if (!EvtRender(nullptr, event.get(), EvtRenderEventXml, static_cast<DWORD>(wide.size() * sizeof(wchar_t)), wide.data(),
                   &used, &properties)) {
        return {};
    }
    // The times are ASCII; anything else in the record becomes '?' and is never read.
    std::string xml;
    xml.reserve(wide.size());
    for (const wchar_t c : wide) {
        if (c == L'\0') {
            break;
        }
        xml.push_back(c < 0x80 ? static_cast<char>(c) : '?');
    }
    return resumeFromEventXml(xml, nowUtcSeconds());
}

} // namespace keel::bench
