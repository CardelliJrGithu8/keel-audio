#include <keel/dsp/fdn_reverb.hpp>
#include <keel/rt/denormals.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <vector>

// Measurements of the reverberator against its design (docs/ALGORITHMIC_REVERB.md): decay times by
// Schroeder backward integration of octave-band energy, echo density after Abel and Huang, the
// inter-channel correlation of the tail, and the tail length the unit reports. Every analysis
// here is double precision and independent of the unit's own arithmetic.

using namespace keel;

namespace {

using Reverb = dsp::FdnReverb;
using Settings = dsp::FdnReverbSettings;

struct Stereo {
    std::vector<float> left;
    std::vector<float> right;
};

Stereo impulseResponse(double rate, std::uint32_t lines, const Settings& settings, double seconds) {
    const base::NonRealtime nrt;
    dsp::FdnReverbConfig config;
    config.sampleRate = rate;
    config.lineCount = lines;
    config.maxFrames = 4096;
    Reverb reverb;
    Stereo output;
    if (!reverb.prepare(nrt, config)) {
        return output;
    }
    reverb.setSettings(settings);
    reverb.reset();
    const auto frames = static_cast<std::size_t>(seconds * rate);
    std::vector<float> input(frames, 0.0f);
    input[0] = 1.0f;
    output.left.assign(frames, 0.0f);
    output.right.assign(frames, 0.0f);
    for (std::size_t start = 0; start < frames; start += 4096) {
        const auto block = static_cast<std::uint32_t>(std::min<std::size_t>(4096, frames - start));
        reverb.process(input.data() + start, input.data() + start, output.left.data() + start,
                       output.right.data() + start, block);
    }
    return output;
}

// Second-order Butterworth sections by the prewarped bilinear transform of 1 / (s^2 + sqrt2 s + 1)
// and s^2 / (s^2 + sqrt2 s + 1). Two high-passes at fc / sqrt2 and two low-passes at fc * sqrt2
// make an octave band.
struct Section {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    double z1 = 0.0, z2 = 0.0;
    double tick(double x) {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

Section butterworth(double hz, double rate, bool highpass) {
    const double k = std::tan(std::numbers::pi * hz / rate);
    const double norm = 1.0 / (1.0 + std::numbers::sqrt2 * k + k * k);
    Section s;
    s.b0 = highpass ? norm : k * k * norm;
    s.b1 = highpass ? -2.0 * norm : 2.0 * k * k * norm;
    s.b2 = s.b0;
    s.a1 = 2.0 * (k * k - 1.0) * norm;
    s.a2 = (1.0 - std::numbers::sqrt2 * k + k * k) * norm;
    return s;
}

std::vector<double> octaveBand(const std::vector<float>& signal, double rate, double center) {
    Section h1 = butterworth(center / std::numbers::sqrt2, rate, true);
    Section h2 = h1;
    Section l1 = butterworth(center * std::numbers::sqrt2, rate, false);
    Section l2 = l1;
    std::vector<double> band(signal.size());
    for (std::size_t i = 0; i < signal.size(); ++i) {
        band[i] = l2.tick(l1.tick(h2.tick(h1.tick(static_cast<double>(signal[i])))));
    }
    return band;
}

// T60 from the band's energy decay curve (Schroeder backward integration), by a least-squares line
// through the curve between -5 and -35 dB (the T30 range) extrapolated to 60 dB.
double bandT60(const std::vector<float>& signal, double rate, double center) {
    const std::vector<double> band = octaveBand(signal, rate, center);
    std::vector<double> curve(band.size());
    double sum = 0.0;
    for (std::size_t i = band.size(); i-- > 0;) {
        sum += band[i] * band[i];
        curve[i] = sum;
    }
    const double total = curve[0];
    std::size_t begin = 0;
    while (begin < curve.size() && 10.0 * std::log10(curve[begin] / total) > -5.0) {
        ++begin;
    }
    std::size_t end = begin;
    while (end < curve.size() && 10.0 * std::log10(curve[end] / total) > -35.0) {
        ++end;
    }
    if (end >= curve.size() || end - begin < 16) {
        return 0.0;
    }
    double st = 0.0, sd = 0.0, stt = 0.0, std2 = 0.0;
    const auto count = static_cast<double>(end - begin);
    for (std::size_t i = begin; i < end; ++i) {
        const double t = static_cast<double>(i) / rate;
        const double d = 10.0 * std::log10(curve[i] / total);
        st += t;
        sd += d;
        stt += t * t;
        std2 += t * d;
    }
    const double slope = (count * std2 - st * sd) / (count * stt - st * st);
    return -60.0 / slope;
}

// The design's prediction (Jot and Chaigne): a line of m samples attenuates by
// 20 log10 |H(f)| dB per pass, where the first-order shelf has
// |H|^2 = g0^2 (1 + v^2 k^2) / (1 + v^2 / k^2), v = tan(pi f / fs) / tan(pi fd / fs), k^2 = gHigh / gLow,
// so T60(f) = -60 m / (fs * dB(f)). Evaluated for the mean nominal line length.
double designT60(double rate, std::uint32_t lines, const Settings& s, double hz) {
    double mean = 0.0;
    for (std::uint32_t line = 0; line < lines; ++line) {
        const double where = static_cast<double>(line) / static_cast<double>(lines - 1);
        mean += static_cast<double>(s.size) * Reverb::kShortestLineSeconds *
                std::pow(Reverb::kLongestLineSeconds / Reverb::kShortestLineSeconds, where) * rate;
    }
    mean /= static_cast<double>(lines);
    const double lowDb = -60.0 * mean / (rate * static_cast<double>(s.decaySeconds));
    const double highDb = lowDb / static_cast<double>(s.highDecayRatio);
    const double k2 = std::pow(10.0, (highDb - lowDb) / 20.0);
    const double v = std::tan(std::numbers::pi * hz / rate) / std::tan(std::numbers::pi * static_cast<double>(s.dampingHz) / rate);
    const double db = lowDb + 10.0 * std::log10((1.0 + v * v * k2) / (1.0 + v * v / k2));
    return -60.0 * mean / (rate * db);
}

// The decay at one frequency, read from the energy the network holds (FdnReverb::storedEnergy(), as a
// measuring instrument): a sine at `hz` into both inputs for a second, its last 50 ms faded out, then
// silence. The lines' core is lossless - an orthogonal matrix between delays - so what the network holds
// falls only by what the shelves take at `hz`, and smoothly: none of the beating between neighbouring modes
// that one output shows, which put a sine's decay read from the output 15 % either side of the design.
// The first 50 ms after the drive, while the diffusers drain into the lines, are left out; T60 is the
// least-squares slope of 10 log10 of the energy, read every 5 ms over the next 30 dB, extrapolated to 60 dB.
double dampingT60(double rate, std::uint32_t lines, const Settings& settings, double hz) {
    const base::NonRealtime nrt;
    dsp::FdnReverbConfig config;
    config.sampleRate = rate;
    config.lineCount = lines;
    config.maxFrames = 4096;
    Reverb reverb;
    if (!reverb.prepare(nrt, config)) {
        return 0.0;
    }
    reverb.setSettings(settings);
    reverb.reset();
    const auto drive = static_cast<std::size_t>(rate);
    const auto fade = static_cast<std::size_t>(0.05 * rate);
    const auto block = static_cast<std::size_t>(std::floor(0.005 * rate + 0.5));
    const double w = 2.0 * std::numbers::pi * hz / rate;
    std::vector<float> input(block, 0.0f);
    std::vector<float> left(block, 0.0f);
    std::vector<float> right(block, 0.0f);
    std::vector<double> times;
    std::vector<double> levels;
    for (std::size_t frame = 0; frame < drive + static_cast<std::size_t>(1.5 * rate); frame += block) {
        for (std::size_t i = 0; i < block; ++i) {
            const std::size_t n = frame + i;
            const double into = n + fade < drive ? 0.0 : std::min(1.0, static_cast<double>(n + fade - drive) / static_cast<double>(fade));
            input[i] = static_cast<float>(0.5 * (1.0 + std::cos(std::numbers::pi * into)) * std::sin(w * static_cast<double>(n)));
        }
        reverb.process(input.data(), input.data(), left.data(), right.data(), static_cast<std::uint32_t>(block));
        const double after = (static_cast<double>(frame + block) - static_cast<double>(drive)) / rate;
        if (after >= 0.05) {
            times.push_back(after);
            levels.push_back(10.0 * std::log10(std::max(reverb.storedEnergy(), 1.0e-300)));
        }
    }
    std::size_t end = 0;
    while (end < levels.size() && levels[end] >= levels.front() - 30.0) {
        ++end;
    }
    if (end >= levels.size() || end < 16) {
        return 0.0;
    }
    double st = 0.0, sd = 0.0, stt = 0.0, std2 = 0.0;
    const auto count = static_cast<double>(end);
    for (std::size_t i = 0; i < end; ++i) {
        st += times[i];
        sd += levels[i];
        stt += times[i] * times[i];
        std2 += times[i] * levels[i];
    }
    return -60.0 / ((count * std2 - st * sd) / (count * stt - st * st));
}

double correlation(const std::vector<float>& a, const std::vector<float>& b, std::size_t begin, std::size_t end) {
    double ab = 0.0, aa = 0.0, bb = 0.0;
    for (std::size_t i = begin; i < end; ++i) {
        ab += static_cast<double>(a[i]) * static_cast<double>(b[i]);
        aa += static_cast<double>(a[i]) * static_cast<double>(a[i]);
        bb += static_cast<double>(b[i]) * static_cast<double>(b[i]);
    }
    return ab / std::sqrt(aa * bb);
}

// Normalized echo density (Abel and Huang 2006): within a rectangular window of `windowSeconds`
// centred on each hop (20 ms, the window of their first figure), the fraction of samples whose
// magnitude exceeds the window's standard deviation, divided by erfc(1/sqrt2), the fraction for
// Gaussian noise. 1 is noise-like, values near 0 are sparse echoes.
std::vector<double> echoDensity(const std::vector<float>& signal, double rate, double windowSeconds, std::size_t hop) {
    const auto window = static_cast<std::size_t>(windowSeconds * rate) | 1u;
    const std::size_t half = window / 2;
    const double gaussian = std::erfc(1.0 / std::numbers::sqrt2);
    std::vector<double> profile;
    for (std::size_t center = half; center + half < signal.size(); center += hop) {
        double energy = 0.0;
        for (std::size_t i = center - half; i <= center + half; ++i) {
            energy += static_cast<double>(signal[i]) * static_cast<double>(signal[i]);
        }
        const double deviation = std::sqrt(energy / static_cast<double>(window));
        std::size_t outside = 0;
        for (std::size_t i = center - half; i <= center + half; ++i) {
            outside += std::fabs(static_cast<double>(signal[i])) > deviation ? 1u : 0u;
        }
        profile.push_back(static_cast<double>(outside) / static_cast<double>(window) / gaussian);
    }
    return profile;
}

} // namespace

KEEL_TEST(dsp_fdn_reverb_low_band_t60_matches_the_decay_setting) {
    const rt::DenormalGuard denormals;
    constexpr double band = 250.0;
    std::puts("fdn low band (octave at 250 Hz): rate, lines, decay, ratio, damping, measured T60, design T60, error vs setting");
    struct Case {
        double rate;
        std::uint32_t lines;
        float decay;
        float ratio;
        float damping;
    };
    std::vector<Case> cases;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        cases.push_back({rate, 8, 0.5f, 0.5f, 4000.0f});
        cases.push_back({rate, 8, 2.0f, 0.25f, 4000.0f});
        cases.push_back({rate, 8, 8.0f, 0.5f, 6000.0f});
    }
    cases.push_back({48000.0, 16, 2.0f, 0.25f, 4000.0f});
    cases.push_back({48000.0, 16, 20.0f, 0.5f, 6000.0f});
    for (const Case& c : cases) {
        Settings settings;
        settings.decaySeconds = c.decay;
        settings.highDecayRatio = c.ratio;
        settings.dampingHz = c.damping;
        const Stereo ir = impulseResponse(c.rate, c.lines, settings, 1.6 * static_cast<double>(c.decay) + 0.5);
        KEEL_REQUIRE(!ir.left.empty());
        const double measured = bandT60(ir.left, c.rate, band);
        const double design = designT60(c.rate, c.lines, settings, band);
        const double error = measured / static_cast<double>(c.decay) - 1.0;
        std::printf("  %.0f, %u, %.2f, %.2f, %.0f, %.4f, %.4f, %+.2f %%\n", c.rate, c.lines, static_cast<double>(c.decay),
                    static_cast<double>(c.ratio), static_cast<double>(c.damping), measured, design, 100.0 * error);
        KEEL_CHECK(std::fabs(error) <= 0.10);
    }
}

KEEL_TEST(dsp_fdn_reverb_high_band_t60_follows_the_high_decay_ratio) {
    const rt::DenormalGuard denormals;
    constexpr double band = 8000.0;
    // Declared tolerance: the design's T60 varies across the octave (its edges bound it, because
    // the shelf is monotonic), and the measurement is held to +/-10 % of that range.
    std::puts("fdn high band (octave at 8 kHz): rate, lines, decay, ratio, depth, measured T60, design at 5.66 / 8 / 11.3 kHz");
    struct Case {
        double rate;
        std::uint32_t lines;
        float decay;
        float ratio;
        float depth;
    };
    const Case cases[] = {
        {44100.0, 8, 2.0f, 0.25f, 0.0f}, {48000.0, 8, 2.0f, 0.25f, 0.0f}, {96000.0, 8, 2.0f, 0.25f, 0.0f},
        {48000.0, 8, 4.0f, 0.5f, 0.0f},  {48000.0, 8, 4.0f, 0.5f, 1.0f},  {48000.0, 16, 4.0f, 0.5f, 1.0f},
        {48000.0, 8, 8.0f, 1.0f, 1.0f},
    };
    for (const Case& c : cases) {
        Settings settings;
        settings.decaySeconds = c.decay;
        settings.highDecayRatio = c.ratio;
        settings.dampingHz = 1000.0f;
        settings.modulationDepth = c.depth;
        settings.modulationHz = 1.0f;
        const Stereo ir = impulseResponse(c.rate, c.lines, settings, 1.6 * static_cast<double>(c.decay) + 0.5);
        KEEL_REQUIRE(!ir.left.empty());
        const double measured = bandT60(ir.left, c.rate, band);
        const double atLowEdge = designT60(c.rate, c.lines, settings, band / std::numbers::sqrt2);
        const double atCenter = designT60(c.rate, c.lines, settings, band);
        const double atHighEdge = designT60(c.rate, c.lines, settings, band * std::numbers::sqrt2);
        std::printf("  %.0f, %u, %.2f, %.2f, %.1f, %.4f, %.4f / %.4f / %.4f\n", c.rate, c.lines,
                    static_cast<double>(c.decay), static_cast<double>(c.ratio), static_cast<double>(c.depth), measured,
                    atLowEdge, atCenter, atHighEdge);
        KEEL_CHECK(measured >= 0.9 * std::min(atLowEdge, atHighEdge));
        KEEL_CHECK(measured <= 1.1 * std::max(atLowEdge, atHighEdge));
    }
}

KEEL_TEST(dsp_fdn_reverb_decays_at_the_mean_rate_at_its_damping_frequency_at_every_rate) {
    // dampingHz in hertz at 44.1, 48 and 96 kHz (the cross-rate rule). Each line's absorption shelf has its
    // decibel midpoint at the damping frequency (Jot and Chaigne, fdn_reverb.cpp), and every line loses the
    // same decibels per second at DC and at Nyquist, so at that frequency the whole network decays at the mean
    // of the two rates: T60 = 2 / (1 / decaySeconds + 1 / (decaySeconds x highDecayRatio)), whatever the lines'
    // lengths - 0.8 s here. The band tests above measure octaves away from the transition, where its place
    // hardly shows: a prewarp read at a rate fixed at 48 kHz was caught only by a stability test at 8 kHz.
    // Here (2026-10-07) the instrument read the design within 1.2 % in all six cases, and that fault made the
    // decay 55-58 % long at 96 kHz, where the transition moves up an octave, and 4.5-5.6 % short at
    // 44.1 kHz, where it moves 0.12 octave down - hence 3 %.
    const rt::DenormalGuard denormals;
    std::puts("fdn decay at the damping frequency: rate, damping, measured T60, expected T60, error");
    std::uint32_t failures = 0;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        for (const float damping : {2000.0f, 6000.0f}) {
            Settings settings;
            settings.decaySeconds = 2.0f;
            settings.highDecayRatio = 0.25f;
            settings.dampingHz = damping;
            settings.modulationDepth = 0.0f;
            const double low = static_cast<double>(settings.decaySeconds);
            const double high = low * static_cast<double>(settings.highDecayRatio);
            const double expected = 2.0 / (1.0 / low + 1.0 / high);
            const double measured = dampingT60(rate, 8, settings, static_cast<double>(damping));
            const double error = measured / expected - 1.0;
            const bool ok = std::fabs(error) <= 0.03;
            failures += ok ? 0u : 1u;
            std::printf("  %.0f, %.0f, %.4f, %.4f, %+.2f %%%s\n", rate, static_cast<double>(damping), measured, expected,
                        100.0 * error, ok ? "" : "  <- FAILS");
        }
    }
    KEEL_CHECK_EQ(failures, 0u);
}

