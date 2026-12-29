// The polyBLEP oscillator against theory: harmonic levels of the sawtooth, alias rejection above
// the fold, symmetry of the pulse and triangle, purity of the sine, and determinism; its frequency,
// and its lanes', at 44.1, 48 and 96 kHz, and the continuity of its slope residual.

#include <keel/dsp/fft.hpp>
#include <keel/dsp/oscillator.hpp>
#include <keel/dsp/voice_lanes.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <numbers>
#include <vector>

using namespace keel;
using keel::base::NonRealtime;
using keel::dsp::PolyBlepOscillator;
using keel::dsp::Waveform;

namespace {

constexpr double kRate = 48000.0;
constexpr uint32_t kN = 4096; // analysis length; tones sit on exact bins so no window is needed

/// Magnitude spectrum (linear, per bin, normalised so a full-scale sine reads 1 at its bin).
std::vector<float> spectrum(const NonRealtime& nrt, const std::vector<float>& signal) {
    dsp::RealFft fft(nrt, kN);
    std::vector<dsp::Complex> bins(fft.bins());
    fft.forward(signal, bins);
    std::vector<float> magnitude(bins.size());
    for (std::size_t k = 0; k < bins.size(); ++k) {
        magnitude[k] = 2.0f * std::sqrt(bins[k].magnitudeSquared()) / static_cast<float>(kN);
    }
    return magnitude;
}

std::vector<float> render(Waveform waveform, uint32_t cycles, bool blep = true) {
    PolyBlepOscillator oscillator;
    oscillator.setWaveform(waveform);
    oscillator.set(kRate * static_cast<double>(cycles) / kN, kRate);
    oscillator.reset();
    std::vector<float> out(kN);
    if (blep) {
        oscillator.process(out.data(), kN);
    } else {
        for (uint32_t i = 0; i < kN; ++i) { // the naive saw, for the alias comparison
            const double phase = static_cast<double>(i) * cycles / kN;
            out[i] = static_cast<float>(2.0 * (phase - std::floor(phase)) - 1.0);
        }
    }
    return out;
}

float decibels(float magnitude) { return dsp::magnitudeToDecibels(magnitude); }

/// Magnitude response of the cubic B-spline kernel at analysis bin `bin`: sinc^4(f / sampleRate).
float kernelResponse(uint32_t bin) {
    const double x = std::numbers::pi * static_cast<double>(bin) / kN;
    if (x == 0.0) {
        return 1.0f;
    }
    const double sinc = std::sin(x) / x;
    return static_cast<float>(sinc * sinc * sinc * sinc);
}

} // namespace

KEEL_TEST(dsp_polyblep_saw_harmonics_follow_one_over_k) {
    const NonRealtime nrt;
    constexpr uint32_t cycles = 32; // 375 Hz
    const std::vector<float> magnitude = spectrum(nrt, render(Waveform::Saw, cycles));
    const float fundamental = magnitude[cycles];
    KEEL_CHECK_NEAR(fundamental, 2.0f / dsp::kPi, 0.02f); // a unit saw has amplitude 2 / (pi k)
    // The corrected wave is the ideal saw convolved with the cubic B-spline, whose response is
    // sinc^4(f / sampleRate): the harmonics follow 1 / k times that droop (DSP_DESIGN.md section 2).
    float worstDeviationDb = 0.0f;
    float worstRawDb = 0.0f;
    for (uint32_t k = 2; k <= 32; ++k) { // up to 12 kHz
        const float expected = fundamental / static_cast<float>(k) * kernelResponse(cycles * k);
        worstDeviationDb = std::fmax(worstDeviationDb, std::fabs(decibels(magnitude[cycles * k]) - decibels(expected)));
        worstRawDb = std::fmax(worstRawDb, std::fabs(decibels(magnitude[cycles * k]) - decibels(fundamental / static_cast<float>(k))));
    }
    std::printf("polyBLEP saw harmonics to 12 kHz: %.2f dB from the sinc^4 model, %.2f dB from 1/k\n",
                static_cast<double>(worstDeviationDb), static_cast<double>(worstRawDb));
    KEEL_CHECK(worstDeviationDb < 0.15f);
    KEEL_CHECK(worstRawDb < 4.0f); // the droop itself: 3.5 dB at 12 kHz
    // Between harmonics there is nothing (the tone sits on exact bins).
    KEEL_CHECK(decibels(magnitude[cycles + 1]) - decibels(fundamental) < -60.0f);
    KEEL_CHECK(std::fabs(magnitude[0]) < 0.01f); // no DC
}

