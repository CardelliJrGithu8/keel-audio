#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <vector>

// Minimal file access. Every operation is non-realtime and checked by the RT guard (RS-2, RS-8).

namespace keel::base {

class File {
public:
    enum class Mode : uint8_t {
        Read,
        Write,
        Append,
    };

    File() noexcept = default;
    ~File() noexcept { close(); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    File(File&& other) noexcept : file_(other.file_) { other.file_ = nullptr; }
    File& operator=(File&& other) noexcept;

    Status open(const NonRealtime& nrt, const char* path, Mode mode) noexcept;
    void close() noexcept;
    [[nodiscard]] bool isOpen() const noexcept { return file_ != nullptr; }

    /// Reads up to buffer.size() bytes; returns the number read (0 at end of file).
    Result<std::size_t> read(std::span<std::byte> buffer) noexcept;
    Result<std::size_t> write(std::span<const std::byte> data) noexcept;
    /// Absolute byte position, checked against the platform's signed file-offset range.
    /// Seeking past EOF is allowed; a successful seek clears the EOF indicator.
    Status seek(uint64_t offset) noexcept;
    Result<uint64_t> size() noexcept;
    Status flush() noexcept;
    /// flush(), and then the operating system's own buffers to the device: once this succeeds the bytes
    /// written so far survive a power loss. It waits for the disk; for a file that must not be lost.
    Status sync() noexcept;

private:
    std::FILE* file_ = nullptr;
};

/// Deletes a file; success when it did not exist.
Status removeFile(const NonRealtime& nrt, const char* path) noexcept;

/// True when a regular file (or any openable path) exists at `path`.
[[nodiscard]] bool fileExists(const NonRealtime& nrt, const char* path) noexcept;

/// Reads a whole file (configuration, sessions, presets). Allocates.
[[nodiscard]] Result<std::vector<std::byte>> readFile(const NonRealtime& nrt, const char* path);

/// Writes (replaces) a whole file. The file is emptied first and then written, so a crash, a power
/// loss, a full disk or a failed write in between leaves it empty or cut short: for output that can be
/// made again. What a person made goes through writeFileAtomic.
Status writeFile(const NonRealtime& nrt, const char* path, std::span<const std::byte> data) noexcept;

/// Replaces a whole file so that whoever reads `path` finds the old contents or the new ones, whole, and
/// never a file cut short: the bytes go to a new file beside `path`, are synced to the device, and that
/// file then takes `path`'s name in one step. Anything that stops it on the way - a crash, a power loss,
/// a full disk, a failed write, a reader holding `path` open on Windows - leaves `path` as it was and
/// returns the error. For presets, settings and sessions. It costs a sync and room for both copies, the
/// folder must allow a new file, and the file is a new one: a hard link to the old keeps the old bytes.
/// A process killed mid-write leaves its unfinished copy behind, named `path` + ".keel-new-<n>-<n>".
[[nodiscard]] Status writeFileAtomic(const NonRealtime& nrt, const char* path, std::span<const std::byte> data);

} // namespace keel::base
