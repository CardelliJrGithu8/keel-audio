#pragma once

#include "engine.hpp"
#include "payload.hpp"
#include "record.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The Setup program's window (docs/INSTALLER.md §3): Windows' own controls, so a screen reader, the
// keyboard and the system's theme and scale work without anything of Keel's UI. The engine runs on a
// worker thread and reports through the window; a file held by a running host becomes a question.

namespace keel::installer {

// The exit codes of Windows Installer, which deployment tools already understand.
inline constexpr int kExitSuccess = 0;
inline constexpr int kExitUsage = 87;
inline constexpr int kExitCancelled = 1602;
inline constexpr int kExitFailure = 1603;
inline constexpr int kExitNewerInstalled = 1638;
inline constexpr int kExitRestartRequired = 3010;

[[nodiscard]] int exitCodeOf(const EngineResult& result) noexcept;
void showError(std::wstring_view message);

[[nodiscard]] int runInstallWizard(const Manifest& manifest, std::span<const std::uint8_t> payload, const Environment& environment,
                                   std::vector<bool> selected, bool allowDowngrade, Log& log);
[[nodiscard]] int runUninstallWizard(const InstallRecord& record, const std::wstring& productDirectory, const Environment& environment,
                                     Log& log);

} // namespace keel::installer