KEEL_TEST(dsp_polyblep_rejects_aliases_that_a_naive_saw_lets_through) {
    const NonRealtime nrt;
    // Worst non-harmonic bin relative to the fundamental, for the corrected and the naive saw.
    const auto worstAlias = [&](uint32_t cycles, bool blep) {
        const std::vector<float> magnitude = spectrum(nrt, render(Waveform::Saw, cycles, blep));
        const float fundamental = magnitude[cycles];
        float worst = -200.0f;
        for (uint32_t k = 1; k < magnitude.size(); ++k) {
            if (k % cycles != 0) { // not a harmonic below the fold
                worst = std::fmax(worst, decibels(magnitude[k]) - decibels(fundamental));
            }
        }
        return worst;
    };
    // The loudest harmonic above the fold after the kernel's sinc^4 attenuation, relative to the
    // fundamental (which sits at sinc^4(f0) itself).
    const auto predictedAlias = [&](uint32_t cycles) {
        float worst = -200.0f;
        for (uint32_t k = 2; k * cycles < 4 * kN; ++k) {
            if (k * cycles > kN / 2) {
                const float level = kernelResponse(k * cycles) / static_cast<float>(k) / kernelResponse(cycles);
                worst = std::fmax(worst, decibels(level));
            }
        }
        return worst;
    };
    for (const uint32_t cycles : {85u, 171u, 341u, 683u}) { // 1, 2, 4 and 8 kHz
        const float corrected = worstAlias(cycles, true);
        const float naive = worstAlias(cycles, false);
        const float predicted = predictedAlias(cycles);
        std::printf("polyBLEP saw at %.0f Hz: worst alias %.1f dB (predicted %.1f dB, naive %.1f dB)\n",
                    kRate * cycles / kN, static_cast<double>(corrected), static_cast<double>(predicted),
                    static_cast<double>(naive));
        KEEL_CHECK(naive > -35.0f);                 // the naive saw aliases badly ...
        KEEL_CHECK(corrected < naive - 12.0f);      // ... the correction buys at least 12 dB ...
        KEEL_CHECK_NEAR(corrected, predicted, 2.0f); // ... and lands where the model says
    }
}

KEEL_TEST(dsp_polyblep_pulse_and_triangle_have_the_expected_harmonic_structure) {
    const NonRealtime nrt;
    constexpr uint32_t cycles = 32;
    const std::vector<float> square = spectrum(nrt, render(Waveform::Pulse, cycles));
    const float f1 = square[cycles];
    KEEL_CHECK_NEAR(f1, 4.0f / dsp::kPi, 0.03f);                       // square: 4 / (pi k), odd k
    KEEL_CHECK(decibels(square[2 * cycles]) - decibels(f1) < -50.0f);  // no even harmonics
    KEEL_CHECK_NEAR(decibels(square[3 * cycles]) - decibels(f1), -9.54f, 0.3f); // 1/3
    KEEL_CHECK(std::fabs(square[0]) < 0.02f);

    const std::vector<float> triangle = spectrum(nrt, render(Waveform::Triangle, cycles));
    const float t1 = triangle[cycles];
    KEEL_CHECK_NEAR(t1, 8.0f / (dsp::kPi * dsp::kPi), 0.03f);          // triangle: 8 / (pi k)^2, odd k
    KEEL_CHECK(decibels(triangle[2 * cycles]) - decibels(t1) < -50.0f);
    KEEL_CHECK_NEAR(decibels(triangle[3 * cycles]) - decibels(t1), -19.08f, 0.5f); // 1/9
    KEEL_CHECK(std::fabs(triangle[0]) < 0.02f);

    const std::vector<float> sine = spectrum(nrt, render(Waveform::Sine, cycles));
    KEEL_CHECK_NEAR(sine[cycles], 1.0f, 1e-3f);
    float worstOvertone = -200.0f;
    for (uint32_t k = 2; k <= 10; ++k) {
        worstOvertone = std::fmax(worstOvertone, decibels(sine[cycles * k]));
    }
    KEEL_CHECK(worstOvertone < -80.0f);
}

