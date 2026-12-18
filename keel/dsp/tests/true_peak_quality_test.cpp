#include <keel/dsp/halfband.hpp>
#include <keel/dsp/true_peak.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <numbers>
#include <numeric>
#include <vector>

using namespace keel;

// Measurements behind docs/LOUDNESS_METERING.md sections 3 and 5. Every reference here is computed in
// double from first principles and shares no code with the detector.

namespace {

constexpr double kPi = std::numbers::pi;

double toDb(double ratio) {
    return 20.0 * std::log10(ratio);
}

// Whittaker-Shannon reconstruction of a finite sequence that is zero outside [0, size): the continuous
// waveform the samples stand for. sum_k x[k] sinc(t - k) = sin(pi t) / pi * sum_k (-1)^k x[k] / (t - k).
double reconstruct(const std::vector<double>& x, double t) {
    const double nearest = std::round(t);
    if (std::abs(t - nearest) < 1e-9) {
        const bool inside = nearest >= 0.0 && nearest < static_cast<double>(x.size());
        return inside ? x[static_cast<std::size_t>(nearest)] : 0.0;
    }
    double sum = 0.0;
    for (std::size_t k = 0; k < x.size(); ++k) {
        const double term = x[k] / (t - static_cast<double>(k));
        sum += (k & 1u) != 0 ? -term : term;
    }
    return std::sin(kPi * t) / kPi * sum;
}

// Golden-section search for the largest |f| in [a, b], where |f| has a single crest.
template <class F>
double goldenMaximum(F&& f, double a, double b) {
    const double ratio = (std::sqrt(5.0) - 1.0) / 2.0;
    double c1 = b - ratio * (b - a);
    double c2 = a + ratio * (b - a);
    double f1 = std::abs(f(c1));
    double f2 = std::abs(f(c2));
    for (int iteration = 0; iteration < 48; ++iteration) {
        if (f1 > f2) {
            b = c2;
            c2 = c1;
            f2 = f1;
            c1 = b - ratio * (b - a);
            f1 = std::abs(f(c1));
        } else {
            a = c1;
            c1 = c2;
            f1 = f2;
            c2 = a + ratio * (b - a);
            f2 = std::abs(f(c2));
        }
    }
    return std::max(f1, f2);
}

// The largest magnitude of the reconstruction. Near Nyquist every sample of a crest can sit far below
// the crest, so the search cannot start from the largest samples alone: it scans at 1/8 sample, which
// misses a crest by at most 20 log10 cos(pi / 16) = -0.17 dB, over the whole support (or, for long
// signals, 64 samples either side of the 32 largest samples), then refines every scanned local maximum
// within 5 % of the best one by golden section over +-1/8 sample.
double referencePeak(const std::vector<double>& x) {
    std::vector<std::pair<double, double>> ranges;
    if (x.size() <= 1024) {
        ranges.emplace_back(-2.0, static_cast<double>(x.size()) + 1.0);
    } else {
        std::vector<std::size_t> order(x.size());
        std::iota(order.begin(), order.end(), std::size_t{0});
        std::partial_sort(order.begin(), order.begin() + 32, order.end(),
                          [&](std::size_t a, std::size_t b) { return std::abs(x[a]) > std::abs(x[b]); });
        std::sort(order.begin(), order.begin() + 32);
        for (std::size_t i = 0; i < 32; ++i) {
            const double start = static_cast<double>(order[i]) - 64.0;
            const double end = static_cast<double>(order[i]) + 64.0;
            if (!ranges.empty() && start <= ranges.back().second) {
                ranges.back().second = end;
            } else {
                ranges.emplace_back(start, end);
            }
        }
    }
    const auto at = [&](double t) { return reconstruct(x, t); };
    std::vector<std::pair<double, double>> maxima;
    double coarse = 0.0;
    for (const auto& [start, end] : ranges) {
        double before = 0.0;
        double current = std::abs(at(start));
        for (double t = start + 0.125; t <= end; t += 0.125) {
            const double next = std::abs(at(t));
            if (current >= before && current >= next) {
                maxima.emplace_back(t - 0.125, current);
                coarse = std::max(coarse, current);
            }
            before = current;
            current = next;
        }
    }
    double best = coarse;
    for (const auto& [t, value] : maxima) {
        if (value >= 0.95 * coarse) {
            best = std::max(best, goldenMaximum(at, t - 0.125, t + 0.125));
        }
    }
    return best;
}

double detectorPeak(dsp::TruePeakDetector<double>& detector, const std::vector<double>& x, std::uint32_t skip,
                    bool flush) {
    detector.reset();
    double peak = 0.0;
    for (std::size_t n = 0; n < x.size(); ++n) {
        const double reading = detector.tick(0, x[n]);
        if (n >= skip) {
            peak = std::max(peak, reading);
        }
    }
    for (std::uint32_t n = 0; flush && n < 2 * detector.latency(); ++n) {
        peak = std::max(peak, detector.tick(0, 0.0));
    }
    return peak;
}

struct RowMetrics {
    double worstMagnitudeDb = 0.0; // largest |20 log10 |R_p||, R_p a point's response over an ideal delay
    double worstErrorDb = -400.0;  // largest 20 log10 |R_p - 1|
    double imageDb = -400.0;       // prototype response in the image bands, relative to its passband
};

// Steady-state response of each oversampled point against the ideal fractional delay up to `edge`
// (a fraction of the input rate), and the full prototype's image rejection from 1 - edge.
RowMetrics measureRows(std::uint32_t factor, std::uint32_t taps, double beta, double edge) {
    std::vector<double> rows(std::size_t{factor - 1} * taps);
    dsp::detail::designTruePeakRows(factor, taps, beta, rows.data());
    RowMetrics metrics;
    const double delay = taps / 2.0;
    for (int f = 0; f <= 2000; ++f) {
        const double omega = 2.0 * kPi * edge * f / 2000.0;
        for (std::uint32_t point = 1; point < factor; ++point) {
            std::complex<double> sum{};
            for (std::uint32_t tap = 0; tap < taps; ++tap) {
                sum += rows[(point - 1) * taps + tap] * std::polar(1.0, -omega * (taps - 1 - tap));
            }
            const auto ratio = sum * std::polar(1.0, omega * (delay - static_cast<double>(point) / factor));
            metrics.worstMagnitudeDb = std::max(metrics.worstMagnitudeDb, std::abs(toDb(std::abs(ratio))));
            metrics.worstErrorDb = std::max(metrics.worstErrorDb, toDb(std::abs(ratio - 1.0) + 1e-300));
        }
    }
    // The prototype at the oversampled rate: the Nyquist tap at the centre, the rows around it.
    std::vector<double> prototype(std::size_t{factor} * taps + 1, 0.0);
    prototype[std::size_t{factor} * taps / 2] = 1.0;
    for (std::uint32_t point = 1; point < factor; ++point) {
        for (std::uint32_t tap = 0; tap < taps; ++tap) {
            prototype[std::size_t{taps - 1 - tap} * factor + point] = rows[(point - 1) * taps + tap];
        }
    }
    for (int f = 0; f <= 4000; ++f) {
        // Oversampled-rate frequency from (1 - edge) / factor to 1 / 2.
        const double normalised = (1.0 - edge) / factor + (0.5 - (1.0 - edge) / factor) * f / 4000.0;
        std::complex<double> sum{};
        for (std::size_t i = 0; i < prototype.size(); ++i) {
            sum += prototype[i] * std::polar(1.0, -2.0 * kPi * normalised * static_cast<double>(i));
        }
        metrics.imageDb = std::max(metrics.imageDb, toDb(std::abs(sum) / factor));
    }
    return metrics;
}

} // namespace

