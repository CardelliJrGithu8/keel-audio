// FLAC through the vendored decoder (docs/DEPENDENCIES.md, docs/AUDIO_FILES.md). The library is an
// implementation detail: it is linked PRIVATE, none of its types appear in a Keel header, and
// nothing it allocates leaves this file. Keel checks what the stream claims against the caller's
// limits before a single frame is decoded, and de-interleaves in chunks so that a long file never
// needs a second copy of itself in memory.

#include "containers.hpp"

#include <algorithm>
#include <vector>

#include "dr_flac.h"

namespace keel::audiofile::detail {

namespace {

/// Closes the decoder however the function it was opened in leaves.
struct Decoder {
    drflac* handle = nullptr;
    explicit Decoder(drflac* h) noexcept : handle(h) {}
    ~Decoder() noexcept {
        if (handle != nullptr) {
            drflac_close(handle);
        }
    }
    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;
};

/// Frames per read. Big enough that the call overhead is nothing, small enough that the scratch
/// stays in cache and a refused file has cost almost nothing.
constexpr std::uint32_t kChunkFrames = 4096;

/// What a stream's bytes can carry at the most, for sizing the buffer by the bytes instead of by the
/// header's claim. A FLAC frame codes at most 65535 samples a channel. The shortest frame there can be
/// is a mono one of constant subframes: a header of six bytes (sync and flags two, block size and rate
/// one, channels and depth one, the frame number one, its checksum one), a subframe of a header byte
/// and a sample of at least four bits, and a two-byte checksum - ten bytes. Nine is used, so the bound
/// errs towards a longer buffer and never towards a shorter clip.
constexpr std::uint64_t kMostBlockFrames = 65535;
constexpr std::uint64_t kLeastFrameBytes = 9;

[[nodiscard]] base::Error corrupt(const char* message) noexcept { return base::baseError(base::BaseError::Corrupt, message); }
[[nodiscard]] base::Error unsupported(const char* message) noexcept {
    return base::baseError(base::BaseError::Unsupported, message);
}

[[nodiscard]] Info infoOf(const drflac& flac) noexcept {
    Info info;
    info.container = Container::Flac;
    info.sampleType = SampleType::PcmInteger; // FLAC codes integer samples, whatever the depth
    info.channels = flac.channels;
    info.sampleRate = static_cast<double>(flac.sampleRate);
    info.frames = flac.totalPCMFrameCount;
    info.bitsPerSample = flac.bitsPerSample;
    return info;
}

} // namespace

base::Result<Info> readFlacInfo(std::span<const std::byte> bytes) {
    Decoder decoder(drflac_open_memory(bytes.data(), bytes.size(), nullptr));
    if (decoder.handle == nullptr) {
        return corrupt("not a FLAC stream Keel can open");
    }
    return infoOf(*decoder.handle);
}

base::Result<Clip> decodeFlac(const base::NonRealtime& nrt, std::span<const std::byte> bytes, const Limits& limits) {
    Decoder decoder(drflac_open_memory(bytes.data(), bytes.size(), nullptr));
    if (decoder.handle == nullptr) {
        return corrupt("not a FLAC stream Keel can open");
    }
    const Info info = infoOf(*decoder.handle);
    if (info.channels == 0 || info.sampleRate <= 0.0) {
        return corrupt("FLAC stream with no channels or no rate");
    }
    if (info.frames == 0) {
        // A stream whose header does not say how long it is would have to be decoded to find out,
        // and then no limit could be checked first. Files written by an encoder state it.
        return unsupported("FLAC stream that does not state its length");
    }
    if (info.channels > limits.maxChannels) {
        return base::baseError(base::BaseError::Capacity, "FLAC stream with more channels than allowed");
    }
    if (info.frames > limits.maxFrames || info.frames > kFrameCeiling ||
        info.frames > limits.maxSamples / info.channels) {
        return base::baseError(base::BaseError::Capacity, "FLAC stream longer than allowed");
    }

    // The length is the header's claim, and until 2026-11-11 the buffer was made and cleared on the
    // strength of it: a stream of a few dozen bytes stating 2^28 frames cost a gigabyte before one frame
    // was decoded. The bytes bound what the stream can carry whatever it states - a frame codes at most
    // 65535 samples a channel (the format's largest block) and is never shorter than kLeastFrameBytes -
    // so the buffer is as long as the smaller of the two, and no audio a stream holds is ever beyond it.
    const std::uint64_t carried = (static_cast<std::uint64_t>(bytes.size()) / kLeastFrameBytes + 1) * kMostBlockFrames;

    Clip clip;
    clip.sampleRate = info.sampleRate;
    clip.source = info;
    const auto frames = static_cast<std::uint32_t>(std::min(info.frames, carried));
    clip.samples = audio::Buffer<float>(nrt, info.channels, frames);
    if (!clip.samples.valid()) {
        return base::baseError(base::BaseError::OutOfMemory, "no room for the decoded audio");
    }
    clip.samples.clear();

    // The decoder hands back interleaved frames; the scratch holds one chunk of them.
    std::vector<float> scratch(static_cast<std::size_t>(kChunkFrames) * info.channels);
    float* const* destination = clip.samples.channelPointers();
    std::uint32_t written = 0;
    while (written < frames) {
        const std::uint32_t wanted = std::min(kChunkFrames, frames - written);
        const auto got = static_cast<std::uint32_t>(drflac_read_pcm_frames_f32(decoder.handle, wanted, scratch.data()));
        if (got == 0) {
            break; // the stream ended early; what was decoded is kept, and the clip is cut to it below
        }
        for (std::uint32_t f = 0; f < got; ++f) {
            const float* frame = scratch.data() + static_cast<std::size_t>(f) * info.channels;
            for (std::uint32_t c = 0; c < info.channels; ++c) {
                destination[c][written + f] = frame[c];
            }
        }
        written += got;
    }

    // A clip holds the frames the file carried and no others, and its `source` describes the clip and not
    // the header's claim - the same as the coded containers, which learn their true length only by
    // decoding (src/windows/system_codecs_windows.cpp). A stream can end before the length its STREAMINFO
    // states: cut short by the recorder, by a copy, or by a frame the decoder cannot read. The frames that
    // never arrived would otherwise stay as the silence this buffer was cleared to, and a partial
    // recording would present itself as a whole one - a sampler looping over the silence, a length reading
    // long. What is there is read (docs/AUDIO_FILES.md section 3) and the clip says how much that was;
    // `inspect` still reports what the header claims, which is what a caller comparing the two needs.
    // The buffer is sized once (REALTIME_SAFETY.md RS-3), so a short stream pays for a second buffer of
    // its own size; an intact file, which is every other file, copies nothing.
    if (written == 0) {
        return corrupt("FLAC stream that states a length but holds no audio Keel can decode");
    }
    if (written < frames) {
        audio::Buffer<float> exact(nrt, info.channels, written);
        if (!exact.valid()) {
            return base::baseError(base::BaseError::OutOfMemory, "no room for the frames that decoded");
        }
        for (std::uint32_t c = 0; c < info.channels; ++c) {
            std::copy_n(destination[c], written, exact.channelPointers()[c]);
        }
        clip.samples = std::move(exact);
    }
    clip.source.frames = written; // the clip, not the claim: the same number for an intact file
    return clip;
}

} // namespace keel::audiofile::detail