KEEL_TEST(dsp_polyblep_frequency_pulse_width_and_reset_behave) {
    PolyBlepOscillator oscillator;
    oscillator.setWaveform(Waveform::Saw);
    oscillator.set(440.0, kRate);
    KEEL_CHECK_NEAR(oscillator.increment(), 440.0 / kRate, 1e-12);
    oscillator.set(-5.0, kRate);
    KEEL_CHECK_EQ(oscillator.increment(), 0.0);
    oscillator.set(1e9, kRate);
    KEEL_CHECK(oscillator.increment() < 0.5);

    // A 1 kHz saw over one second crosses zero upwards once per cycle.
    oscillator.set(1000.0, kRate);
    oscillator.reset(0.0);
    int crossings = 0;
    float previous = oscillator.tick();
    for (int i = 1; i < 48000; ++i) {
        const float value = oscillator.tick();
        if (previous < 0.0f && value >= 0.0f) {
            ++crossings;
        }
        previous = value;
    }
    KEEL_CHECK(crossings >= 999 && crossings <= 1001);

    oscillator.setPulseWidth(2.0f);
    KEEL_CHECK_EQ(oscillator.pulseWidth(), 0.99f);
    oscillator.setPulseWidth(0.25f);
    oscillator.setWaveform(Waveform::Pulse);
    oscillator.reset(0.0);
    double mean = 0.0;
    for (int i = 0; i < 4800; ++i) { // 100 cycles at 1 kHz
        mean += static_cast<double>(oscillator.tick());
    }
    KEEL_CHECK_NEAR(mean / 4800.0, -0.5, 0.01); // a pulse of width w averages 2w - 1

    oscillator.reset(0.75);
    KEEL_CHECK_NEAR(oscillator.phase(), 0.75, 1e-12);
    oscillator.reset(3.25);
    KEEL_CHECK_NEAR(oscillator.phase(), 0.25, 1e-12);

    // Two oscillators with the same settings agree sample for sample.
    PolyBlepOscillator a;
    PolyBlepOscillator b;
    for (PolyBlepOscillator* o : {&a, &b}) {
        o->setWaveform(Waveform::Triangle);
        o->set(123.4, kRate);
        o->reset(0.1);
    }
    bool same = true;
    for (int i = 0; i < 10000; ++i) {
        if (a.tick() != b.tick()) {
            same = false;
        }
    }
    KEEL_CHECK(same);

    float sink = 0.0f;
    KEEL_CHECK_REALTIME_SAFE("oscillator set and tick", [&]() noexcept {
        a.set(220.0, kRate);
        for (int i = 0; i < 64; ++i) {
            sink += a.tick();
        }
    });
    KEEL_CHECK(std::isfinite(sink));
}