KEEL_TEST(dsp_true_peak_interpolator_candidates_and_the_chosen_design) {
    // Predeclared requirement: every oversampled point within 0.01 dB of an ideal fractional delay and
    // images at least 60 dB down, up to 20 kHz at 44.1 kHz (0.4535 fs). The table shows why 48 taps.
    constexpr double edge = 20000.0 / 44100.0;
    std::puts("true-peak candidates (4x): taps_per_point,beta,max_dev_db,max_err_db,image_db,latency");
    struct Candidate {
        std::uint32_t taps;
        double beta;
    };
    for (const Candidate candidate :
         {Candidate{12, 4.0}, Candidate{16, 4.0}, Candidate{24, 4.0}, Candidate{32, 4.0}, Candidate{40, 5.5},
          Candidate{48, 5.0}, Candidate{48, 7.0}, Candidate{48, 8.0}}) {
        const RowMetrics m = measureRows(4, candidate.taps, candidate.beta, edge);
        std::printf("%u,%.1f,%.4f,%.1f,%.1f,%u\n", candidate.taps, candidate.beta, m.worstMagnitudeDb,
                    m.worstErrorDb, m.imageDb, candidate.taps / 2);
    }
    for (const std::uint32_t factor : {2u, 4u}) {
        const RowMetrics chosen =
            measureRows(factor, dsp::detail::kTruePeakTapsPerPhase, dsp::detail::kTruePeakKaiserBeta, edge);
        std::printf("chosen %ux: max_dev_db %.4f, max_err_db %.1f, image_db %.1f\n", factor,
                    chosen.worstMagnitudeDb, chosen.worstErrorDb, chosen.imageDb);
        KEEL_CHECK(chosen.worstMagnitudeDb <= 0.01);
        KEEL_CHECK(chosen.worstErrorDb <= -60.0);
        KEEL_CHECK(chosen.imageDb <= -60.0);
    }
}