KEEL_TEST(dsp_fdn_reverb_echo_density_becomes_noise_like_early) {
    const rt::DenormalGuard denormals;
    // Criterion: the first time (window centre, after the first arrival) from which the density
    // profile, averaged over 30 ms, reaches 0.9, and whose average over the following 500 ms is also
    // at least 0.9 (it stays noise-like rather than touching the level once). At 44.1, 48 and 96 kHz,
    // in milliseconds (the cross-rate rule): the hop is the nearest whole frame to 1 ms. The bound holds at
    // each rate, but the times are not compared across rates: the measure counts samples, so at 96 kHz the
    // same echoes per second are half as dense per sample (8 lines at size 1: 53 ms at 48 kHz, 94 at 96).
    std::puts("fdn echo density: rate, lines, size, diffusion, first arrival ms, dense from ms");
    struct Case {
        std::uint32_t lines;
        float size;
        float diffusion;
    };
    const Case cases[] = {{8, 1.0f, 1.0f}, {8, 1.0f, 0.0f}, {16, 1.0f, 1.0f}, {16, 1.0f, 0.0f}, {8, 0.5f, 1.0f}};
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        const auto hop = static_cast<std::size_t>(std::floor(rate / 1000.0 + 0.5));
        const auto settle = static_cast<std::size_t>(std::floor(0.01 * rate + 0.5)); // 10 ms
        std::vector<double> denseMs;
        for (const Case& c : cases) {
            Settings settings;
            settings.size = c.size;
            settings.diffusion = c.diffusion;
            const Stereo ir = impulseResponse(rate, c.lines, settings, 1.5);
            KEEL_REQUIRE(!ir.left.empty());
            const auto first = static_cast<std::size_t>(
                std::find_if(ir.left.begin(), ir.left.end(), [](float x) { return x != 0.0f; }) - ir.left.begin());
            const std::vector<double> profile = echoDensity(ir.left, rate, 0.020, hop);
            const std::size_t start = (first + settle) / hop; // window centres 10 ms after the first arrival
            double dense = -1.0;
            for (std::size_t i = start; i + 530 < profile.size(); ++i) {
                double shortMean = 0.0;
                for (std::size_t j = 0; j < 30; ++j) {
                    shortMean += profile[i + j] / 30.0;
                }
                double longMean = 0.0;
                for (std::size_t j = 30; j < 530; ++j) {
                    longMean += profile[i + j] / 500.0;
                }
                if (shortMean >= 0.9 && longMean >= 0.9) {
                    dense = static_cast<double>(i * hop + settle) / rate * 1000.0; // profile index 0 is centred at 10 ms
                    break;
                }
            }
            std::printf("  %.0f, %u, %.2f, %.1f, %.1f, %.1f\n", rate, c.lines, static_cast<double>(c.size),
                        static_cast<double>(c.diffusion), static_cast<double>(first) / rate * 1000.0, dense);
            denseMs.push_back(dense);
        }
        KEEL_CHECK(denseMs[0] > 0.0 && denseMs[0] <= 150.0);
        KEEL_CHECK(denseMs[2] > 0.0 && denseMs[2] <= 150.0);
        KEEL_CHECK(denseMs[4] > 0.0 && denseMs[4] <= 150.0);
        KEEL_CHECK(denseMs[1] < 0.0 || denseMs[1] >= denseMs[0]);
        KEEL_CHECK(denseMs[3] < 0.0 || denseMs[3] >= denseMs[2]);
    }
}