KEEL_TEST(dsp_oscillator_lanes_read_a_frequency_or_phase_that_is_not_a_number_as_zero) {
    // The lanes say they set a lane "as PolyBlepOscillator::set", and got its NaN rule a day after it
    // did (found by reading, 2026-11-12). A lane goes on being computed after its voice has stopped,
    // so one NaN phase made the sum of a whole batch NaN. Every call here is made of both, and the
    // lane must hold the scalar oscillator's bits.
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double infinity = std::numeric_limits<double>::infinity();
    dsp::OscillatorLanes<8> lanes;
    PolyBlepOscillator scalar;
    for (const double hz : {nan, 440.0, -5.0, kRate, kRate * 0.5, 0.0, 19999.5}) {
        lanes.set(3, hz, kRate);
        scalar.set(hz, kRate);
        KEEL_CHECK_EQ(lanes.increment[3], scalar.increment());
        KEEL_CHECK(lanes.increment[3] == lanes.increment[3]);
    }
    for (const double turns : {nan, infinity, -infinity, 0.25, -0.25, 3.75, 0.9999999999999999}) {
        lanes.reset(3, turns);
        scalar.reset(turns);
        KEEL_CHECK_EQ(lanes.phase[3], scalar.phase());
        KEEL_CHECK(lanes.phase[3] == lanes.phase[3]);
    }
    for (int lane = 0; lane < 8; ++lane) {
        if (lane != 3) {
            KEEL_CHECK_EQ(lanes.increment[lane], 0.0); // one lane's calls touch no other
            KEEL_CHECK_EQ(lanes.phase[lane], 0.0);
        }
    }
}

KEEL_TEST(dsp_polyblep_a_frequency_or_phase_that_is_not_a_number_reads_as_zero) {
    // setIncrement() has always read NaN as 0; set() and reset() let it through, and a NaN phase stays
    // NaN through every later valid frequency (found by reading, 2026-11-11). Each waveform is driven
    // through a bad frequency and a bad phase and must then play exactly what a fresh oscillator plays.
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double infinity = std::numeric_limits<double>::infinity();
    for (const Waveform waveform : {Waveform::Sine, Waveform::Saw, Waveform::Pulse, Waveform::Triangle}) {
        PolyBlepOscillator abused;
        abused.setWaveform(waveform);
        abused.set(nan, kRate);
        KEEL_CHECK_EQ(abused.increment(), 0.0);
        bool finite = true;
        for (int i = 0; i < 64; ++i) {
            finite = finite && std::isfinite(abused.tick());
        }
        KEEL_CHECK(finite);
        KEEL_CHECK_EQ(abused.phase(), 0.0); // a frequency of zero does not move
        for (const double phase : {nan, infinity, -infinity}) {
            abused.reset(phase);
            KEEL_CHECK_EQ(abused.phase(), 0.0);
        }
        PolyBlepOscillator fresh;
        fresh.setWaveform(waveform);
        abused.set(440.0, kRate);
        fresh.set(440.0, kRate);
        std::size_t different = 0;
        for (int i = 0; i < 2048; ++i) {
            different += abused.tick() != fresh.tick() ? 1u : 0u;
        }
        KEEL_CHECK_EQ(different, std::size_t{0});
    }
    // Every finite input gives the bits it gave before the guard: the edges of set()'s clamp, and a
    // phase a hair below a whole turn, which wraps to exactly 1 and is left there.
    PolyBlepOscillator edges;
    edges.set(-5.0, kRate);
    KEEL_CHECK_EQ(edges.increment(), 0.0);
    edges.set(kRate, kRate);
    KEEL_CHECK(edges.increment() < 0.5 && edges.increment() > 0.49);
    edges.set(infinity, kRate);
    KEEL_CHECK(edges.increment() < 0.5 && edges.increment() > 0.49);
    edges.set(-infinity, kRate);
    KEEL_CHECK_EQ(edges.increment(), 0.0);
    edges.reset(-1e-20);
    KEEL_CHECK_EQ(edges.phase(), 1.0);
    edges.reset(2.25);
    KEEL_CHECK_EQ(edges.phase(), 0.25);
}

