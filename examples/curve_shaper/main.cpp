#include <keel/audiofile/wave_stream.hpp>
#include <keel/render/audio_file.hpp>

#include "shaping_path.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

// keel-curve-shaper renders a WAVE file through a user-defined transfer curve, linear or C1 cubic,
// at 1x, 2x or 4x with first-order antialiasing or memoryless shaping. It consumes the public
// dsp::PiecewiseCurve, dsp::CubicCurve and dsp::AdaaWaveshaper from an installed SDK; ShapingPath
// is this example's experimental composition, not framework API (docs/OVERSAMPLED_WAVESHAPING.md).

namespace {
template <class T>
bool number(const char* text, T& value) {
    const auto result = std::from_chars(text, text + std::strlen(text), value);
    return result.ec == std::errc{} && *result.ptr == '\0';
}
int fail(const char* message) {
    std::fprintf(stderr, "%s\n", message);
    return 4;
}
bool space(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}
template <class Curve>
bool loadCurve(const keel::base::NonRealtime& nrt, const char* path, Curve& curve) {
    keel::base::File file;
    if (!file.open(nrt, path, keel::base::File::Mode::Read)) {
        return false;
    }
    std::array<std::byte, 4097> bytes{};
    const auto read = file.read(bytes);
    if (!read || read.value() == 0 || read.value() > 4096) {
        return false;
    }
    const char* at = reinterpret_cast<const char*>(bytes.data());
    const char* end = at + read.value();
    std::array<keel::dsp::CurvePoint, 64> points{};
    uint32_t count = 0;
    while (at < end) {
        while (at < end && space(*at)) {
            ++at;
        }
        if (at == end) {
            break;
        }
        if (count == points.size()) {
            return false;
        }
        double values[2]{};
        for (auto& value : values) {
            while (at < end && space(*at)) {
                ++at;
            }
            const auto parsed = std::from_chars(at, end, value);
            if (parsed.ec != std::errc{} || (parsed.ptr < end && !space(*parsed.ptr))) {
                return false;
            }
            at = parsed.ptr;
        }
        points[count++] = {values[0], values[1]};
    }
    return curve.prepare(nrt, {points.data(), count}).ok();
}
template <class Curve>
int render(char** argv, double drive, uint32_t block, uint32_t factor, bool antialias) {
    keel::base::NonRealtime nrt;
    Curve curve;
    if (!loadCurve(nrt, argv[3], curve)) {
        return fail("invalid curve: bounded whitespace-separated input/output pairs required");
    }
    keel::audiofile::WaveReader reader;
    keel::audiofile::WaveReadLimits limits;
    limits.maxChannels = 2;
    limits.maxReadFrames = 4096;
    const auto opened = reader.open(nrt, argv[1], limits);
    if (!opened) {
        return fail(opened.error().message);
    }
    const auto info = reader.info();
    if (info.frames == 0 || info.sampleRate < 8000 || info.sampleRate > 192000 ||
        info.frames * info.channels * sizeof(float) > (256ull << 20)) {
        return fail("input must be nonempty mono/stereo 8..192 kHz; output budget is 256 MiB");
    }
    keel::audio::Buffer<float> input(nrt, info.channels, 4096);
    if (!input.valid()) {
        return fail("input allocation failed");
    }
    keel::render::AudioFile output;
    output.sampleRate = info.sampleRate;
    output.resize(info.channels, static_cast<int64_t>(info.frames));
    keel::examples::ShapingPath<Curve> path;
    if (!path.prepare(nrt, curve, info.channels, factor, block, antialias)) {
        return fail("shaping path preparation failed");
    }
    for (uint64_t first = 0; first < info.frames;) {
        const auto count = static_cast<uint32_t>(std::min<uint64_t>(block, info.frames - first));
        const auto read = reader.read(nrt, first, input.view(count));
        if (!read || read.value() != count) {
            return fail("incomplete source read");
        }
        for (uint32_t c = 0; c < info.channels; ++c) {
            if (!path.process(c, input.channelPointers()[c], output.channels[c].data() + first, count, drive)) {
                return fail("source must be finite; oversampled source magnitude must be <=64");
            }
        }
        first += count;
    }
    std::string message;
    if (!keel::render::writeWav(argv[2], output, keel::render::WavFormat::Float32, message)) {
        return fail(message.c_str());
    }
    std::printf("Rendered %llu frames at %.0f Hz using %u curve points, drive %.6g, %zu curve bytes, %ux %s, "
                "nominal delay %.6f samples\n",
                static_cast<unsigned long long>(info.frames), info.sampleRate, curve.pointCount(), drive,
                sizeof(curve), factor, antialias ? "ADAA" : "memoryless", path.nominalDelaySamples());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    double drive = 1;
    uint32_t block = 512, factor = 1;
    if (argc < 4 || argc > 9 ||
        (argc >= 5 && (!number(argv[4], drive) || !std::isfinite(drive) || drive < 0 || drive > 64)) ||
        (argc >= 6 && (!number(argv[5], block) || block == 0 || block > 4096)) ||
        (argc >= 7 && std::strcmp(argv[6], "linear") != 0 && std::strcmp(argv[6], "cubic") != 0) ||
        (argc >= 8 && (!number(argv[7], factor) || !keel::dsp::Oversampler::validFactor(factor) || factor > 4)) ||
        (argc >= 9 && std::strcmp(argv[8], "adaa") != 0 && std::strcmp(argv[8], "memoryless") != 0)) {
        std::fprintf(stderr, "usage: keel-curve-shaper INPUT.wav NEW-OUTPUT.wav CURVE.txt [drive:0..64] "
                             "[block:1..4096] [linear|cubic] [factor:1|2|4] [adaa|memoryless]\n");
        return 2;
    }
    std::error_code error;
    if (std::filesystem::exists(argv[2], error) || error) {
        std::fprintf(stderr, "output must be a new file\n");
        return 3;
    }
    const bool antialias = argc < 9 || std::strcmp(argv[8], "adaa") == 0;
    return argc >= 7 && std::strcmp(argv[6], "cubic") == 0
               ? render<keel::dsp::CubicCurve>(argv, drive, block, factor, antialias)
               : render<keel::dsp::PiecewiseCurve>(argv, drive, block, factor, antialias);
}