KEEL_TEST(dsp_fdn_reverb_stereo_tail_is_decorrelated_and_width_zero_is_mono) {
    const rt::DenormalGuard denormals;
    constexpr double rate = 48000.0;
    const auto begin = static_cast<std::size_t>(0.3 * rate);
    const auto end = static_cast<std::size_t>(1.3 * rate);
    std::puts("fdn stereo: lines, width, tail correlation (0.3 s to 1.3 s), expected cos(width * pi / 2)");
    for (const std::uint32_t lines : {8u, 16u}) {
        for (const float width : {1.0f, 0.5f, 0.0f}) {
            Settings settings;
            settings.width = width;
            const Stereo ir = impulseResponse(rate, lines, settings, 1.5);
            KEEL_REQUIRE(!ir.left.empty());
            const double measured = correlation(ir.left, ir.right, begin, end);
            const double expected = std::cos(static_cast<double>(width) * std::numbers::pi / 2.0);
            std::printf("  %u, %.1f, %+.4f, %.4f\n", lines, static_cast<double>(width), measured, expected);
            if (width == 1.0f) {
                KEEL_CHECK(std::fabs(measured) <= 0.1);
            } else if (width == 0.0f) {
                KEEL_CHECK(ir.left == ir.right);
            } else {
                KEEL_CHECK(std::fabs(measured - expected) <= 0.1);
            }
        }
    }
}

