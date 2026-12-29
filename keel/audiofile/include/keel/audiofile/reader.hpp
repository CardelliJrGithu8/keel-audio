#pragma once

#include <keel/audio/buffer.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>

#include <cstddef>
#include <cstdint>
#include <span>

// Reading audio files (docs/AUDIO_FILES.md): what a sampler, a convolution reverb or a granular
// engine loads from disk. Keel reads three containers itself - WAVE, AIFF and FLAC - and hands four
// compressed ones - MP3, AAC in ADTS or MPEG-4, and WMA - to the operating system's codecs, from a
// file ("Compressed audio through the operating system" there). Every one of them arrives as the same
// thing: de-interleaved 32-bit float in an `audio::Buffer`, with the rate the file was recorded at.
// Decoding does not resample: a file at another rate keeps its own, and the product converts if it
// must, because only the product knows what quality that conversion needs.
//
// The bytes of a file are untrusted input. Every parser here reads through a bounds-checked cursor,
// nothing is allocated before the header has been read and checked against `Limits`, and a file
// that does not survive those checks is refused rather than truncated into something plausible.
//
// Threads: Control and workers; nothing here is realtime, and every entry point takes the
// non-realtime capability token to say so.

namespace keel::audiofile {

enum class Container : std::uint8_t {
    Unknown,
    Wave, ///< RIFF/WAVE, including WAVE_FORMAT_EXTENSIBLE and RF64
    Aiff, ///< FORM/AIFF and AIFF-C
    Flac, ///< native FLAC (not FLAC in an Ogg stream), also behind an ID3v2 tag
    // The compressed containers, decoded by the operating system and only from a file
    // (needsSystemCodecs).
    Mp3,   ///< MPEG-1/2/2.5 audio layer III: an ID3v2 tag, or a frame header the next frame confirms
    Adts,  ///< AAC in ADTS frames: a .aac file, with or without an ID3v2 tag in front
    Mpeg4, ///< an ISO base media file (an `ftyp` box first): .m4a and .mp4, whatever audio codec it holds
    Asf,   ///< Advanced Systems Format: .wma, and the audio of a .wmv
};

/// Whether a container is decoded by the operating system rather than by Keel. Those are read from
/// a file only, and only where checkSystemCodecs succeeds.
[[nodiscard]] constexpr bool needsSystemCodecs(Container container) noexcept {
    return container == Container::Mp3 || container == Container::Adts || container == Container::Mpeg4 ||
           container == Container::Asf;
}

/// How the samples are spelled in the file. What comes back from a decode is always float, but a
/// product that is writing the file back out, or showing the user what it loaded, wants to know.
enum class SampleType : std::uint8_t {
    Unknown,
    PcmInteger, ///< signed, except 8-bit WAVE, which is unsigned by definition
    Float,      ///< IEEE 754, 32 or 64 bit
    Coded,      ///< a codec's bitstream (MP3, AAC, WMA): no samples until decoded, and no depth to state
};

/// What a file says about itself, read from its header without decoding any audio.
struct Info {
    Container container = Container::Unknown;
    SampleType sampleType = SampleType::Unknown;
    double sampleRate = 0.0;
    std::uint32_t channels = 0;
    /// Frames per channel. For a compressed container inspectFile estimates it from the length the
    /// file states, and the decode can differ by the codec's priming and padding (or by more, for
    /// an MP3 or ADTS stream, whose length the operating system estimates from its size); a decoded
    /// clip's own Info counts what was decoded.
    std::uint64_t frames = 0;
    std::uint16_t bitsPerSample = 0; ///< the file's own depth: 8, 16, 20, 24, 32 or 64; zero when Coded

    /// Seconds of audio, or zero when the file names no rate.
    [[nodiscard]] double duration() const noexcept { return sampleRate > 0.0 ? static_cast<double>(frames) / sampleRate : 0.0; }
};

/// The most frames a decode will ever produce, whatever a caller allows: the buffer behind a clip
/// counts its frames in 32 bits, and a count near that edge rounds up to nothing inside it, so the
/// reader stops well short of the edge rather than trusting arithmetic near it. 2^31 frames is over
/// twelve hours at 48 kHz.
inline constexpr std::uint64_t kFrameCeiling = 1ull << 31;

/// What a decode is allowed to spend before it refuses. The defaults suit a plugin loading a
/// sample a person chose; a service reading files it did not choose should lower them. Raising one
/// above `kFrameCeiling` does not raise the ceiling.
struct Limits {
    std::uint32_t maxChannels = 64;
    /// Frames per channel, capped by kFrameCeiling however high this is set.
    std::uint64_t maxFrames = kFrameCeiling;
    /// Frames times channels: what the decoded buffer will hold. 256 Mi samples is 1 GiB of float.
    std::uint64_t maxSamples = 256ull << 20;
    /// The most a file may be before it is even read from disk.
    std::uint64_t maxFileBytes = 2ull << 30;
};

/// A decoded file: the samples, and the rate they were recorded at.
struct Clip {
    double sampleRate = 0.0;
    audio::Buffer<float> samples;
    /// What the file was, for a product that wants to say so or write the same kind back.
    Info source;

