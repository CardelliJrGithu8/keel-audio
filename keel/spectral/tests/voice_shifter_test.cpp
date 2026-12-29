// The sampler voice's pitch shifter (keel/spectral/voice_shifter.hpp). The first eight cases came with it
// from Spectral Scrambler at 5479559d (tests/engine/voice_shifter_test.cpp and the VoiceShifter case of
// rt_safety_test.cpp), which held the JUCE version's SmokeTest sections 23 and 24: the pitch moves and the
// speed does not, at both analysis lengths, what each length buys and costs, and the audio-thread calls
// under the realtime guard. Their signals and measurements are the product's, so each prints the number the
// product's own test prints. The last two hold the header's contract: a seek is a fresh start, and voices
// may take turns on one context. Every measurement prints its value before its check.

#include <keel/audio/buffer.hpp>
#include <keel/base/roles.hpp>
#include <keel/dsp/fft.hpp>
#include <keel/spectral/voice_shifter.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <numbers>
#include <utility>
#include <vector>

using keel::base::NonRealtime;
using keel::spectral::ShifterContext;
using keel::spectral::VoiceShifter;

namespace {

using Audio = keel::audio::Buffer<float>;

constexpr double kPi = std::numbers::pi;
constexpr double kRate = 44100.0; // the JUCE smoke test's rate

/// An owning buffer of `channels` x `frames`, filled by fn(channel, frame).
template <class Fn>
Audio makeAudio(std::uint32_t channels, int frames, Fn&& fn) {
    const NonRealtime nrt;
    Audio audio(nrt, channels, static_cast<std::uint32_t>(frames));
    for (std::uint32_t c = 0; c < channels; ++c) {
        float* d = audio.view().data(c);
        for (int n = 0; n < frames; ++n) {
            d[n] = fn(static_cast<int>(c), n);
        }
    }
    return audio;
}

/// The smoke test's source: 220 Hz and 660 Hz, a 2 Hz swell, the upper partial offset in phase per channel.
Audio makeTestSignal(double sr, double seconds) {
    const auto len = static_cast<int>(seconds * sr);
    return makeAudio(2, len, [sr](int ch, int n) {
        const double t = n / sr;
        const double envelope = 0.55 + 0.45 * std::sin(2.0 * kPi * 2.0 * t);
        return static_cast<float>(envelope * (0.4 * std::sin(2.0 * kPi * 220.0 * t) +
                                              0.25 * std::sin(2.0 * kPi * 660.0 * t + ch * 0.7)));
    });
}

Audio makeSine(double sr, double seconds, double hz, double amplitude) {
    return makeAudio(1, static_cast<int>(seconds * sr), [=](int, int n) {
        return static_cast<float>(amplitude * std::sin(2.0 * kPi * hz * n / sr));
    });
}

/// A deterministic noise source for test signals, uniform in [-1, 1).
struct Noise {
    std::uint32_t state;
    float next() noexcept {
        state = state * 1664525u + 1013904223u;
        return static_cast<float>(state >> 8) * 0x1p-23f - 1.0f;
    }
};

int frames(const Audio& a) noexcept { return static_cast<int>(a.capacity()); }
int channels(const Audio& a) noexcept { return static_cast<int>(a.numChannels()); }
const float* data(const Audio& a, int ch) noexcept { return a.constView().data(static_cast<std::uint32_t>(ch)); }

bool allFinite(const Audio& a) {
    for (int c = 0; c < channels(a); ++c) {
        for (int n = 0; n < frames(a); ++n) {
            if (!std::isfinite(data(a, c)[n])) {
                return false;
            }
        }
    }
    return true;
}

/// RMS of channel `ch` over [start, start + count).
float rms(const Audio& a, int ch, int start, int count) {
    double sum = 0.0;
    for (int n = start; n < start + count; ++n) {
        sum += static_cast<double>(data(a, ch)[n]) * static_cast<double>(data(a, ch)[n]);
    }
    return count > 0 ? static_cast<float>(std::sqrt(sum / count)) : 0.0f;
}

/// Magnitudes of an 8192-point Hann-windowed spectrum of channel 0 from frame `start` (bins 0..4095).
std::vector<float> analysisMagnitudes(const Audio& b, int start) {
    constexpr int anSize = 1 << 13;
    constexpr float kTwoPiF = 2.0f * std::numbers::pi_v<float>;
    const NonRealtime nrt;
    keel::dsp::RealFft fft(nrt, anSize);
    std::vector<float> buf(anSize, 0.0f);
    for (int n = 0; n < anSize; ++n) {
        const float w = 0.5f - 0.5f * std::cos(kTwoPiF * static_cast<float>(n) / anSize);
        buf[static_cast<std::size_t>(n)] = data(b, 0)[start + n] * w;
    }
    std::vector<keel::dsp::Complex> bins(fft.bins());
    fft.forward(buf, bins);
    std::vector<float> mag(anSize / 2);
    for (std::size_t k = 0; k < mag.size(); ++k) {
        mag[k] = std::sqrt(bins[k].re * bins[k].re + bins[k].im * bins[k].im);
    }
    return mag;
}

/// Audible tones of channel 0: peaks above relDb (relative to the strongest) in an 8192-point spectrum of the
/// buffer's middle, refined by a parabola on log magnitude, strongest first. Pairs of (magnitude, Hz).
std::vector<std::pair<float, double>> refinedPeaks(const Audio& b, double sr, double relDb) {
    constexpr int anSize = 1 << 13;
    const std::vector<float> mag = analysisMagnitudes(b, frames(b) / 2 - anSize / 2);
    const float top = *std::max_element(mag.begin(), mag.end());
    const float thr = top * static_cast<float>(std::pow(10.0, relDb / 20.0));
    std::vector<std::pair<float, double>> out;
    for (std::size_t k = 2; k + 1 < mag.size(); ++k) {
        if (mag[k] >= thr && mag[k] > mag[k - 1] && mag[k] >= mag[k + 1]) {
            const double l0 = std::log(static_cast<double>(mag[k - 1]) + 1.0e-12);
            const double l1 = std::log(static_cast<double>(mag[k]) + 1.0e-12);
            const double l2 = std::log(static_cast<double>(mag[k + 1]) + 1.0e-12);
            const double den = l0 - 2.0 * l1 + l2;
            const double d = std::abs(den) > 1.0e-12 ? std::clamp(0.5 * (l0 - l2) / den, -0.5, 0.5) : 0.0;
            out.emplace_back(mag[k], (static_cast<double>(k) + d) * sr / anSize);
        }
    }
    std::sort(out.begin(), out.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
    return out;
}

/// Amplitude-modulation depth of a supposedly steady tone (channel 0): 12 ms RMS windows (2.6 cycles at
/// 220 Hz, so a perfect tone reads under 0.06) over the middle half second, (max - min) / mean. Beating
/// overlaps and an incoherent phase progression both show up here.
float amDepth(const Audio& b, double sr) {
    const auto win = static_cast<int>(0.012 * sr);
    const int mid = frames(b) / 2;
    const int span = std::min(mid, static_cast<int>(0.25 * sr));
    float mn = 1.0e9f;
    float mx = 0.0f;
    float sum = 0.0f;
    int count = 0;
    for (int p = mid - span; p + win <= mid + span && p + win <= frames(b); p += win) {
        const float r = rms(b, 0, p, win);
        mn = std::min(mn, r);
        mx = std::max(mx, r);
        sum += r;
        ++count;
    }
    return count > 0 ? (mx - mn) / (sum / static_cast<float>(count)) : 0.0f;
}

void report(const char* what, double value) { std::printf("      %s: %.6g\n", what, value); }

struct Contexts {
    ShifterContext smooth;
    ShifterContext sharp;
    Contexts() {
        const NonRealtime nrt;
        smooth.configure(nrt, kRate, ShifterContext::kMaxFftOrder); // 2048
        sharp.configure(nrt, kRate, ShifterContext::kMinFftOrder);  // 1024
    }
};

Contexts& contexts() {
    static Contexts c;
    return c;
}

/// Exactly as many output samples as the source has: a plain resampler at ratio 2 would have run out halfway.
Audio shift(ShifterContext& ctx, const Audio& in, double ratio, bool formants) {
    const NonRealtime nrt;
    VoiceShifter vs;
    vs.configure(nrt, 1);
    vs.start(ctx, in.constView(), 1, 0.0, 1.0, ratio, formants);
    float fr[2] = {0.0f, 0.0f};
    return makeAudio(1, frames(in), [&](int, int) {
        vs.pullFrame(fr);
        return fr[0];
    });
}

const Audio& tone220() {
    static const Audio tone = makeSine(kRate, 2.0, 220.0, 0.5);
    return tone;
}

/// A harmonic series on 220 Hz shaped by one fixed resonance at 1500 Hz: a plain octave up carries the
/// resonance to ~3000 Hz, formant mode leaves it near 1500 Hz.
const Audio& resonant220() {
    static const Audio voiced = makeAudio(1, frames(tone220()), [](int, int n) {
        const double t = n / kRate;
        double acc = 0.0;
        for (int h = 1; h <= 20; ++h) {
            const double f = 220.0 * h;
            acc += (std::exp(-std::pow((f - 1500.0) / 600.0, 2.0)) / h) * std::sin(2.0 * kPi * f * t);
        }
        return static_cast<float>(0.35 * acc);
    });
    return voiced;
}

/// The frequency of the loudest tone in the middle of channel 0.
double loudestHz(const Audio& b) {
    const auto p = refinedPeaks(b, kRate, -60.0);
    return p.empty() ? 0.0 : p[0].second;
}

/// How many of the floats differ in their bits (so -0 against +0 counts, and a NaN never matches itself).
int bitsDiffer(const std::vector<float>& a, const std::vector<float>& b) {
    int differing = 0;
    for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
        if (std::bit_cast<std::uint32_t>(a[i]) != std::bit_cast<std::uint32_t>(b[i])) {
            ++differing;
        }
    }
    return differing + static_cast<int>(std::max(a.size(), b.size()) - std::min(a.size(), b.size()));
}

double rmsOf(const std::vector<float>& a) {
    double sum = 0.0;
    for (const float v : a) {
        sum += static_cast<double>(v) * static_cast<double>(v);
    }
    return a.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(a.size()));
}

} // namespace

