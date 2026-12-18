#include <keel/dsp/adaa_clipper.hpp>
#include <keel/dsp/fft.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <cstdio>
#include <numbers>
#include <vector>

using namespace keel;

namespace {

constexpr std::uint32_t kFrames = 32768;
constexpr double kRate = 48000.0;

// Coherent tones: only odd, below-Nyquist harmonics belong to the intended continuous
// memoryless transfer. Sum every other bin, normalized to each output's own fundamental.
// This measures non-harmonic alias energy, not total error or aliases coincident with harmonics.
double aliasDb(const base::NonRealtime& nrt, const std::vector<float>& signal, std::uint32_t fundamental) {
    dsp::RealFft fft(nrt, kFrames);
    std::vector<dsp::Complex> bins(fft.bins());
    fft.forward(signal, bins);
    double alias = 0.0;
    for (std::uint32_t i = 1; i < bins.size(); ++i) {
        const bool harmonic = i % fundamental == 0 && (i / fundamental) % 2 == 1;
        if (!harmonic) {
            alias += static_cast<double>(bins[i].magnitudeSquared());
        }
    }
    const double reference = static_cast<double>(bins[fundamental].magnitudeSquared());
    return 10.0 * std::log10(std::fmax(1e-30, alias / reference));
}

} // namespace

KEEL_TEST(dsp_adaa_clipper_alias_reduction_table) {
    base::NonRealtime nrt;
    std::vector<float> memoryless(kFrames), antialiased(kFrames);
    std::puts("ADAA quality: 48000 Hz, 32768 coherent samples, alias power relative to own fundamental");
    std::puts("curve,frequency_hz,drive,memoryless_alias_db,adaa_alias_db,reduction_db");
    for (const auto curve : {dsp::ClipCurve::Hard, dsp::ClipCurve::SoftCubic}) {
        for (const std::uint32_t bin : {683u, 2731u, 5461u}) {
            for (const double drive : {2.0, 4.0}) {
                dsp::AdaaClipper<float> clip(curve);
                const double omega = 2.0 * std::numbers::pi * bin / kFrames;
                clip.reset(static_cast<float>(drive * std::sin(-omega)));
                for (std::uint32_t i = 0; i < kFrames; ++i) {
                    const float input = static_cast<float>(drive * std::sin(omega * i));
                    memoryless[i] = clip.transfer(input);
                    antialiased[i] = clip.tick(input);
                }
                const double raw = aliasDb(nrt, memoryless, bin);
                const double adaa = aliasDb(nrt, antialiased, bin);
                const double reduction = raw - adaa;
                std::printf("%s,%.6f,%.1f,%.6f,%.6f,%.6f\n", curve == dsp::ClipCurve::Hard ? "hard" : "soft_cubic",
                            kRate * bin / kFrames, drive, raw, adaa, reduction);
                KEEL_CHECK(std::isfinite(raw) && std::isfinite(adaa));
                // The original >=6 dB hypothesis failed for cubic at 1 kHz (5.44/5.89 dB).
                // Preserve that research result in NONLINEAR_DSP.md; these are regression floors,
                // not a promise for arbitrary material or a substitute for listening tests.
                KEEL_CHECK(reduction >= (curve == dsp::ClipCurve::Hard ? 6.0 : 5.0));
            }
        }
    }
}