KEEL_TEST(dsp_true_peak_reference_reconstruction_recovers_a_windowed_tone) {
    // The reference must be trustworthy before it judges the detector: on a Kaiser-windowed tone the
    // reconstruction's peak matches the analytic waveform's peak.
    constexpr std::uint32_t length = 512;
    const double beta = 12.0;
    const double norm = 1.0 / dsp::besselI0(beta);
    double worst = 0.0;
    for (const double cycles : {0.013, 0.21, 0.37, 0.41}) {
        for (const double phase : {0.0, 1.0, 2.3}) {
            const auto waveform = [&](double t) {
                const double u = (t - length / 2.0) / (length / 2.0);
                const double window =
                    std::abs(u) < 1.0 ? dsp::besselI0(beta * std::sqrt(1.0 - u * u)) * norm : 0.0;
                return window * std::sin(2.0 * kPi * cycles * t + phase);
            };
            std::vector<double> x(length + 1);
            for (std::uint32_t n = 0; n <= length; ++n) {
                x[n] = waveform(n);
            }
            double analytic = 0.0;
            double analyticTime = 0.0;
            for (int step = 0; step <= 64 * static_cast<int>(length); ++step) {
                const double value = std::abs(waveform(step / 64.0));
                if (value > analytic) {
                    analytic = value;
                    analyticTime = step / 64.0;
                }
            }
            analytic = std::max(
                analytic, goldenMaximum(waveform, analyticTime - 1.0 / 64.0, analyticTime + 1.0 / 64.0));
            worst = std::max(worst, std::abs(toDb(referencePeak(x) / analytic)));
        }
    }
    std::printf("reference reconstruction vs analytic windowed tone: worst %.2e dB\n", worst);
    KEEL_CHECK(worst <= 1e-3);
}