KEEL_TEST(spectral_voice_shifter_moves_the_pitch_and_not_the_speed) {
    struct Case {
        double ratio;
        double expectHz;
    };
    constexpr Case cases[] = {{2.0, 440.0}, {0.5, 110.0}, {1.4983070768767, 329.63}};
    const int len = frames(tone220());
    for (ShifterContext* window : {&contexts().smooth, &contexts().sharp}) {
        for (const Case& c : cases) {
            const Audio out = shift(*window, tone220(), c.ratio, false);
            const auto pk = refinedPeaks(out, kRate, -20.0);
            KEEL_REQUIRE(!pk.empty());
            const double cents = 1200.0 * std::log2(pk[0].second / c.expectHz);
            report("cents off the target", cents);
            KEEL_CHECK_EQ(pk.size(), std::size_t{1});
            KEEL_CHECK(std::abs(cents) < 15.0);
            // Still sounding at the end, at the level it had in the middle. Resampling up would be silent.
            const float mid = rms(out, 0, len / 2 - 2000, 4000);
            const float last = rms(out, 0, len - 6000, 4000);
            report("end RMS against middle", static_cast<double>(last / mid));
            KEEL_CHECK(last > 0.5f * mid);
            const float am = amDepth(out, kRate);
            report("AM depth", static_cast<double>(am));
            KEEL_CHECK(am < 0.20f);
        }
    }
}

