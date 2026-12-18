#pragma once

// Experimental API: it may change without a deprecation period. docs/STREAM_SAMPLER.md lists what a
// product built on it still needs.

#include <keel/audiofile/wave_stream.hpp>
#include <keel/events/event.hpp>

#include <memory>
#include <span>

namespace keel::sampler {

/// A MIDI key selects a region and a prepared fixed pitch. Coordinates are absolute file frames.
struct Region {
    int16_t key = 60;
    uint64_t begin = 0;
    uint64_t end = 0;              ///< Exclusive; 0 resolves to the file end at preparation.
    bool loop = false;             ///< Repeat the region; note-off still enters the release envelope.
    float gain = 1.0f;             ///< Finite, 0..4. The mix is not normalised or limited.
    uint32_t pitchNumerator = 1;   ///< Source playback speed multiplier; each term 1..65536.
    uint32_t pitchDenominator = 1; ///< 2/1 is an octave up; requires enableRateConversion.
    /// Linear tail/head overlap before SRC; requires loop, <= half its length. 0 preserves a hard wrap.
    /// Resume at begin + overlap: the repeating period is region length minus overlap, in source frames.
    uint32_t loopCrossfadeFrames = 0;
};

struct Config {
    audiofile::WaveCacheConfig cache{.pages = 32}; ///< Two per default voice; a looped voice can need four
    double sampleRate = 48000.0;   ///< Must equal file rate unless conversion is enabled (integer Hz).
    uint32_t voices = 16;          ///< 1..64.
    uint32_t maxBlockFrames = 512; ///< 1..65536; also the prefetch horizon.
    uint32_t maxEvents = 512;      ///< 1..16384; sorted events per call.
    uint32_t attackFrames = 64;    ///< Linear ramp; 0 is immediate, maximum 1<<24.
    uint32_t releaseFrames = 256;  ///< Linear ramp from the current gain; 0 stops immediately.
    bool stealOldest = true;       ///< Otherwise drop new notes when all slots are occupied.
    uint64_t maxScratchBytes = 8ull << 20; ///< Shared output plus optional 256-frame SRC/crossfade buffers.
    bool enableRateConversion = false;     ///< Opt in to fixed region pitch and file/output rate conversion.
    uint64_t maxRateTableBytes = 64ull << 20; ///< Total unique ratio tables; shared across regions/voices.
    uint64_t maxRateStateBytes = 64ull << 20; ///< All converter and missing-source history objects.
    /// A voice whose slot a new note takes - a steal, or the same note again - fades out over this
    /// many frames, linearly from the gain it has, and the new note starts in the slot when the fade
    /// has ended: late by the fade, at a frame that does not depend on how the block is cut. 0, the
    /// default, is what the sampler always did: the voice is cut in one sample and the new note
    /// starts at once, which clicks (the framework review of 2026-11-11; the owner's choice of
    /// 2026-11-12 was to fix it as a second path beside the first). A note released before its turn
    /// came never sounds. Maximum 1<<24. While a slot fades, voice() reports the note that took it and
    /// the source position of the voice still fading.
    uint32_t stealFadeFrames = 0;
    /// The three ramps in seconds. Each, when above 0, replaces its frame count with
    /// round(seconds * sampleRate), at least one frame: a count of frames is another time at every
    /// sample rate (the default attack of 64 frames is 1.45 ms at 44.1 kHz and 0.33 ms at 192 kHz).
    double attackSeconds = 0.0;
    double releaseSeconds = 0.0;
    double stealFadeSeconds = 0.0;
};

struct RenderResult {
    uint64_t missingVoiceFrames = 0;  ///< Voice-output frames whose support includes missing source data.
    base::Error error{};              ///< Invalid call or first disk/cache error; no allocation.
    uint64_t missingSourceFrames = 0; ///< Missing source reads per voice, including filter lookahead.
};

struct VoiceState {
    bool active = false;
    bool releasing = false;
    events::NoteId note{};
    uint64_t sourceFrame = 0;    ///< Main read position; crossfaded wraps resume at begin + overlap.
    uint32_t sourceFraction = 0; ///< Fractional part of the next audible source position.
    uint32_t sourceDivisor = 1;
};

/// Polyphonic one-file region/loop sampler, sharing one WavePageCache on one audio reader.
/// Prepare, move and destroy with reader AND worker stopped. File/regions stay immutable.
/// One audio owner calls process/prefetch/seek/reset/observers. One worker calls service;
/// service calls never overlap. processOffline takes over BOTH roles with both users stopped.
/// No parallel voice rendering or page leases. See docs/STREAM_SAMPLER.md and ADR-0032.
class StreamSampler {
public:
    StreamSampler() noexcept;
    ~StreamSampler() noexcept;
    StreamSampler(StreamSampler&&) noexcept;
    StreamSampler& operator=(StreamSampler&&) noexcept;
    StreamSampler(const StreamSampler&) = delete;
    StreamSampler& operator=(const StreamSampler&) = delete;