KEEL_TEST(dsp_polyblep_set_increment_is_signed_clamped_and_runs_the_phase_backwards) {
    PolyBlepOscillator oscillator;
    oscillator.setWaveform(Waveform::Saw);
    oscillator.setIncrement(0.01);
    KEEL_CHECK_EQ(oscillator.increment(), 0.01);
    oscillator.setIncrement(-0.01);
    KEEL_CHECK_EQ(oscillator.increment(), -0.01);
    oscillator.setIncrement(0.7); // beyond half a turn per sample: the Nyquist limit, as set() applies
    KEEL_CHECK(oscillator.increment() < 0.5 && oscillator.increment() > 0.49);
    oscillator.setIncrement(-3.0);
    KEEL_CHECK(oscillator.increment() > -0.5 && oscillator.increment() < -0.49);
    oscillator.setIncrement(std::numeric_limits<double>::quiet_NaN());
    KEEL_CHECK_EQ(oscillator.increment(), 0.0);

    // Backwards from a quarter turn, ten steps of a tenth of a turn wrap once and come back.
    oscillator.setIncrement(-0.1);
    oscillator.reset(0.25);
    for (int i = 0; i < 10; ++i) {
        static_cast<void>(oscillator.tick());
    }
    KEEL_CHECK_NEAR(oscillator.phase(), 0.25, 1e-9);
    oscillator.reset(0.02);
    bool inRange = true;
    for (int i = 0; i < 1000; ++i) {
        static_cast<void>(oscillator.tick());
        inRange = inRange && oscillator.phase() >= 0.0 && oscillator.phase() < 1.0;
    }
    KEEL_CHECK(inRange);

    // A positive increment is the same oscillator whether it came from set() or setIncrement():
    // the forward path is untouched, bit for bit.
    PolyBlepOscillator a;
    PolyBlepOscillator b;
    a.setWaveform(Waveform::Triangle);
    b.setWaveform(Waveform::Triangle);
    a.set(123.4, kRate);
    b.setIncrement(123.4 / kRate);
    a.reset(0.1);
    b.reset(0.1);
    bool same = true;
    for (int i = 0; i < 4096; ++i) {
        same = same && a.tick() == b.tick();
    }
    KEEL_CHECK(same);
}

KEEL_TEST(dsp_polyblep_a_backward_wave_has_the_spectrum_of_a_forward_one) {
    // The residual uses the increment's magnitude for both directions (oscillator.hpp explains why
    // that is exact). A wave run backwards is the forward wave reversed in time, whose magnitude
    // spectrum is identical, so the harmonics AND the aliases have to agree bin for bin.
    const NonRealtime nrt;
    constexpr uint32_t cycles = 171; // 2 kHz, where the aliases are close
    for (const Waveform waveform : {Waveform::Saw, Waveform::Pulse, Waveform::Triangle}) {
        const auto renderSigned = [&](double sign) {
            PolyBlepOscillator oscillator;
            oscillator.setWaveform(waveform);
            oscillator.setPulseWidth(0.3f);
            oscillator.setIncrement(sign * static_cast<double>(cycles) / kN);
            oscillator.reset(0.0);
            std::vector<float> out(kN);
            oscillator.process(out.data(), kN);
            return out;
        };
        const std::vector<float> forward = spectrum(nrt, renderSigned(1.0));
        const std::vector<float> backward = spectrum(nrt, renderSigned(-1.0));
        float worstDb = 0.0f;
        for (uint32_t k = 1; k < forward.size(); ++k) {
            if (forward[k] > 1e-4f || backward[k] > 1e-4f) { // above -80 dB
                worstDb = std::fmax(worstDb, std::fabs(decibels(forward[k]) - decibels(backward[k])));
            }
        }
        std::printf("polyBLEP %s backward vs forward: worst bin difference %.4f dB\n",
                    waveform == Waveform::Saw ? "saw" : (waveform == Waveform::Pulse ? "pulse" : "triangle"),
                    static_cast<double>(worstDb));
        KEEL_CHECK(worstDb < 0.01f);
    }
}