KEEL_TEST(spectral_voice_shifter_adds_no_onset_delay) {
    // Priming reads three hops ahead, and the hop follows the window length, so this holds for both.
    const int len = frames(tone220());
    for (ShifterContext* window : {&contexts().smooth, &contexts().sharp}) {
        const Audio out = shift(*window, tone220(), 2.0, false);
        const float onset = rms(out, 0, 0, static_cast<int>(0.010 * kRate));
        const float mid = rms(out, 0, len / 2 - 2000, 4000);
        report("first 10 ms RMS against middle", static_cast<double>(onset / mid));
        KEEL_CHECK(onset > 0.4f * mid);
    }
}

KEEL_TEST(spectral_voice_shifter_ratio_one_is_transparent) {
    // So a keyboard's untransposed key sounds like the source rather than a processed version of it.
    for (ShifterContext* window : {&contexts().smooth, &contexts().sharp}) {
        const auto pk = refinedPeaks(shift(*window, tone220(), 1.0, false), kRate, -20.0);
        KEEL_REQUIRE(!pk.empty());
        report("ratio 1, Hz", pk[0].second);
        KEEL_CHECK_EQ(pk.size(), std::size_t{1});
        KEEL_CHECK(std::abs(pk[0].second - 220.0) < 2.0);
    }
}

KEEL_TEST(spectral_voice_shifter_reads_a_source_at_another_rate_between_its_samples) {
    // Both products play recordings made at another rate: a 48 kHz sample on a 44.1 kHz voice steps
    // 48000 / 44100 source frames per output sample and reads between the source's samples. At ratio 1
    // the vocoder passes every bin through, so the output is the source read at those positions. A read
    // that snapped to a sample instead of interpolating shows here as a residual, and no other case sees
    // it: they all read whole samples at step 1. Added by the framework session, which removed the
    // interpolation and watched all ten cases above and below pass.
    constexpr double kSourceRate = 48000.0;
    constexpr double kHz = 440.0;
    constexpr double kStart = 0.37;
    const double step = kSourceRate / kRate;
    const Audio source = makeSine(kSourceRate, 2.0, kHz, 0.5);
    const auto outFrames = static_cast<int>(1.5 * kRate);
    for (ShifterContext* window : {&contexts().smooth, &contexts().sharp}) {
        const NonRealtime nrt;
        VoiceShifter vs;
        vs.configure(nrt, 1);
        vs.start(*window, source.constView(), 1, kStart, step, 1.0, false);
        float fr[2] = {0.0f, 0.0f};
        const Audio out = makeAudio(1, outFrames, [&](int, int) {
            vs.pullFrame(fr);
            return fr[0];
        });
        double signal = 0.0;
        double residual = 0.0;
        for (int n = 2048; n < outFrames - 2048; ++n) {
            const double position = kStart + static_cast<double>(n) * step;
            const double expected = 0.5 * std::sin(2.0 * kPi * kHz * position / kSourceRate);
            const double got = static_cast<double>(data(out, 0)[n]);
            signal += expected * expected;
            residual += (got - expected) * (got - expected);
        }
        const double residualDb = 10.0 * std::log10(residual / signal);
        report("residual against the source read between its samples, dB", residualDb);
        KEEL_CHECK(residualDb < -50.0);
        const auto pk = refinedPeaks(out, kRate, -20.0);
        KEEL_REQUIRE(!pk.empty());
        const double cents = 1200.0 * std::log2(pk[0].second / kHz);
        report("cents off 440 Hz at the output rate", cents);
        KEEL_CHECK(std::abs(cents) < 5.0);
    }
}

