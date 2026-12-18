#pragma once

#include <keel/base/platform.hpp>
#include <keel/devices/device.hpp>

#include <memory>

// The WASAPI backend (Windows, docs/DEVICES.md §3): endpoint enumeration through the MMDevice
// API with change notifications, shared-mode streams on IAudioClient3 (the engine's low-latency
// periods when the format is the mix format, automatic conversion otherwise), exclusive-mode
// streams with format probing, and capture pulled from the render thread. Device ids are
// "wasapi:<endpoint id>". Threads: Control for the backend; each stream owns one realtime
// thread (MMCSS "Pro Audio" through base::Thread).

#if KEEL_OS_WINDOWS

namespace keel::devices {

/// Null when the MMDevice API is unavailable (a session without an audio service).
[[nodiscard]] std::unique_ptr<AudioBackend> createWasapiBackend(const base::NonRealtime& nrt);

} // namespace keel::devices

#endif