    /// Empty regions supplies key 60 over the whole file. At most 128 unique keys.
    /// Failure preserves the old sampler; success resets voices. Allocates bounded storage.
    base::Status prepare(const base::NonRealtime& nrt, const char* path, Config config = {},
                         std::span<const Region> regions = {}) noexcept;
    void reset() noexcept KEEL_RT;

    /// Replaces output, consuming NoteOn/NoteOff/NoteChoke at exact local frame offsets in arrival
    /// order. Other kinds/tuning/known note length are ignored. Output must match file channels.
    /// Unsorted/out-of-range/too many events or bad output shape: silence, error, unchanged state.
    /// Events at output.numFrames() (including 0) apply after audio. Misses advance voice time.
    /// Event storage must not alias writable output storage.
    [[nodiscard]] RenderResult process(audio::View<float> output,
                                       std::span<const events::Event> events = {}) noexcept KEEL_RT;
    /// Same arithmetic, with synchronous bounded page preloading outside realtime. Errors may
    /// leave a partial render and advanced voices: reject output and reprepare before retry
    /// (reset() keeps a failed page cached).
    [[nodiscard]] RenderResult processOffline(const base::NonRealtime& nrt, audio::View<float> output,
                                              std::span<const events::Event> events = {}) noexcept;

    /// Requests source for the next maxBlockFrames, including rate lookahead and both loop branches. False if
    /// any request is refused; pending/ready pages count as accepted. Does no disk work or waiting.
    /// Call it after process(): it requests from the current cursors. True does not keep a needed page
    /// from being replaced when the voices need more pages than the cache has (docs/STREAM_SAMPLER.md).
    [[nodiscard]] bool prefetch() noexcept KEEL_RT;
    uint32_t service(const base::NonRealtime& nrt, uint32_t maxPages = 1) noexcept;
    /// Current slot only; callers must not retain slot indices across note events/voice stealing.
    /// Keeps envelope/identity; restarts rate history/phase with zero left padding at the new frame.
    /// Out-of-region/free-slot seeks fail without changes.
    [[nodiscard]] bool seekVoice(uint32_t slot, uint64_t sourceFrame) noexcept KEEL_RT;

    [[nodiscard]] VoiceState voice(uint32_t slot) const noexcept KEEL_RT;
    [[nodiscard]] uint32_t activeVoices() const noexcept KEEL_RT;
    [[nodiscard]] uint64_t steals() const noexcept KEEL_RT;
    [[nodiscard]] uint64_t droppedNotes() const noexcept KEEL_RT;
    [[nodiscard]] uint64_t
    bufferBytes() const noexcept KEEL_RT; ///< Cache/scratch + SRC tables/history objects.
    [[nodiscard]] const audiofile::Info& info() const noexcept KEEL_RT;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace keel::sampler
