#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/base/types.hpp>
#include <keel/dsp/interpolation.hpp>
#include <keel/grains/config.hpp>

#include <cstdint>
#include <span>
#include <vector>

// What a grain reads from, resolved once per block into a plain view the renderer can use
// without a branch per sample (docs/GRAINS.md §3). Grains outlive the objects they read: a
// grain born against slot 2 keeps rendering while the product swaps that slot, so every view
// carries a version and each grain checks the version it recorded at birth; a changed or empty
// slot fades the grain out instead of touching memory that may be gone.

namespace keel::grains {

/// A source resolved for the duration of one block. `channels` points at guard-padded memory
/// (linear: the integer part of a read position lies in [0, length - 1] and only the
/// interpolator's taps reach into the guard frames, which are zero) or at ring memory that
/// readers wrap with `mask`.
struct SourceView {
    static constexpr std::uint32_t kLinear = 0xFFFFFFFFu;
    const float* const* channels = nullptr;
    std::uint32_t mask = kLinear;
    std::int64_t length = 0;    ///< valid frames (linear) or capacity (ring)
    std::int64_t writeHead = 0; ///< rings only: frames written so far
    /// Rings only: the absolute engine frame at which `writeHead` was current (the product sets
    /// it to the end of the segment it just wrote). A birth at frame f reads the head as it was
    /// at f, `writeHead - (headFrame - f)`, so the position never depends on the segment cut;
    /// a frozen ring keeps an old headFrame and reads its snapshot as it is.
    std::int64_t headFrame = 0;
    std::uint32_t numChannels = 0;
    /// Source rate / engine rate, folded into the increment at birth. Above 1 a grain reads faster
    /// than 1x even at unison, and nothing band-limits that read (docs/GRAINS.md §5).
    double sampleRateRatio = 1.0;
    std::uint64_t version = 0; ///< bumped whenever the slot's object changes; 0 = empty
    SourceKind kind = SourceKind::Empty;

    [[nodiscard]] constexpr bool isEmpty() const noexcept { return channels == nullptr || numChannels == 0 || length <= 0; }
    [[nodiscard]] constexpr bool isRing() const noexcept { return mask != kLinear; }
};

/// The source slots of one engine, set by the product at the top of every block.
class SourceViews {
public:
    [[nodiscard]] base::Status configure(const base::NonRealtime& nrt, std::uint32_t slots);
    void clear() noexcept;
    void set(std::uint32_t slot, const SourceView& view) noexcept;
    [[nodiscard]] const SourceView& at(std::uint32_t slot) const noexcept {
        return slot < views_.size() ? views_[slot] : empty_;
    }
    [[nodiscard]] std::uint32_t count() const noexcept { return static_cast<std::uint32_t>(views_.size()); }

private:
    std::vector<SourceView> views_;
    SourceView empty_{};
};

/// Guarded linear sample memory: every channel is padded on both sides with
/// dsp::interp::kMaxGuardFrames zero frames, so every shipped interpolation policy may read
/// it. Filled off the audio thread; each assignment bumps the version.
class Sample {
public:
    static constexpr std::uint32_t kGuardFrames = static_cast<std::uint32_t>(dsp::interp::kMaxGuardFrames);

    /// Allocates `channels` x `frames` (zeroed) at `sampleRate`. Non-realtime.
    [[nodiscard]] base::Status configure(const base::NonRealtime& nrt, std::uint32_t channels, std::int64_t frames,
                                         double sampleRate);
    /// The writable frames of a channel (the guards stay zero).
    [[nodiscard]] std::span<float> channel(std::uint32_t index) noexcept;
    [[nodiscard]] std::span<const float> channel(std::uint32_t index) const noexcept;
    /// Marks the contents as changed: grains born against the previous version fade out.
    void bumpVersion() noexcept { ++version_; }

    [[nodiscard]] std::uint32_t numChannels() const noexcept { return channels_; }
    [[nodiscard]] std::int64_t numFrames() const noexcept { return frames_; }
    [[nodiscard]] double sampleRate() const noexcept { return sampleRate_; }
    [[nodiscard]] std::uint64_t version() const noexcept { return version_; }
    /// The view for an engine running at `engineSampleRate`. Realtime-safe.
    [[nodiscard]] SourceView view(double engineSampleRate) const noexcept;

private:
    std::vector<float> storage_;
    std::vector<const float*> pointers_;
    std::uint32_t channels_ = 0;
    std::int64_t frames_ = 0;
    std::int64_t stride_ = 0;
    double sampleRate_ = 48000.0;
    std::uint64_t version_ = 0;
};

/// A power-of-two ring per channel written while the engine runs (live input or feedback).
/// Readers wrap; the readable range is up to the write head.
class LiveRing {
public:
    /// Capacity rounds `minFrames` up to a power of two. Non-realtime.
    [[nodiscard]] base::Status configure(const base::NonRealtime& nrt, std::uint32_t channels, std::uint32_t minFrames);
    void clear() noexcept;
    /// Appends `frames` samples per channel. Realtime-safe.
    void write(const float* const* in, std::uint32_t frames) noexcept;
    [[nodiscard]] std::uint32_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] std::uint32_t numChannels() const noexcept { return channels_; }
    [[nodiscard]] std::int64_t writeHead() const noexcept { return writeHead_; }
    [[nodiscard]] SourceView view() const noexcept;

private:
    std::vector<float> storage_;
    std::vector<const float*> pointers_;
    std::uint32_t channels_ = 0;
    std::uint32_t capacity_ = 0;
    std::int64_t writeHead_ = 0;
};

} // namespace keel::grains
