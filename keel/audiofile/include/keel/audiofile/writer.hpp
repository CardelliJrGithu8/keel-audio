#pragma once

#include <keel/audio/view.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// Writing audio files (docs/AUDIO_FILES.md §8): what a product exports - a render the user saves, a
// batch of them, the file a drag into a DAW carries. One container, RIFF/WAVE, in the three codings a
// DAW or a sampler expects to be handed: 16- and 24-bit PCM, and 32-bit float, which keeps whatever a
// render made, past full scale included.
//
// The samples go in the way the reader hands them out: de-interleaved float, one run per channel, and
// the rate. What reaches the file is defined for every float there is.
//
//   - An integer coding of N bits writes the code nearest x * 2^(N-1), a tie going to the even code,
//     held to [-2^(N-1), 2^(N-1) - 1]. That is the inverse of the reader, which reads a code k back as
//     k / 2^(N-1): -1.0 is the lowest code, +1.0 is held one step short of 1 at the highest, and a clip
//     the reader decoded from an N-bit file is written back as the codes it was read from. Scaling by
//     2^(N-1) - 1 instead would move every code above half scale down a step on each save. Ties are
//     common, not a corner: at 24 bits every float from 0.5 up is a code or exactly halfway between
//     two. Sent away from zero they would all move outward, an error that follows the signal; to the
//     even code they split both ways. The rounding does not depend on the thread's rounding mode.
//     The rule itself is `audio::integerCode` (keel/audio/ops.hpp), which the device edge's
//     conversions use as well, so a file and a device carry the same code for the same sample.
//   - Float32 writes every finite sample bit for bit: past full scale, -0 and subnormals included.
//   - A NaN or an infinity is written as 0 in every coding, dithered or not. A sample that is not a
//     number has no place in a file another program will mix.
//
// The format chunk follows the coding and the channel count, as the WAVE specifications ask:
//
//   16-bit PCM, one or two channels      WAVE_FORMAT_PCM, a 16-byte format chunk
//   32-bit float, one or two channels    WAVE_FORMAT_IEEE_FLOAT, an 18-byte format chunk (an empty
//                                        extension) and a fact chunk
//   24-bit PCM in any number of          WAVE_FORMAT_EXTENSIBLE, a 40-byte format chunk with the
//   channels, and every coding in more   valid bits equal to the sample's width, and a fact chunk
//   than two
//
// An extensible file's channel mask is front centre for one channel, front left and right for two,
// and no speaker positions at all for more, which is the honest answer for stems. The fact chunk states
// the frames. A data chunk of odd length (24-bit, an odd number of samples) is followed by the pad byte
// RIFF asks for, and the RIFF size counts it.
//
// What plain RIFF cannot hold is refused, never truncated or wrapped: a file whose RIFF size would
// pass 32 bits (4 GiB and 7 bytes is the largest), a frame wider than the format chunk can state, or a
// byte rate past 32 bits. Keel writes no RF64; longer audio goes out in parts.
//
// Threads: Control and workers. Nothing here is realtime: what allocates or touches a file takes the
// non-realtime capability token to say so, and the file goes through base::File, which the realtime
// guard watches.

namespace keel::audiofile {

/// How the samples are spelled in the file.
enum class WaveCoding : std::uint8_t {
    Pcm16,   ///< two's complement, two bytes a sample
    Pcm24,   ///< two's complement, three bytes a sample
    Float32, ///< IEEE 754 single precision, four bytes a sample
};

/// What an integer coding adds to a sample before it rounds.
enum class Dither : std::uint8_t {
    None,       ///< nothing: the nearest code
    Triangular, ///< TPDF noise of up to one step either way, two steps peak to peak
};

/// How a file is written. The defaults write 24-bit PCM, rounded without dither.
struct WaveOptions {
    WaveCoding coding = WaveCoding::Pcm24;
    /// Applies to the integer codings; Float32 ignores it. Triangular dither makes the rounding
    /// error's mean zero and its power a steady quarter of a step squared, whatever the signal. Plain
    /// rounding's error is smaller (a twelfth, on a busy signal) but follows the signal, which on a
    /// quiet fade makes it distortion rather than noise. Every dithered code is within one step of
    /// the undithered one.
    Dither dither = Dither::None;
    /// Chooses the dither's noise, a pure function of the seed, the channel and the frame: the same
    /// samples, options and seed give the same bytes from either entry point, however the file is cut
    /// into blocks.
    std::uint64_t ditherSeed = 0;
};

/// The length in bytes of the file that `channels` channels of `frames` frames make in `coding`, the
/// header and the pad byte included: the length encodeWave returns. Errors: InvalidArgument for no
/// channels; Capacity when the file would not fit plain RIFF or its format chunk could not state the
/// frame (more than 65535 bytes). Any thread; allocates nothing.
[[nodiscard]] base::Result<std::uint64_t> waveFileBytes(std::uint32_t channels, std::uint64_t frames,
                                                        WaveCoding coding) noexcept;

/// Encodes a whole file in memory. `channels` holds one span per channel, every one the same length.
/// `sampleRate` is stored as the nearest whole number of hertz, the only kind WAVE states. Errors:
/// InvalidArgument for no channels, channels of different lengths, a rate that does not round to
/// between 1 and 2^32 - 1, or a coding or dither that does not exist; Capacity as waveFileBytes, or
/// when the rate times the frame's bytes passes the 32 bits of the byte rate. The file's bytes are
/// not allocated until all of that has passed.
[[nodiscard]] base::Result<std::vector<std::byte>>
encodeWave(const base::NonRealtime& nrt, std::span<const std::span<const float>> channels, double sampleRate,
           const WaveOptions& options = {});

/// The same from a planar view: a decoded clip is written back with `clip.samples.constView()` and
/// `clip.sampleRate`. InvalidArgument also for a view whose channel table, or one of whose channels,
/// is null while it has frames.
[[nodiscard]] base::Result<std::vector<std::byte>> encodeWave(const base::NonRealtime& nrt,
                                                              audio::View<const float> samples,
                                                              double sampleRate,
                                                              const WaveOptions& options = {});

/// Writes the bytes encodeWave would return to `path` (UTF-8, keel/base/path.hpp), replacing whatever
/// is there. It encodes a block at a time, so the whole file is never held in memory, and the dither
/// does not depend on where a block starts. Everything encodeWave refuses is refused before the file
/// is opened, so a refused write leaves `path` as it was; a write the file system fails part-way
/// removes the file it was writing. Errors: those of encodeWave, InvalidArgument for a null path, and
/// the file system's.
[[nodiscard]] base::Status writeWaveFile(const base::NonRealtime& nrt, const char* path,
                                         std::span<const std::span<const float>> channels, double sampleRate,
                                         const WaveOptions& options = {});

/// The same from a planar view, with the view's refusals.
[[nodiscard]] base::Status writeWaveFile(const base::NonRealtime& nrt, const char* path,
                                         audio::View<const float> samples, double sampleRate,
                                         const WaveOptions& options = {});

} // namespace keel::audiofile
