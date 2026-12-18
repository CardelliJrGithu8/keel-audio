#pragma once

#include <cstdint>
#include <string>
#include <vector>

// De-interleaved audio held in memory, and the files it comes from. Reading and writing are both
// keel::audiofile's (WAVE, AIFF and FLAC read, M39; WAVE written, keel/audiofile/writer.hpp); this
// module keeps the loose `AudioFile` shape the offline tooling was ported with and the two calls over
// it. Non-realtime tooling: allocates freely, reports failures as messages.

namespace keel::render {

struct AudioFile {
    double sampleRate = 48000.0;
    std::vector<std::vector<float>> channels; ///< channels[c][frame]

    [[nodiscard]] std::uint32_t numChannels() const noexcept { return static_cast<std::uint32_t>(channels.size()); }
    [[nodiscard]] std::int64_t numFrames() const noexcept {
        return channels.empty() ? 0 : static_cast<std::int64_t>(channels.front().size());
    }
    void resize(std::uint32_t numChannels, std::int64_t frames);
    [[nodiscard]] std::vector<const float*> channelPointers() const;
    [[nodiscard]] std::vector<float*> channelPointers();
    [[nodiscard]] float at(std::uint32_t channel, std::int64_t frame) const noexcept {
        return channels[channel][static_cast<std::size_t>(frame)];
    }
    /// True when every channel has the same length.
    [[nodiscard]] bool isRectangular() const noexcept;
};

/// The codings writeWav writes: audiofile::WaveCoding's, by the names the tooling has always used.
enum class WavFormat : std::uint8_t { Float32, Pcm16, Pcm24 };

/// Reads any audio file keel::audiofile reads: WAVE (PCM 8/16/24/32 and IEEE float 32/64,
/// including the extensible header and RF64), AIFF and AIFF-C, and FLAC. The name is the one the
/// offline tooling has always called it by.
[[nodiscard]] bool readWav(const std::string& path, AudioFile& out, std::string& error);

/// Writes `audio` to `path` (UTF-8) through audiofile::writeWaveFile, without dither: its quantisation,
/// its header layouts and its refusals, among them channels of different lengths and no channels.
[[nodiscard]] bool writeWav(const std::string& path, const AudioFile& audio, WavFormat format, std::string& error);

} // namespace keel::render
