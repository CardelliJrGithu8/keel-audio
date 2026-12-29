#include <keel/render/audio_file.hpp>

#include <keel/audiofile/reader.hpp>
#include <keel/audiofile/writer.hpp>

#include <algorithm>
#include <cstddef>
#include <span>

// The offline tooling's WAV calls, over keel::audiofile. Reading has been its since M39: this file used
// to carry a second RIFF parser, and one bounds-checked parser under the fuzzer is worth more than two.
// Writing is its too now, for the same reason: one writer, whose quantisation and header layouts are
// stated and tested in one place (keel/audiofile/writer.hpp).

namespace keel::render {

void AudioFile::resize(std::uint32_t numChannelsIn, std::int64_t frames) {
    channels.assign(numChannelsIn, std::vector<float>(static_cast<std::size_t>(frames < 0 ? 0 : frames), 0.0f));
}

std::vector<const float*> AudioFile::channelPointers() const {
    std::vector<const float*> pointers;
    pointers.reserve(channels.size());
    for (const auto& c : channels) {
        pointers.push_back(c.data());
    }
    return pointers;
}

std::vector<float*> AudioFile::channelPointers() {
    std::vector<float*> pointers;
    pointers.reserve(channels.size());
    for (auto& c : channels) {
        pointers.push_back(c.data());
    }
    return pointers;
}

bool AudioFile::isRectangular() const noexcept {
    for (const auto& c : channels) {
        if (c.size() != channels.front().size()) {
            return false;
        }
    }
    return true;
}

bool readWav(const std::string& path, AudioFile& out, std::string& error) {
    // One parser for the whole framework: the bounds-checked one that the fuzzer exercises.
    base::NonRealtime nrt;
    auto clip = audiofile::decodeFile(nrt, path.c_str(), {});
    if (!clip.ok()) {
        error = std::string(clip.status().error().message) + ": " + path;
        return false;
    }
    const audiofile::Clip& decoded = clip.value();
    out.sampleRate = decoded.sampleRate;
    out.resize(decoded.channels(), static_cast<std::int64_t>(decoded.frames()));
    const float* const* source = decoded.samples.channelPointers();
    for (std::uint32_t c = 0; c < decoded.channels(); ++c) {
        std::copy(source[c], source[c] + decoded.frames(), out.channels[c].begin());
    }
    return true;
}

bool writeWav(const std::string& path, const AudioFile& audio, WavFormat format, std::string& error) {
    std::vector<std::span<const float>> channels;
    channels.reserve(audio.channels.size());
    for (const std::vector<float>& channel : audio.channels) {
        channels.emplace_back(channel);
    }
    audiofile::WaveOptions options;
    options.coding = format == WavFormat::Float32 ? audiofile::WaveCoding::Float32
                     : format == WavFormat::Pcm24 ? audiofile::WaveCoding::Pcm24
                                                  : audiofile::WaveCoding::Pcm16;
    base::NonRealtime nrt;
    // The path is UTF-8 (keel/base/path.hpp); base::File opens it through the wide API on Windows.
    const base::Status written =
        audiofile::writeWaveFile(nrt, path.c_str(), channels, audio.sampleRate, options);
    if (!written.ok()) {
        error = "writeWav: " + std::string(written.error().message) + ": " + path;
        return false;
    }
    return true;
}

} // namespace keel::render
