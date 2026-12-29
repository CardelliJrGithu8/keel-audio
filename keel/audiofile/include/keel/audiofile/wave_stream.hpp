#pragma once

#include <keel/audiofile/reader.hpp>
#include <keel/base/file.hpp>
#include <keel/base/memory.hpp>

#include <memory>

// Bounded RIFF/WAVE disk access and a single-reader/single-worker page cache (ADR-0031).
// Files must remain immutable while open. No sample-rate conversion or channel remapping.

namespace keel::audiofile {

struct WaveReadLimits {
    uint32_t maxChannels = 64;       ///< Hard ceiling: 64.
    uint32_t maxReadFrames = 4096;   ///< Hard ceiling: 1<<20; scratch allocated at open.
    uint32_t maxHeaderChunks = 4096; ///< Limits even zero-length/unknown chunks.
    uint64_t maxFileBytes = (1ull << 32) + 8;
    uint64_t maxScratchBytes = 8ull << 20;
};

/// Seekable PCM 8/16/24/32 or float 32/64 RIFF/WAVE. Strict header validation; RF64 is deferred.
/// All operations, moves and destruction are Control/worker only and externally serialised.
class WaveReader {
public:
    WaveReader() noexcept = default;
    WaveReader(WaveReader&&) noexcept = default;
    WaveReader& operator=(WaveReader&&) noexcept = default;
    WaveReader(const WaveReader&) = delete;
    WaveReader& operator=(const WaveReader&) = delete;

    /// On failure an already-open reader is preserved. Allocates only bounded interleaved scratch.
    base::Status open(const base::NonRealtime& nrt, const char* path, WaveReadLimits limits = {}) noexcept;
    [[nodiscard]] bool isOpen() const noexcept { return file_.isOpen(); }
    [[nodiscard]] const Info& info() const noexcept { return info_; }
    [[nodiscard]] uint64_t scratchBytes() const noexcept { return scratchBytes_; }

    /// Fills exactly the file's channels, up to maxReadFrames. Returns frames decoded; EOF tail is
    /// zero. Errors zero the entire destination. Short disk reads inside declared data are errors.
    base::Result<uint32_t> read(const base::NonRealtime& nrt, uint64_t firstFrame,
                               audio::View<float> destination) noexcept;

private:
    base::File file_;
    Info info_{};
    WaveReadLimits limits_{};
    base::UniqueAligned<std::byte[]> scratch_;
    uint64_t dataOffset_ = 0;
    uint64_t scratchBytes_ = 0;
    uint32_t frameBytes_ = 0;
};

struct WaveCacheConfig {
    WaveReadLimits reader{}; ///< maxReadFrames is also the page size.
    uint32_t pages = 8;      ///< 1..64 independently owned pages.
    uint64_t maxCacheBytes = 32ull << 20; ///< Page buffers + slot storage, excluding reader scratch.
};

struct WaveCacheRead {
    uint32_t copiedFrames = 0;
    uint32_t missingFrames = 0; ///< In-file frames unavailable now; filled with zero.
    base::Error error{};       ///< Invalid use or the first worker I/O error encountered.
};

/// Experimental API: it may change without a deprecation period (docs/STREAM_SAMPLER.md).
/// Fixed-memory cache for one immutable file. Prepare/move/destroy only with both users stopped.
/// Exactly one audio reader calls request/read; exactly one worker calls service (never concurrently
/// with another service). No internal thread: products can schedule service on a shared worker.
/// Observers require successful prepare and no concurrent prepare/move/destruction.
class WavePageCache {
public:
    WavePageCache() noexcept;
    ~WavePageCache() noexcept;
    WavePageCache(WavePageCache&&) noexcept;
    WavePageCache& operator=(WavePageCache&&) noexcept;
    WavePageCache(const WavePageCache&) = delete;
    WavePageCache& operator=(const WavePageCache&) = delete;

    /// Failure preserves the existing cache. This does not preload any audio.
    base::Status prepare(const base::NonRealtime& nrt, const char* path, WaveCacheConfig config = {}) noexcept;
    [[nodiscard]] const Info& info() const noexcept;
    [[nodiscard]] uint64_t bufferBytes() const noexcept; ///< Slots + audio pages + reader scratch.

    /// Audio-reader side, bounded and allocation-free. True if cached/pending/accepted. False for
    /// EOF, unprepared, or all slots pending/loading. The least recently used ready page is replaced.
    [[nodiscard]] bool request(uint64_t frame) noexcept KEEL_RT;
    /// Copies available pages, queues missing ones, and zeroes gaps/EOF. Never waits or reads disk.
    /// Missing data is NOT block-plan deterministic; pre-request/service offline before reading.
    [[nodiscard]] WaveCacheRead read(uint64_t firstFrame, audio::View<float> destination) noexcept KEEL_RT;

    /// Worker only. Visits at most one pass of the slots and loads at most maxPages (0 does none).
    /// Returns pages completed, including failures. Failed pages stay cached until evicted/reprepared;
    /// a request for one is a use, not a retry, so a reader that keeps requesting it keeps it failed.
    uint32_t service(const base::NonRealtime& nrt, uint32_t maxPages = 1) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace keel::audiofile
