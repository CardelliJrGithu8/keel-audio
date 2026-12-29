// Compiled only by sdk_smoke.py as an external SDK consumer, in both configurations.
#include <keel/dsp/adaa_clipper.hpp>
#include <keel/dsp/adaa_waveshaper.hpp>

#include <array>
#include <cmath>
#include <cstdio>

template <class Sample>
bool check(keel::dsp::ClipCurve curve) {
    keel::dsp::AdaaClipper<Sample> clip(curve);
    std::array<Sample, 6> signal{0, Sample{0.5}, 1, 2, 0, -2};
    clip.process(signal.data(), signal.data(), 2);
    clip.process(nullptr, nullptr, 0);
    clip.process(signal.data() + 2, signal.data() + 2, 4);
    const std::array<Sample, 6> hard{0, Sample{0.25}, Sample{0.75}, 1, Sample{0.75}, Sample{-0.75}};
    const std::array<Sample, 6> soft{0, Sample{0.359375}, Sample{0.890625},
                                     1, Sample{0.8125},   Sample{-0.8125}};
    return signal == (curve == keel::dsp::ClipCurve::Hard ? hard : soft);
}

template <class Sample>
bool checkPiecewise() {
    keel::base::NonRealtime nrt;
    keel::dsp::PiecewiseCurve curve;
    const keel::dsp::CurvePoint points[] = {{-3, -1}, {-1, 1}, {0, 0}, {1, -1}, {3, 1}};
    if (!curve.prepare(nrt, points)) {
        return false;
    }
    keel::dsp::AdaaWaveshaper<Sample> unit;
    if (!unit.prepare(nrt, curve)) {
        return false;
    }
    std::array<Sample, 6> signal{0, Sample{.5}, 1, 2, 0, -2};
    unit.process(signal.data(), signal.data(), 2);
    unit.process(nullptr, nullptr, 0);
    unit.process(signal.data() + 2, signal.data() + 2, 4);
    const std::array<Sample, 6> expected{0, Sample{-.25}, Sample{-.75}, Sample{-.5}, Sample{-.5}, Sample{.5}};
    return signal == expected;
}

template <class Sample>
bool checkCubic() {
    keel::base::NonRealtime nrt;
    keel::dsp::CubicCurve curve;
    const keel::dsp::CurvePoint points[] = {{-1, -1}, {1, 1}};
    if (!curve.prepare(nrt, points)) {
        return false;
    }
    keel::dsp::AdaaWaveshaper<Sample, keel::dsp::CubicCurve> unit;
    if (!unit.prepare(nrt, curve)) {
        return false;
    }
    std::array<Sample, 6> signal{0, Sample{.5}, 1, 2, 0, -2};
    unit.process(signal.data(), signal.data(), 2);
    unit.process(nullptr, nullptr, 0);
    unit.process(signal.data() + 2, signal.data() + 2, 4);
    const std::array<Sample, 6> expected{0, Sample{.359375}, Sample{.890625},
                                         1, Sample{.8125},   Sample{-.8125}};
    for (size_t i = 0; i < signal.size(); ++i) {
        if (std::abs(signal[i] - expected[i]) > 2e-6) {
            return false;
        }
    }
    return true;
}

int main() {
    for (const auto curve : {keel::dsp::ClipCurve::Hard, keel::dsp::ClipCurve::SoftCubic}) {
        if (!check<float>(curve) || !check<double>(curve)) {
            std::puts("ADAA SDK probe failed");
            return 1;
        }
    }
    if (!checkPiecewise<float>() || !checkPiecewise<double>()) {
        std::puts("Piecewise ADAA SDK probe failed");
        return 1;
    }
    if (!checkCubic<float>() || !checkCubic<double>()) {
        std::puts("Cubic curve SDK probe failed");
        return 1;
    }
    std::puts("ADAA SDK: float/double hard/cubic/custom curves, in-place and partitioned processing passed");
    return 0;
}
