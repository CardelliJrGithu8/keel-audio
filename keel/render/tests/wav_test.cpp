// WAV files: float, 16- and 24-bit PCM round trips, and rejection of bad input.

#include <keel/audiofile/reader.hpp>
#include <keel/render/audio_file.hpp>
#include <keel/testing/test.hpp>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <string>
#include <system_error>

using namespace keel;
using keel::render::AudioFile;
using keel::render::WavFormat;

namespace {

std::string scratchPath(const char* name) {
    // One file set per test process: suites of two build legs run side by side and must not race
    // on the same names (as keel/ui/hotreload/tests/reload_test.cpp).
    static const std::string suffix = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    return (std::filesystem::temp_directory_path() / (suffix + "-" + name)).string();
}

AudioFile sample() {
    AudioFile audio;
    audio.sampleRate = 44100.0;
    audio.resize(2, 100);
    for (std::int64_t f = 0; f < 100; ++f) {
        audio.channels[0][static_cast<std::size_t>(f)] = std::sin(static_cast<float>(f) * 0.1f) * 0.9f;
        audio.channels[1][static_cast<std::size_t>(f)] = static_cast<float>(f) / 100.0f - 0.5f;
    }
    return audio;
}

} // namespace

KEEL_TEST(render_float_wav_files_round_trip_exactly) {
    const std::string path = scratchPath("keel-render-float.wav");
    std::string error;
    const AudioFile written = sample();
    KEEL_REQUIRE(render::writeWav(path, written, WavFormat::Float32, error));
    AudioFile read;
    KEEL_REQUIRE(render::readWav(path, read, error));
    KEEL_CHECK_EQ(read.sampleRate, 44100.0);
    KEEL_REQUIRE_EQ(read.numChannels(), 2u);
    KEEL_REQUIRE_EQ(read.numFrames(), 100);
    bool exact = true;
    for (std::uint32_t c = 0; c < 2; ++c) {
        for (std::int64_t f = 0; f < 100; ++f) {
            if (read.at(c, f) != written.at(c, f)) {
                exact = false;
            }
        }
    }
    KEEL_CHECK(exact);
    std::filesystem::remove(path);
}

// A product writes where its editor's dialog or drop pointed, a UTF-8 path (keel/base/path.hpp). The file
// must appear under that name, found through the file system's own (wide) name rather than read back
// through the writer's, which would agree with a code-page misreading of it.
KEEL_TEST(render_wav_writes_to_a_utf8_path_outside_ascii) {
    const std::filesystem::path target = std::filesystem::path(scratchPath("keel-render-")) += std::filesystem::path(u8"音 été.wav");
    const std::u8string utf8 = target.u8string();
    const std::string path(reinterpret_cast<const char*>(utf8.data()), utf8.size());
    std::string error;
    KEEL_REQUIRE(render::writeWav(path, sample(), WavFormat::Float32, error));
    std::error_code ec;
    KEEL_CHECK(std::filesystem::exists(target, ec));
    AudioFile read;
    KEEL_CHECK(render::readWav(path, read, error));
    KEEL_CHECK_EQ(read.numFrames(), 100);
    std::filesystem::remove(target, ec);
}

KEEL_TEST(render_pcm16_wav_files_round_trip_within_quantisation) {
    const std::string path = scratchPath("keel-render-pcm16.wav");
    std::string error;
    const AudioFile written = sample();
    KEEL_REQUIRE(render::writeWav(path, written, WavFormat::Pcm16, error));
    AudioFile read;
    KEEL_REQUIRE(render::readWav(path, read, error));
    KEEL_REQUIRE_EQ(read.numFrames(), 100);
    float worst = 0.0f;
    for (std::uint32_t c = 0; c < 2; ++c) {
        for (std::int64_t f = 0; f < 100; ++f) {
            const float error_ = std::fabs(read.at(c, f) - written.at(c, f));
            worst = error_ > worst ? error_ : worst;
        }
    }
    KEEL_CHECK(worst <= 1.0f / 32768.0f + 1e-7f);
    std::filesystem::remove(path);
}

// 24-bit goes through audiofile's writer (keel/audiofile/writer.hpp): the file says 24 bits, and every
// sample comes back within half a step of 2^-23, which 16 bits could not meet.
KEEL_TEST(render_pcm24_wav_files_round_trip_within_half_a_step) {
    const std::string path = scratchPath("keel-render-pcm24.wav");
    std::string error;
    const AudioFile written = sample();
    KEEL_REQUIRE(render::writeWav(path, written, WavFormat::Pcm24, error));
    base::NonRealtime nrt;
    auto info = audiofile::inspectFile(nrt, path.c_str());
    KEEL_REQUIRE(info.ok());
    KEEL_CHECK_EQ(info.value().bitsPerSample, 24);
    AudioFile read;
    KEEL_REQUIRE(render::readWav(path, read, error));
    KEEL_REQUIRE_EQ(read.numFrames(), 100);
    float worst = 0.0f;
    for (std::uint32_t c = 0; c < 2; ++c) {
        for (std::int64_t f = 0; f < 100; ++f) {
            const float error_ = std::fabs(read.at(c, f) - written.at(c, f));
            worst = error_ > worst ? error_ : worst;
        }
    }
    KEEL_CHECK(worst <= 0.5f / 8388608.0f);
    std::filesystem::remove(path);
}

KEEL_TEST(render_wav_reading_rejects_missing_and_malformed_files) {
    std::string error;
    AudioFile read;
    KEEL_CHECK_FALSE(render::readWav(scratchPath("keel-render-does-not-exist.wav"), read, error));
    KEEL_CHECK(!error.empty());

    const std::string path = scratchPath("keel-render-garbage.wav");
    {
        AudioFile junk;
        junk.resize(1, 4);
        KEEL_REQUIRE(render::writeWav(path, junk, WavFormat::Float32, error));
    }
    // Overwrite the header with rubbish through the file API of the standard library.
    {
        std::filesystem::resize_file(path, 20);
    }
    KEEL_CHECK_FALSE(render::readWav(path, read, error));
    std::filesystem::remove(path);
}

KEEL_TEST(render_wav_writing_rejects_inconsistent_channel_lengths) {
    AudioFile ragged;
    ragged.channels = {std::vector<float>(10, 0.0f), std::vector<float>(9, 0.0f)};
    std::string error;
    KEEL_CHECK_FALSE(render::writeWav(scratchPath("keel-render-ragged.wav"), ragged, WavFormat::Float32, error));
    KEEL_CHECK(!error.empty());
    AudioFile empty;
    KEEL_CHECK_FALSE(render::writeWav(scratchPath("keel-render-empty.wav"), empty, WavFormat::Float32, error));
}