KEEL_TEST(dsp_true_peak_under_read_stays_inside_the_declared_bound) {
    // Declared bound for content up to 20 kHz: the geometric miss between oversampled points,
    // 20 log10 cos(pi 20 kHz / (factor fs)), plus 0.01 dB for the interpolator (every point within
    // -60 dB of an ideal delay, 20 log10(1 + 10^-3) = 0.0087 dB). Over-reads stay within that 0.01 dB.
    base::NonRealtime nrt;
    std::puts("true-peak under-read: rate,factor,family,worst_under_db,at_hz,worst_over_db,bound_db");
    for (const double rate : {44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0}) {
        dsp::TruePeakDetector<double> detector;
        KEEL_REQUIRE(detector.prepare(nrt, rate, 1));
        const double high = rate * detector.factor();
        const double bound = -toDb(std::cos(kPi * 20000.0 / high)) + 0.01;
        const auto report = [&](const char* family, double under, double at, double over) {
            std::printf("%.0f,%u,%s,%.4f,%.0f,%.4f,%.4f\n", rate, detector.factor(), family, under, at, over,
                        bound);
            KEEL_CHECK(under <= bound);
            KEEL_CHECK(over <= 0.01);
        };

        // Steady tones whose period is a whole number k of oversampled points keep missing their crests
        // by the same amount; the smallest k with f <= 20 kHz is the worst. Phases in 2 degree steps.
        double under = 0.0;
        double over = 0.0;
        double at = 0.0;
        const auto first = static_cast<std::uint32_t>(std::ceil(high / 20000.0));
        std::vector<std::uint32_t> periods;
        for (std::uint32_t k = first; k < first + 8; ++k) {
            periods.push_back(k);
        }
        for (const std::uint32_t k : {16u, 24u, 32u}) {
            periods.push_back(k);
        }
        for (const std::uint32_t k : periods) {
            const double frequency = high / k;
            for (int degrees = 0; degrees < 360; degrees += 2) {
                std::vector<double> x(352);
                for (std::size_t n = 0; n < x.size(); ++n) {
                    x[n] = std::sin(2.0 * kPi * frequency * static_cast<double>(n) / rate +
                                    degrees * kPi / 180.0);
                }
                const double peak = detectorPeak(detector, x, 96, false);
                if (-toDb(peak) > under) {
                    under = -toDb(peak);
                    at = frequency;
                }
                over = std::max(over, toDb(peak));
            }
        }
        report("aligned_tones", under, at, over);

        // A logarithmic sweep of ordinary tones from 100 Hz to 20 kHz, 12 phases each.
        under = 0.0;
        over = 0.0;
        at = 0.0;
        for (int i = 0; i < 24; ++i) {
            const double frequency = 100.0 * std::pow(200.0, i / 23.0);
            const auto length = static_cast<std::size_t>(std::max(1024.0, 1.5 * rate / frequency)) + 96;
            for (int p = 0; p < 12; ++p) {
                std::vector<double> x(length);
                for (std::size_t n = 0; n < length; ++n) {
                    x[n] = std::sin(2.0 * kPi * frequency * static_cast<double>(n) / rate + p * kPi / 6.0);
                }
                const double peak = detectorPeak(detector, x, 96, false);
                if (-toDb(peak) > under) {
                    under = -toDb(peak);
                    at = frequency;
                }
                over = std::max(over, toDb(peak));
            }
        }
        report("swept_tones", under, at, over);

        // Transients: Kaiser-windowed bursts (256 samples, beta 12, sidelobes near -90 dB) whose main lobe
        // stays below 20 kHz, at 8 sub-sample positions and 4 phases, against the reconstruction.
        under = 0.0;
        over = 0.0;
        at = 0.0;
        constexpr double burst = 256.0;
        const double norm = 1.0 / dsp::besselI0(12.0);
        const double topCarrier = 20000.0 - 4.0 * rate / burst;
        for (int i = 0; i < 10; ++i) {
            const double carrier = 1000.0 * std::pow(topCarrier / 1000.0, i / 9.0);
            for (int position = 0; position < 8; ++position) {
                for (int p = 0; p < 8; p += 2) {
                    const double start = 16.0 + position / 8.0;
                    std::vector<double> x(static_cast<std::size_t>(burst) + 40, 0.0);
                    for (std::size_t n = 0; n < x.size(); ++n) {
                        const double t = static_cast<double>(n) - start;
                        const double u = (t - burst / 2.0) / (burst / 2.0);
                        if (std::abs(u) < 1.0) {
                            const double window = dsp::besselI0(12.0 * std::sqrt(1.0 - u * u)) * norm;
                            x[n] = window *
                                   std::sin(2.0 * kPi * carrier * (t - burst / 2.0) / rate + p * kPi / 4.0);
                        }
                    }
                    const double reference = referencePeak(x);
                    const double peak = detectorPeak(detector, x, 0, true);
                    if (toDb(reference / peak) > under) {
                        under = toDb(reference / peak);
                        at = carrier;
                    }
                    over = std::max(over, toDb(peak / reference));
                }
            }
        }
        report("bursts", under, at, over);
    }
}

