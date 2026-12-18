#pragma once

#include <keel/base/platform.hpp>
#include <keel/devices/midi.hpp>

#include <memory>

// The WinMM MIDI backend (Windows, docs/DEVICES.md §4): the multimedia MIDI API every Windows
// version provides. Short messages in both directions; system exclusive is not carried. Device
// ids are "winmm:in:<index>:<name>" and "winmm:out:<index>:<name>". Windows MIDI Services
// (MIDI 2.0, Windows 11 24H2 and later) is a later backend behind the same interfaces.

#if KEEL_OS_WINDOWS

namespace keel::devices {

[[nodiscard]] std::unique_ptr<MidiBackend> createWinmmMidiBackend(const base::NonRealtime& nrt);

} // namespace keel::devices

#endif