KEEL_TEST(dsp_polyblep_phase_modulation_aliases_less_when_the_residual_follows_the_effective_increment) {
    // High Wired Nerves' case (their D-043): a 440 Hz saw carrier under sinusoidal phase modulation.
    // Their loop today resets the phase either side of a tick, so the residual is computed from the
    // carrier's increment while the phase really moves at the carrier's plus the modulator's slope.
    // With setIncrement() the residual sees the true rate. Same phase trajectory, different residual
    // width: the alias energy is the only thing that can differ.
    //
    // Measuring alias energy under modulation: carrier and modulator sit on bins that share a
    // factor of 3 while the analysis length does not (8192 = 2 mod 3). Every component of the
    // modulated wave is at k*carrier + m*modulator, a multiple of 3; a component that folded j
    // times about the Nyquist frequency lands at a bin congruent to 2j mod 3, never 0 for j < 3.
    // So the energy on bins that are not multiples of 3 is aliasing and nothing else, and the
    // energy on the others is the signal plus the in-band droop, which is periodic and stays put.
    const NonRealtime nrt;
    constexpr uint32_t n = 8192;
    constexpr uint32_t carrierBin = 75;   // 439.45 Hz at 48 kHz
    constexpr uint32_t modulatorBin = 24; // 140.6 Hz
    static_assert(carrierBin % 3 == 0 && modulatorBin % 3 == 0 && n % 3 != 0);
    const double carrierIncrement = static_cast<double>(carrierBin) / n;
    const auto offsetAt = [&](double index, uint32_t i) {
        return index * std::sin(2.0 * std::numbers::pi * static_cast<double>(modulatorBin) * static_cast<double>(i) / n);
    };

    // A: reset either side of the tick, residual from the carrier (the loop as it is today).
    const auto renderReset = [&](double index, std::vector<double>& phases) {
        PolyBlepOscillator oscillator;
        oscillator.setWaveform(Waveform::Saw);
        oscillator.setIncrement(carrierIncrement);
        oscillator.reset(0.0);
        std::vector<float> out(n);
        for (uint32_t i = 0; i < n; ++i) {
            const double carrier = oscillator.phase();
            oscillator.reset(carrier + offsetAt(index, i));
            phases.push_back(oscillator.phase());
            out[i] = oscillator.tick();
            oscillator.reset(carrier + carrierIncrement);
        }
        return out;
    };
    // B: the phase runs on its own at the effective increment, wrapped to the nearest turn.
    const auto renderEffective = [&](double index, std::vector<double>& phases) {
        PolyBlepOscillator oscillator;
        oscillator.setWaveform(Waveform::Saw);
        oscillator.reset(offsetAt(index, 0));
        std::vector<float> out(n);
        for (uint32_t i = 0; i < n; ++i) {
            double step = carrierIncrement + offsetAt(index, i + 1) - offsetAt(index, i);
            step -= std::round(step);
            oscillator.setIncrement(step);
            phases.push_back(oscillator.phase());
            out[i] = oscillator.tick();
        }
        return out;
    };
    // The naive saw on the same trajectory: what both are trying to band-limit.
    const auto renderNaive = [&](double index) {
        std::vector<float> out(n);
        for (uint32_t i = 0; i < n; ++i) {
            const double phase = carrierIncrement * i + offsetAt(index, i);
            out[i] = static_cast<float>(2.0 * (phase - std::floor(phase)) - 1.0);
        }
        return out;
    };
    const auto aliasDb = [&](const std::vector<float>& signal) {
        dsp::RealFft fft(nrt, n);
        std::vector<dsp::Complex> bins(fft.bins());
        fft.forward(signal, bins);
        double lattice = 0.0;
        double alias = 0.0;
        for (uint32_t k = 1; k < bins.size(); ++k) {
            (k % 3 == 0 ? lattice : alias) += static_cast<double>(bins[k].magnitudeSquared());
        }
        return static_cast<float>(10.0 * std::log10(alias / lattice));
    };

    struct Row {
        double index;
        float reset;
        float effective;
        float naive;
    };
    std::vector<Row> rows;
    for (const double index : {0.0, 0.3827, 2.0}) { // none; their Bessel-null depth; a hard case that runs the phase backwards
        std::vector<double> phasesA;
        std::vector<double> phasesB;
        const std::vector<float> a = renderReset(index, phasesA);
        const std::vector<float> b = renderEffective(index, phasesB);
        // Same trajectory: the two methods put the oscillator at the same phase before every tick.
        double worstPhase = 0.0;
        for (uint32_t i = 0; i < n; ++i) {
            double d = std::fabs(phasesA[i] - phasesB[i]);
            d = d > 0.5 ? 1.0 - d : d; // a turn apart is the same phase
            worstPhase = std::fmax(worstPhase, d);
        }
        KEEL_CHECK(worstPhase < 1e-9);
        if (index == 0.0) { // no modulation: the two loops are the plain oscillator, bit for bit
            KEEL_CHECK(a == b);
        }
        rows.push_back({index, aliasDb(a), aliasDb(b), aliasDb(renderNaive(index))});
    }
    for (const Row& row : rows) {
        std::printf("polyBLEP saw 440 Hz, PM index %.4f turns at 141 Hz: alias energy reset-either-side %.1f dB, "
                    "effective increment %.1f dB, naive %.1f dB\n",
                    row.index, static_cast<double>(row.reset), static_cast<double>(row.effective),
                    static_cast<double>(row.naive));
    }
    // Measured 2026-09-19 (MSVC Guarded): unmodulated -45.4 dB both ways; at 0.3827 turns the
    // reset loop -34.0 dB and the effective increment -45.5 dB (11.5 dB apart, and the modulated
    // wave is as clean as the unmodulated one); at 2 turns, where the phase runs backwards for part
    // of every cycle, -20.2 dB against -41.1 dB - the carrier's residual is then within 5 dB of no
    // residual at all (-15.7 dB), which is the case High Wired Nerves' D-043 described without a
    // number. The gates sit a little inside those readings.
    KEEL_CHECK_NEAR(rows[0].reset, rows[0].effective, 1e-3f);
    KEEL_CHECK(rows[1].reset - rows[1].effective > 10.0f);
    KEEL_CHECK(std::fabs(rows[1].effective - rows[0].effective) < 1.0f);
    KEEL_CHECK(rows[2].reset - rows[2].effective > 18.0f);
    for (std::size_t r = 1; r < rows.size(); ++r) {
        KEEL_CHECK(rows[r].effective < rows[r].naive - 20.0f);
    }
}