KEEL_TEST(dsp_true_peak_ebu_tech_3341_cases_15_to_23) {
    // EBU Tech 3341 (2023) Table 1, signals 15 to 23, at 48 kHz, generated as the document describes.
    // Tolerance +0.2 / -0.4 dB on the maximum true-peak level of the stereo pair.
    base::NonRealtime nrt;
    constexpr double rate = 48000.0;
    dsp::TruePeakDetector<float> detector;
    KEEL_REQUIRE(detector.prepare(nrt, rate, 2));
    const auto measure = [&](const std::vector<double>& signal) {
        std::vector<float> samples(signal.size());
        std::transform(signal.begin(), signal.end(), samples.begin(),
                       [](double v) { return static_cast<float>(v); });
        detector.reset();
        std::vector<float> tail(2 * detector.latency(), 0.0f);
        const auto frames = static_cast<std::uint32_t>(samples.size());
        float peak = 0.0f;
        for (std::uint32_t channel = 0; channel < 2; ++channel) {
            peak = std::max(peak, detector.process(channel, samples.data(), frames));
            peak = std::max(peak,
                            detector.process(channel, tail.data(), static_cast<std::uint32_t>(tail.size())));
        }
        return toDb(static_cast<double>(peak));
    };
    const auto fade = [](std::size_t n, std::size_t size, std::size_t ramp) {
        const std::size_t edge = std::min(n, size - 1 - n);
        return edge >= ramp
                   ? 1.0
                   : 0.5 - 0.5 * std::cos(kPi * static_cast<double>(edge) / static_cast<double>(ramp));
    };

    struct Tone {
        int id;
        double divisor;
        double amplitude;
        double degrees;
        double expected;
    };
    for (const Tone tone :
         {Tone{15, 4.0, 0.5, 0.0, -6.0}, Tone{16, 4.0, 0.5, 45.0, -6.0}, Tone{17, 6.0, 0.5, 60.0, -6.0},
          Tone{18, 8.0, 0.5, 67.5, -6.0}, Tone{19, 4.0, 1.41, 45.0, 3.0}}) {
        // One second, 10 ms raised-cosine fades.
        std::vector<double> signal(48000);
        for (std::size_t n = 0; n < signal.size(); ++n) {
            signal[n] =
                tone.amplitude * fade(n, signal.size(), 480) *
                std::sin(2.0 * kPi * static_cast<double>(n) / tone.divisor + tone.degrees * kPi / 180.0);
        }
        const double reading = measure(signal);
        std::printf("Tech 3341 case %d: %.3f dBTP (expected %.1f +0.2/-0.4)\n", tone.id, reading,
                    tone.expected);
        KEEL_CHECK(reading >= tone.expected - 0.4 && reading <= tone.expected + 0.2);
    }

    // 20..23: at 4 fs, an fs/6 tone of amplitude 0.5 with one period of an fs/4 tone of amplitude 1 inserted
    // at a zero crossing (continuous in phase), low-pass filtered and taken every fourth sample from
    // offsets 0..3. The anti-aliasing filter is a Kaiser-windowed sinc at 4 fs: 2049 taps, beta 10, cutoff
    // 0.45 fs, unit DC gain.
    std::vector<double> synthesis;
    const auto steady = [&](int periods) {
        for (int period = 0; period < periods; ++period) {
            for (int i = 0; i < 24; ++i) {
                synthesis.push_back(0.5 * std::sin(2.0 * kPi * i / 24.0));
            }
        }
    };
    steady(600);
    for (int i = 0; i < 16; ++i) {
        synthesis.push_back(std::sin(2.0 * kPi * i / 16.0));
    }
    steady(600);
    for (std::size_t n = 0; n < synthesis.size(); ++n) {
        synthesis[n] *= fade(n, synthesis.size(), 1920);
    }
    constexpr int radius = 1024;
    const double cutoff = 0.45 / 4.0;
    const double norm = 1.0 / dsp::besselI0(10.0);
    std::vector<double> kernel(2 * radius + 1);
    double sum = 0.0;
    for (int i = -radius; i <= radius; ++i) {
        const double u = static_cast<double>(i) / radius;
        const double window = dsp::besselI0(10.0 * std::sqrt(std::max(0.0, 1.0 - u * u))) * norm;
        const double sinc = i == 0 ? 2.0 * cutoff : std::sin(2.0 * kPi * cutoff * i) / (kPi * i);
        kernel[static_cast<std::size_t>(i + radius)] = sinc * window;
        sum += kernel[static_cast<std::size_t>(i + radius)];
    }
    for (double& tap : kernel) {
        tap /= sum;
    }
    for (int offset = 0; offset < 4; ++offset) {
        std::vector<double> signal;
        for (std::size_t centre = static_cast<std::size_t>(offset); centre < synthesis.size(); centre += 4) {
            double value = 0.0;
            for (int i = -radius; i <= radius; ++i) {
                const auto index = static_cast<std::ptrdiff_t>(centre) + i;
                if (index >= 0 && index < static_cast<std::ptrdiff_t>(synthesis.size())) {
                    value += kernel[static_cast<std::size_t>(i + radius)] *
                             synthesis[static_cast<std::size_t>(index)];
                }
            }
            signal.push_back(value);
        }
        const double reading = measure(signal);
        const double reference = toDb(referencePeak(signal));
        std::printf("Tech 3341 case %d: %.3f dBTP, reconstruction %.3f dB (expected 0.0 +0.2/-0.4)\n",
                    20 + offset, reading, reference);
        KEEL_CHECK(reading >= -0.4 && reading <= 0.2);
    }
}