KEEL_TEST(spectral_voice_shifter_formant_mode_shifts_and_keeps_the_resonance) {
    const Audio formantShifted = shift(contexts().smooth, tone220(), 2.0, true);
    const auto pk = refinedPeaks(formantShifted, kRate, -20.0);
    KEEL_REQUIRE(!pk.empty());
    report("formant mode, Hz", pk[0].second);
    KEEL_CHECK(allFinite(formantShifted));
    KEEL_CHECK(std::abs(pk[0].second - 440.0) < 6.0);

    // A harmonic series shaped by a fixed resonance at 1500 Hz: a plain octave up carries the resonance to
    // ~3000 Hz; formant mode leaves it near 1500 Hz.
    const Audio& voiced = resonant220();
    const double origHz = loudestHz(voiced);
    const double plainHz = loudestHz(shift(contexts().smooth, voiced, 2.0, false));
    const double formHz = loudestHz(shift(contexts().smooth, voiced, 2.0, true));
    report("resonance of the source, Hz", origHz);
    report("after a plain shift, Hz", plainHz);
    report("after a formant shift, Hz", formHz);
    KEEL_CHECK(origHz > 1000.0 && origHz < 2100.0);
    KEEL_CHECK(plainHz > 1.6 * origHz);
    KEEL_CHECK(std::abs(formHz - origHz) < 0.35 * origHz);
}

KEEL_TEST(spectral_voice_shifter_sharp_smears_attacks_less_than_smooth) {
    // Pre-echo: the energy that leaks into the quiet moment BEFORE a hit. It is a property of the analysis
    // window - a hit's energy is spread across the whole of it - so halving the window roughly halves it.
    Noise noise{1234u};
    const Audio hits = makeAudio(1, static_cast<int>(2.0 * kRate), [&](int, int n) {
        const double t = n / kRate;
        const double env = std::exp(-std::fmod(t, 0.25) / 0.06);
        return static_cast<float>(0.6 * env * (0.7 * std::sin(2.0 * kPi * 180.0 * t) + 0.3 * static_cast<double>(noise.next())));
    });
    const auto preEcho = [](const Audio& b) {
        double pre = 0.0;
        double post = 0.0;
        for (int k = 1; k < 8; ++k) { // skip the first hit: nothing precedes it
            const auto hit = static_cast<int>(k * 0.25 * kRate);
            const int a0 = hit - static_cast<int>(0.025 * kRate);
            const int a1 = hit - static_cast<int>(0.003 * kRate);
            const int b0 = hit + static_cast<int>(0.002 * kRate);
            const int b1 = hit + static_cast<int>(0.020 * kRate);
            if (a0 < 0 || b1 >= frames(b)) {
                continue;
            }
            for (int n = a0; n < a1; ++n) {
                pre += static_cast<double>(data(b, 0)[n]) * static_cast<double>(data(b, 0)[n]);
            }
            for (int n = b0; n < b1; ++n) {
                post += static_cast<double>(data(b, 0)[n]) * static_cast<double>(data(b, 0)[n]);
            }
        }
        return post > 0.0 ? pre / post : 1.0;
    };
    const double source = preEcho(hits);
    const double smooth = preEcho(shift(contexts().smooth, hits, 1.5, false)) / std::max(1.0e-9, source);
    const double sharp = preEcho(shift(contexts().sharp, hits, 1.5, false)) / std::max(1.0e-9, source);
    report("Smooth pre-echo, x the source", smooth);
    report("Sharp pre-echo, x the source", sharp);
    KEEL_CHECK(smooth < 25.0);
    KEEL_CHECK(sharp < smooth);
}

KEEL_TEST(spectral_voice_shifter_sharp_costs_bass_tuning) {
    // A partial has to sit on enough bins for the parabola to find its true position. A Sharp bin is twice as
    // wide, so a low E is barely a bin up from DC; Smooth still resolves it.
    const double fifth = 1.4983070768767;
    const auto centsErr = [&](ShifterContext& window, double hz) {
        const auto pk = refinedPeaks(shift(window, makeSine(kRate, 2.0, hz, 0.5), fifth, false), kRate, -20.0);
        return pk.empty() ? 9999.0 : 1200.0 * std::log2(pk[0].second / (hz * fifth));
    };
    const double smoothLow = centsErr(contexts().smooth, 41.2);
    const double sharpLow = centsErr(contexts().sharp, 41.2);
    const double sharpMid = centsErr(contexts().sharp, 220.0);
    report("41.2 Hz up a fifth, Smooth, cents", smoothLow);
    report("41.2 Hz up a fifth, Sharp, cents", sharpLow);
    report("220 Hz up a fifth, Sharp, cents", sharpMid);
    KEEL_CHECK(std::abs(smoothLow) < 10.0);
    KEEL_CHECK(std::abs(sharpLow) > 4.0 * std::abs(smoothLow) && std::abs(sharpLow) > 30.0);
    KEEL_CHECK(std::abs(sharpMid) < 5.0);
}