KEEL_TEST(dsp_polyblep_and_its_lanes_play_the_frequency_they_are_set_to_at_every_rate) {
    // The DSP library's mutation run OR-009 (2026-10-06, property P3): every keel/dsp test that takes a
    // rate also runs at 44.1 and 96 kHz and states what it checks in hertz or seconds. A set() dividing by
    // a fixed 48 kHz passed every suite, because every call compiled into them passed 48 kHz and the
    // compiler folded the mutant into the original; OscillatorLanes::set multiplying by the rate passed too,
    // because no test checked a lane's frequency at any rate. The sine counts its cycles over one second
    // by its rising zero crossings, from phase 0.75 so that none falls on the first sample; a lane must set
    // the increment the scalar oscillator sets, bit for bit, which is its contract and what the lane
    // kernels step (the DSP-unit conformance holds them to the scalar oscillator sample for sample).
    std::uint32_t failures = 0;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        for (const double hz : {441.0, 1234.0, 5000.5}) {
            PolyBlepOscillator oscillator;
            oscillator.setWaveform(Waveform::Sine);
            oscillator.set(hz, rate);
            oscillator.reset(0.75);
            const auto frames = static_cast<int>(rate);
            int crossings = 0;
            float previous = oscillator.tick();
            for (int i = 1; i < frames; ++i) {
                const float value = oscillator.tick();
                crossings += previous < 0.0f && value >= 0.0f ? 1 : 0;
                previous = value;
            }
            // The phase passes every whole turn in (0.75, 0.75 + hz (frames - 1) / rate].
            const auto expected = static_cast<int>(std::floor(0.75 + hz * (frames - 1) / rate));
            const bool counted = std::abs(crossings - expected) <= 1;
            dsp::OscillatorLanes<8> lanes;
            lanes.set(3, hz, rate);
            const bool laneSame = lanes.increment[3] == oscillator.increment();
            std::printf("    %5.0f Hz rate, set %7.1f Hz: %d cycles in one second (expected %d); lane increment %.17g, "
                        "scalar %.17g%s\n",
                        rate, hz, crossings, expected, lanes.increment[3], oscillator.increment(),
                        counted && laneSame ? "" : "  <- FAILS");
            failures += counted && laneSame ? 0u : 1u;
        }
        // The clamps too: below zero, at and above the Nyquist frequency.
        for (const double hz : {-5.0, rate * 0.5, rate * 0.75}) {
            PolyBlepOscillator oscillator;
            oscillator.set(hz, rate);
            dsp::OscillatorLanes<8> lanes;
            lanes.set(0, hz, rate);
            failures += lanes.increment[0] == oscillator.increment() && oscillator.increment() < 0.5 ? 0u : 1u;
        }
    }
    KEEL_CHECK_EQ(failures, 0u);
}