    [[nodiscard]] std::uint32_t channels() const noexcept { return samples.numChannels(); }
    [[nodiscard]] std::uint32_t frames() const noexcept { return samples.capacity(); }
    [[nodiscard]] bool empty() const noexcept { return samples.numChannels() == 0 || samples.capacity() == 0; }
    [[nodiscard]] double duration() const noexcept {
        return sampleRate > 0.0 ? static_cast<double>(frames()) / sampleRate : 0.0;
    }
};

/// Which container these bytes begin like, from the first few bytes alone. Cheap and total: it
/// reads no further than the magic, and Unknown is an answer, not a failure. Two magics look a
/// little further, and only as far as the bytes given reach: an ID3v2 tag is stepped over to see
/// whether FLAC or ADTS follows it (MP3 otherwise), and an MP3 or ADTS frame header counts only
/// when the header where its frame ends agrees with it. Fewer than 12 bytes are Unknown.
[[nodiscard]] Container sniff(std::span<const std::byte> bytes) noexcept;

/// Reads the header. Errors: Unsupported when the bytes are not a container Keel reads or use a
/// coding it does not, Corrupt when the container is malformed. A compressed container
/// (needsSystemCodecs) is Unsupported here: the operating system decodes it from a file, so use
/// inspectFile.
[[nodiscard]] base::Result<Info> inspect(std::span<const std::byte> bytes);

/// Decodes a whole file held in memory. Errors: those of inspect, plus Capacity when the file
/// wants more than `limits` allows and OutOfMemory when the buffer cannot be had. A compressed
/// container is Unsupported here, as in inspect; use decodeFile.
[[nodiscard]] base::Result<Clip> decode(const base::NonRealtime& nrt, std::span<const std::byte> bytes,
                                        const Limits& limits = {});

/// Reads a file's header from disk. Errors: those of inspect, plus the file system's. A compressed
/// container is opened by the operating system, which also finds its rate and channels; its
/// errors are those of checkSystemCodecs, Corrupt when the operating system cannot read the file
/// as the kind it begins like, and Unsupported when it holds no audio stream or none the system
/// can decode.
[[nodiscard]] base::Result<Info> inspectFile(const base::NonRealtime& nrt, const char* path);

/// Reads and decodes a file. Errors: those of decode, plus Capacity when the file is longer than
/// `limits.maxFileBytes` and the file system's. A compressed container is decoded by the operating
/// system, with inspectFile's errors and these: Capacity before anything is allocated when the
/// length the file states is already past `limits`, and Capacity during the decode when the
/// audio runs past them anyway (a stated length can be wrong); Corrupt when the decoder stops with
/// an error, when nothing decodes, and when an MPEG-4 or ASF file ends well before the length it
/// states (it was cut off). An MP3 or ADTS stream states no length of its own, so one cut short
/// is a shorter stream, read as such. Peak memory is twice the decoded audio: it is gathered in
/// blocks while its length is unknown, then copied into a buffer of exactly that length.
[[nodiscard]] base::Result<Clip> decodeFile(const base::NonRealtime& nrt, const char* path, const Limits& limits = {});

/// Whether this machine decodes the compressed containers at all: success, or the error every
/// compressed inspectFile and decodeFile would return. On Windows the codecs are Media Foundation's,
/// loaded when first asked for rather than linked, because a Windows "N" edition has none until
/// its Media Feature Pack is installed: there this is Unsupported, and says so. On other platforms
/// Keel has no system reader yet, and this is Unsupported. A product can ask before it offers
/// those files in a dialog.
[[nodiscard]] base::Status checkSystemCodecs(const base::NonRealtime& nrt);

} // namespace keel::audiofile