KEEL_TEST(spectral_voice_shifter_sharp_costs_close_partials) {
    // A Hann lobe is four bins wide, so two partials need about that much separation to be seen as two: ~94 Hz
    // under Smooth, ~188 Hz under Sharp. 220 + 300 Hz sits between.
    const Audio pair = makeAudio(1, static_cast<int>(2.0 * kRate), [](int, int n) {
        const double t = n / kRate;
        return static_cast<float>(0.35 * std::sin(2.0 * kPi * 220.0 * t) + 0.35 * std::sin(2.0 * kPi * 300.0 * t));
    });
    const auto twoToneError = [&](ShifterContext& window) {
        auto pk = refinedPeaks(shift(window, pair, 2.0, false), kRate, -20.0);
        if (pk.size() > 2) {
            pk.resize(2); // the two dominant tones
        }
        std::sort(pk.begin(), pk.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
        if (pk.size() < 2) {
            return 9999.0; // the pair did not survive as two tones
        }
        return std::max(std::abs(pk[0].second - 440.0), std::abs(pk[1].second - 600.0));
    };
    const double smoothErr = twoToneError(contexts().smooth);
    const double sharpErr = twoToneError(contexts().sharp);
    report("220+300 Hz an octave up, Smooth worst error, Hz", smoothErr);
    report("220+300 Hz an octave up, Sharp worst error, Hz", sharpErr);
    KEEL_CHECK(smoothErr < 10.0);
    KEEL_CHECK(sharpErr > 10.0 * smoothErr);
}

KEEL_TEST(spectral_voice_shifter_is_realtime_safe) {
    // start, seek and pullFrame under the RT guard (docs/REALTIME_SAFETY.md): no allocation, lock or file access
    // once configured. The allocation interposition exists only in the Guarded configuration, so this proves the
    // property on the Guarded legs; elsewhere it runs the same code unguarded. On clang-cl, KEEL_RT makes the
    // compiler check the same calls statically.
    const Audio src = makeTestSignal(48000.0, 1.0);
    const NonRealtime nrt;
    ShifterContext smooth;
    ShifterContext sharp;
    smooth.configure(nrt, 48000.0, ShifterContext::kMaxFftOrder);
    sharp.configure(nrt, 48000.0, ShifterContext::kMinFftOrder);
    VoiceShifter voice;
    voice.configure(nrt, 2);
    float frame[2] = {};
    float sum = 0.0f;

    ShifterContext* const windows[2] = {&smooth, &sharp};
    const auto work = [&]() noexcept {
        for (ShifterContext* window : windows) {
            for (int formants = 0; formants < 2; ++formants) {
                voice.start(*window, src.constView(), 2, 1000.0, 48000.0 / 44100.0, 1.25, formants != 0);
                for (int n = 0; n < 4000; ++n) {
                    voice.pullFrame(frame);
                    sum += frame[0];
                }
                voice.seek(0.0); // a looping voice wrapping back to the start
                for (int n = 0; n < 2000; ++n) {
                    voice.pullFrame(frame);
                    sum += frame[1];
                }
            }
        }
    };
    report("allocation interposition compiled in (1 = Guarded)",
           keel::testing::RealtimeProbe::allocationDetectionAvailable() ? 1.0 : 0.0);
    KEEL_CHECK_REALTIME_SAFE("VoiceShifter start, seek and pull at both windows", work);
    KEEL_CHECK(std::isfinite(sum));
}

KEEL_TEST(spectral_voice_shifter_seek_is_a_fresh_start) {
    // seek re-primes the note at a new position with the note's own settings, so what follows is what a voice
    // started there plays, sample for sample, whatever this voice played before. A looping voice relies on it at
    // every wrap. Two channels, both windows, formants off and on; the seek lands mid-hop.
    const Audio src = makeTestSignal(kRate, 1.0);
    const NonRealtime nrt;
    constexpr int kCompare = 6000;
    constexpr double kSeekTo = 12345.5;
    for (ShifterContext* window : {&contexts().smooth, &contexts().sharp}) {
        for (int formants = 0; formants < 2; ++formants) {
            VoiceShifter played;
            VoiceShifter fresh;
            played.configure(nrt, 2);
            fresh.configure(nrt, 2);
            std::vector<float> seeked(2 * kCompare);
            std::vector<float> started(2 * kCompare);
            played.start(*window, src.constView(), 2, 300.0, 0.9, 1.35, formants != 0);
            float discard[2] = {};
            for (int n = 0; n < 3001; ++n) {
                played.pullFrame(discard);
            }
            played.seek(kSeekTo);
            fresh.start(*window, src.constView(), 2, kSeekTo, 0.9, 1.35, formants != 0);
            for (int n = 0; n < kCompare; ++n) {
                played.pullFrame(&seeked[2 * static_cast<std::size_t>(n)]);
                fresh.pullFrame(&started[2 * static_cast<std::size_t>(n)]);
            }
            const int differing = bitsDiffer(seeked, started);
            report("samples compared", static_cast<double>(seeked.size()));
            report("samples that differ from a fresh start", differing);
            report("RMS after the seek", rmsOf(seeked));
            KEEL_CHECK_EQ(differing, 0);
            KEEL_CHECK(rmsOf(seeked) > 0.01);
        }
    }
}

KEEL_TEST(spectral_voice_shifter_voices_take_turns_on_one_context) {
    // A ShifterContext is scratch that no call leaves anything in, so voices sharing one may take turns in any
    // order - here one output sample each - and each plays exactly what it plays alone on the same context.
    // Voice A: two channels with formants; voice B: one channel without, at another rate and ratio.
    const Audio stereo = makeTestSignal(kRate, 1.0);
    const NonRealtime nrt;
    constexpr int kLength = 20000;
    for (ShifterContext* window : {&contexts().smooth, &contexts().sharp}) {
        VoiceShifter a;
        VoiceShifter b;
        a.configure(nrt, 2);
        b.configure(nrt, 2);
        const auto startA = [&] { a.start(*window, stereo.constView(), 2, 500.0, 1.0, 0.75, true); };
        const auto startB = [&] { b.start(*window, tone220().constView(), 1, 4000.0, 1.1, 1.5, false); };
        std::vector<float> aloneA(2 * kLength);
        std::vector<float> aloneB(2 * kLength);
        std::vector<float> turnsA(2 * kLength);
        std::vector<float> turnsB(2 * kLength);
        startA();
        for (int n = 0; n < kLength; ++n) {
            a.pullFrame(&aloneA[2 * static_cast<std::size_t>(n)]);
        }
        startB();
        for (int n = 0; n < kLength; ++n) {
            b.pullFrame(&aloneB[2 * static_cast<std::size_t>(n)]);
        }
        startA();
        startB();
        for (int n = 0; n < kLength; ++n) {
            a.pullFrame(&turnsA[2 * static_cast<std::size_t>(n)]);
            b.pullFrame(&turnsB[2 * static_cast<std::size_t>(n)]);
        }
        const int differA = bitsDiffer(aloneA, turnsA);
        const int differB = bitsDiffer(aloneB, turnsB);
        report("voice A: samples that differ taking turns", differA);
        report("voice B: samples that differ taking turns", differB);
        report("voice A RMS", rmsOf(aloneA));
        report("voice B RMS", rmsOf(aloneB));
        KEEL_CHECK_EQ(differA, 0);
        KEEL_CHECK_EQ(differB, 0);
        KEEL_CHECK(rmsOf(aloneA) > 0.01 && rmsOf(aloneB) > 0.01);
    }
}

KEEL_TEST(spectral_voice_shifter_wraps_a_periodic_loop_as_if_the_source_were_endless) {
    // A held key on a loop, as A Moment In Time plays one. The key's buffer carries a periodic extension
    // beyond the loop's end, and the voice moves its read position back by the loop's length whenever
    // the next window would start past the end. On a source that repeats, that must not show: the note
    // plays sample for sample what it plays on a source long enough never to wrap. seek, a fresh start,
    // cannot: the same joins taken with it differ, which also shows the comparison sees a seam.
    constexpr int kPeriod = 420;             // 105 Hz at 44.1 kHz
    constexpr int kLoop = 20 * kPeriod;      // 8400 frames
    constexpr int kExtension = 10 * kPeriod; // 4200 frames, more than one 2048-frame window
    constexpr int kHeld = 3 * 44100;
    const auto periodic = [](int, int n) {
        const double phase = 2.0 * kPi * static_cast<double>(n % kPeriod) / kPeriod;
        return static_cast<float>(0.3 * std::sin(phase) + 0.15 * std::sin(3.0 * phase + 0.4) +
                                  0.08 * std::sin(7.0 * phase + 1.1));
    };
    const Audio loop = makeAudio(1, kExtension + kLoop + kExtension, periodic);
    const Audio endless = makeAudio(1, kExtension + kHeld + 3 * 2048, periodic);
    const NonRealtime nrt;
    for (ShifterContext* window : {&contexts().smooth, &contexts().sharp}) {
        for (const bool formants : {false, true}) {
            VoiceShifter wrapped;
            VoiceShifter seeking;
            VoiceShifter straight;
            for (VoiceShifter* v : {&wrapped, &seeking, &straight}) {
                v->configure(nrt, 1);
            }
            wrapped.start(*window, loop.constView(), 1, kExtension, 1.0, 1.5, formants);
            seeking.start(*window, loop.constView(), 1, kExtension, 1.0, 1.5, formants);
            straight.start(*window, endless.constView(), 1, kExtension, 1.0, 1.5, formants);
            std::vector<float> a(kHeld);
            std::vector<float> s(kHeld);
            std::vector<float> e(kHeld);
            int wraps = 0;
            double next = kExtension; // the source position of the seeking voice's next sample
            for (int n = 0; n < kHeld; ++n) {
                float fa[2] = {0.0f, 0.0f};
                float fs[2] = {0.0f, 0.0f};
                float fe[2] = {0.0f, 0.0f};
                wrapped.pullFrame(fa);
                seeking.pullFrame(fs);
                straight.pullFrame(fe);
                a[static_cast<std::size_t>(n)] = fa[0];
                s[static_cast<std::size_t>(n)] = fs[0];
                e[static_cast<std::size_t>(n)] = fe[0];
                next += 1.0;
                if (wrapped.readPosition() >= kExtension + kLoop) {
                    wrapped.wrap(-kLoop);
                    ++wraps;
                }
                if (seeking.readPosition() >= kExtension + kLoop) {
                    next -= kLoop;
                    seeking.seek(next);
                }
            }
            float steepest = 0.0f;
            float steepestSeeking = 0.0f;
            for (std::size_t n = 1; n < e.size(); ++n) {
                steepest = std::max(steepest, std::abs(e[n] - e[n - 1]));
                steepestSeeking = std::max(steepestSeeking, std::abs(s[n] - s[n - 1]));
            }
            const int differ = bitsDiffer(a, e);
            const int differSeeking = bitsDiffer(s, e);
            std::printf("      %s, formants %s: %d wraps; %d of %d samples differ from the endless source, %d when "
                        "seeking; steepest step %.5f, %.5f when seeking\n",
                        window == &contexts().smooth ? "2048" : "1024", formants ? "on" : "off", wraps, differ, kHeld,
                        differSeeking, static_cast<double>(steepest), static_cast<double>(steepestSeeking));
            KEEL_CHECK(wraps >= 10);
            KEEL_CHECK_EQ(differ, 0);
            KEEL_CHECK(differSeeking > 0);
        }
    }
}

KEEL_TEST(spectral_voice_shifter_follows_a_ratio_change_without_a_click) {
    // A pitch wheel: the ratio moves while the note sounds, in steps. setPitchRatio changes it from the
    // next frame and keeps the phases, so no step in the output is larger than the tone's own at the new
    // pitch. Restarting at each step, the only way before, clicks.
    const Audio& tone = tone220();
    const int len = frames(tone);
    const NonRealtime nrt;
    constexpr int kSteps = 32;
    constexpr int kStepFrames = 512;
    const double top = std::pow(2.0, 2.0 / 12.0); // a whole tone up
    const int begin = len / 4;
    for (ShifterContext* window : {&contexts().smooth, &contexts().sharp}) {
        VoiceShifter glide;
        VoiceShifter restart;
        glide.configure(nrt, 1);
        restart.configure(nrt, 1);
        glide.start(*window, tone.constView(), 1, 0.0, 1.0, 1.0, false);
        restart.start(*window, tone.constView(), 1, 0.0, 1.0, 1.0, false);
        std::vector<float> out(static_cast<std::size_t>(len));
        float glideStep = 0.0f;
        float restartStep = 0.0f;
        float lastGlide = 0.0f;
        float lastRestart = 0.0f;
        for (int n = 0; n < len; ++n) {
            const int step = (n - begin) / kStepFrames;
            if (n >= begin && (n - begin) % kStepFrames == 0 && step >= 1 && step <= kSteps) {
                const double ratio = std::pow(top, static_cast<double>(step) / kSteps);
                glide.setPitchRatio(ratio);
                restart.start(*window, tone.constView(), 1, static_cast<double>(n), 1.0, ratio, false);
            }
            float g[2] = {0.0f, 0.0f};
            float r[2] = {0.0f, 0.0f};
            glide.pullFrame(g);
            restart.pullFrame(r);
            out[static_cast<std::size_t>(n)] = g[0];
            if (n > begin - 2048 && n < begin + (kSteps + 4) * kStepFrames) {
                glideStep = std::max(glideStep, std::abs(g[0] - lastGlide));
                restartStep = std::max(restartStep, std::abs(r[0] - lastRestart));
            }
            lastGlide = g[0];
            lastRestart = r[0];
        }
        // The steepest step a 0.5 sine can take at the top of the glide.
        const double own = 0.5 * 2.0 * kPi * 220.0 * top / kRate;
        report("largest step across the glide", static_cast<double>(glideStep));
        report("the tone's own steepest step at the top", own);
        report("largest step restarting at each step instead", static_cast<double>(restartStep));
        KEEL_CHECK(static_cast<double>(glideStep) < 1.25 * own);
        KEEL_CHECK(static_cast<double>(restartStep) > 1.25 * own);
        // The overlap-add crossfades any jump across a window, so a phase that restarted at each step
        // would not show as a step: it would show as the level dipping where overlapping frames
        // partly cancel. The phases carry on, so the level holds across the glide: 12 ms RMS windows,
        // (max - min) / mean.
        const auto window12 = static_cast<int>(0.012 * kRate);
        float low = 1.0e9f;
        float high = 0.0f;
        float sum = 0.0f;
        int count = 0;
        for (int p = begin; p + window12 <= begin + kSteps * kStepFrames; p += window12) {
            double energy = 0.0;
            for (int n = p; n < p + window12; ++n) {
                energy += static_cast<double>(out[static_cast<std::size_t>(n)]) * static_cast<double>(out[static_cast<std::size_t>(n)]);
            }
            const auto r = static_cast<float>(std::sqrt(energy / window12));
            low = std::min(low, r);
            high = std::max(high, r);
            sum += r;
            ++count;
        }
        const float swing = (high - low) / (sum / static_cast<float>(count));
        report("level swing across the glide, (max - min) / mean", static_cast<double>(swing));
        KEEL_CHECK(swing < 0.10f);
        // And the pitch arrived: the tail sits a whole tone up.
        const int tail = 16384;
        const Audio end = makeAudio(1, tail, [&](int, int n) { return out[static_cast<std::size_t>(len - tail + n)]; });
        const double cents = 1200.0 * std::log2(loudestHz(end) / (220.0 * top));
        report("cents off a whole tone up at the end", cents);
        KEEL_CHECK(std::abs(cents) < 15.0);
    }
}

KEEL_TEST(spectral_voice_shifter_formants_can_keep_the_level_of_the_plain_shift) {
    // A Moment In Time measured formant mode's level swinging with the material, both ways: a sine an
    // octave up lost 16 to 24 dB, sparse harmonics gained up to 6 dB. The match imposes the source's
    // envelope with no constraint on energy. setFormantsKeepLevel scales each matched frame back to the
    // energy the shifted frame had: the level follows the plain shift, and the resonance stays put.
    const NonRealtime nrt;
    const auto render = [&](const Audio& in, bool formants, bool keep) {
        VoiceShifter vs;
        vs.configure(nrt, 1);
        vs.setFormantsKeepLevel(keep);
        vs.start(contexts().smooth, in.constView(), 1, 0.0, 1.0, 2.0, formants);
        float fr[2] = {0.0f, 0.0f};
        return makeAudio(1, frames(in), [&](int, int) {
            vs.pullFrame(fr);
            return fr[0];
        });
    };
    const int len = frames(tone220());
    const auto level = [&](const Audio& a) { return static_cast<double>(rms(a, 0, len / 4, len / 2)); };
    const auto db = [](double a, double b) { return 20.0 * std::log10(a / b); };
    for (const Audio* source : {&tone220(), &resonant220()}) {
        const char* name = source == &tone220() ? "the 220 Hz sine" : "the resonant tone";
        const double plain = level(render(*source, false, false));
        const Audio matched = render(*source, true, false);
        const Audio kept = render(*source, true, true);
        std::printf("      %s an octave up: formant mode %+.2f dB against the plain shift, %+.2f dB with the level kept; "
                    "loudest %.1f Hz, %.1f Hz kept\n",
                    name, db(level(matched), plain), db(level(kept), plain), loudestHz(matched), loudestHz(kept));
        // Within 2 dB, not exactly: each frame's spectral energy is restored exactly, but on the pure sine
        // the match turns part of the energy into components that do not line up from frame to frame,
        // and the overlap-add loses them (measured 2026-09-25: -1.35 dB on the sine, -0.01 dB on the
        // resonant tone; the cause is the likely one, not measured). The swing it replaces was -16.5 dB.
        KEEL_CHECK(std::abs(db(level(kept), plain)) < 2.0);
        // A frame's gain is one number, so what sounds loudest does not move: the resonance stays.
        KEEL_CHECK(std::abs(loudestHz(kept) - loudestHz(matched)) < 1.0);
    }
    // The swing the ask measured is there on the sine to be removed.
    KEEL_CHECK(db(level(render(tone220(), true, false)), level(render(tone220(), false, false))) < -6.0);
    // Off by default, and off is formant mode as it was.
    std::vector<float> fresh;
    std::vector<float> off;
    const Audio a = shift(contexts().smooth, resonant220(), 2.0, true);
    const Audio b = render(resonant220(), true, false);
    for (int n = 0; n < len; ++n) {
        fresh.push_back(data(a, 0)[n]);
        off.push_back(data(b, 0)[n]);
    }
    KEEL_CHECK_EQ(bitsDiffer(fresh, off), 0);
}