KEEL_TEST(dsp_fdn_reverb_tail_seconds_covers_a_ninety_decibel_decay) {
    const rt::DenormalGuard denormals;
    const base::NonRealtime nrt;
    // At 44.1, 48 and 96 kHz, in seconds (the cross-rate rule): the 50 ms window that starts tailSeconds()
    // after the impulse holds at least 90 dB less energy than the loudest 50 ms window before it.
    std::puts("fdn tail: rate, decay, diffusion, tailSeconds, level of the 50 ms window there relative to the loudest window");
    struct Case {
        float decay;
        float diffusion;
        float preDelay;
    };
    const Case cases[] = {{0.2f, 1.0f, 0.0f}, {2.0f, 0.7f, 0.1f}, {6.0f, 0.0f, 0.0f}};
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        for (const Case& c : cases) {
            Settings settings;
            settings.decaySeconds = c.decay;
            settings.diffusion = c.diffusion;
            settings.preDelaySeconds = c.preDelay;
            dsp::FdnReverbConfig config;
            config.sampleRate = rate;
            Reverb probe;
            KEEL_REQUIRE(probe.prepare(nrt, config));
            probe.setSettings(settings);
            probe.reset();
            const double tail = probe.tailSeconds();
            const Stereo ir = impulseResponse(rate, 8, settings, tail + 0.2);
            KEEL_REQUIRE(!ir.left.empty());
            const auto window = static_cast<std::size_t>(std::floor(0.05 * rate + 0.5));
            double loudest = 0.0;
            for (std::size_t start = 0; start + window <= ir.left.size(); start += window) {
                double energy = 0.0;
                for (std::size_t i = start; i < start + window; ++i) {
                    energy += static_cast<double>(ir.left[i]) * static_cast<double>(ir.left[i]);
                }
                loudest = std::max(loudest, energy);
            }
            const auto at = static_cast<std::size_t>(tail * rate);
            double energy = 0.0;
            for (std::size_t i = at; i < at + window; ++i) {
                energy += static_cast<double>(ir.left[i]) * static_cast<double>(ir.left[i]);
            }
            const double level = 10.0 * std::log10(std::max(energy, 1.0e-300) / loudest);
            std::printf("  %.0f, %.2f, %.1f, %.3f, %.1f dB\n", rate, static_cast<double>(c.decay),
                        static_cast<double>(c.diffusion), tail, level);
            KEEL_CHECK(level <= -90.0);
        }
    }
}