KEEL_TEST(dsp_polyblep_slope_residual_is_continuous_at_its_knots_and_integrates_the_step_residual) {
    // OR-009's property P7: the integrated residual R (slopeResidual) is made of four polynomial pieces
    // meeting at x = -1, 0 and 1 samples from the corner, and it is the integral of the step residual r
    // (stepResidual). A coefficient of x^5 / 40 changed to / 41 survived the mutation run; it opens a step
    // of 6.1e-4 at x = 1. Both sides of each knot are read through the public statics at a dt of 1/64 turn,
    // where every knot is an exact float, and R's slope is compared with r between the knots by central
    // differences of a hundredth of a sample.
    constexpr float dt = 1.0f / 64.0f;
    struct Knot {
        const char* where;
        float at;    ///< the phase of the knot, which belongs to the piece on its right
        float below; ///< the phase just left of it
    };
    const Knot knots[] = {{"x = -1 (before the corner)", 1.0f - dt, std::nextafter(1.0f - dt, 0.0f)},
                          {"x = 0 (the corner)", 0.0f, std::nextafter(1.0f, 0.0f)},
                          {"x = 1 (after the corner)", dt, std::nextafter(dt, 0.0f)}};
    float worstStep = 0.0f;
    for (const Knot& knot : knots) {
        const float step = std::fabs(PolyBlepOscillator::slopeResidual(knot.at, dt) -
                                     PolyBlepOscillator::slopeResidual(knot.below, dt));
        std::printf("    slope residual at %s: %.9g on the right, %.9g on the left, step %.3g\n", knot.where,
                    static_cast<double>(PolyBlepOscillator::slopeResidual(knot.at, dt)),
                    static_cast<double>(PolyBlepOscillator::slopeResidual(knot.below, dt)), static_cast<double>(step));
        worstStep = std::fmax(worstStep, step);
    }
    KEEL_CHECK(worstStep < 2e-5f);
    // R' = r. Phases on both sides of the corner, 2 dt each way, avoiding the knots themselves.
    constexpr float h = dt / 100.0f;
    float worstSlope = 0.0f;
    for (int i = 1; i < 200; ++i) {
        const float x = -2.0f + 0.02f * static_cast<float>(i); // x in (-2, 2), samples from the corner
        if (std::fabs(x - std::round(x)) < 0.02f) {
            continue;
        }
        const float t = x < 0.0f ? 1.0f + x * dt : x * dt;
        const float slope = (PolyBlepOscillator::slopeResidual(t + h, dt) - PolyBlepOscillator::slopeResidual(t - h, dt)) /
                            (2.0f * h / dt);
        worstSlope = std::fmax(worstSlope, std::fabs(slope - PolyBlepOscillator::stepResidual(t, dt)));
    }
    std::printf("    R' against r over (-2, 2): worst difference %.3g\n", static_cast<double>(worstSlope));
    KEEL_CHECK(worstSlope < 2e-3f);
}
