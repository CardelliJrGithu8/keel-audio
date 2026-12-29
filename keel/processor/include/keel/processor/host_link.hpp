#pragma once

#include <keel/base/types.hpp>

#include <cstdint>

// Plugin-to-host requests (docs/ARCHITECTURE.md §4, §6, ADR-0010). Each adapter implements this
// with its format's mechanism; a product or the framework calls it and never talks to a host
// directly. Every request is a notification the host acts on later, so all of them are noexcept
// and may be called from either role unless noted. The default implementation ignores everything,
// which is what `render` and tests use.

namespace keel::processor {

enum ParameterRescan : std::uint32_t {
    RescanValues = 1u << 0, ///< values changed outside the edit protocol (a preset load)
    RescanText = 1u << 1,   ///< display names or units changed
    RescanInfo = 1u << 2,   ///< ranges, flags or defaults changed (needs a restart on most hosts)
    RescanAll = 1u << 3,    ///< the table itself changed (needs a restart)
};

class HostLink {
public:
    HostLink() = default;
    virtual ~HostLink() = default;
    HostLink(const HostLink&) = default;
    HostLink& operator=(const HostLink&) = default;

    /// Ask to be deactivated and reconfigured (latency changed, bus layout changed). Control role.
    virtual void requestRestart() noexcept {}
    /// Latency or tail changed; hosts usually require a restart to apply a new latency.
    virtual void latencyChanged(base::Frames latency) noexcept { static_cast<void>(latency); }
    virtual void tailChanged(base::Frames tail) noexcept { static_cast<void>(tail); }
    /// Parameters changed outside the edit protocol.
    virtual void requestParameterRescan(std::uint32_t flags) noexcept { static_cast<void>(flags); }
    /// The state changed in a way the host should save.
    virtual void stateDirty() noexcept {}
    /// Ask the host to call back on its main thread (for work that must happen there).
    virtual void requestMainThreadCallback() noexcept {}
    /// Ask the host to process parameter traffic without audio (CLAP flush) when idle.
    virtual void requestFlush() noexcept {}
    /// The editor wants a different size.
    virtual void requestResize(std::uint32_t width, std::uint32_t height) noexcept {
        static_cast<void>(width);
        static_cast<void>(height);
    }
};

/// The link used when no adapter is attached: every request is a no-op.
[[nodiscard]] HostLink& nullHostLink() noexcept;

} // namespace keel::processor
