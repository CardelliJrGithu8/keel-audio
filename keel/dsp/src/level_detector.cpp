#include <keel/dsp/level_detector.hpp>

#include <keel/base/assert.hpp>

namespace keel::dsp {
namespace {

// NaN fails the first comparison and lands on the lower bound.
[[nodiscard]] float clampTime(float seconds, float low, float high) noexcept {
    const float raised = seconds > low ? seconds : low;
    return raised < high ? raised : high;
}

} // namespace

base::Status LevelDetector::prepare(const base::NonRealtime& /*nrt*/, const Config& config) noexcept {
    if (!(config.sampleRate >= kMinSampleRate && config.sampleRate <= kMaxSampleRate)) {
        return base::baseError(base::BaseError::InvalidArgument, "level detector sample rate out of range");
    }
    sampleRate_ = config.sampleRate;
    setSettings(settings_);
    reset();
    return {};
}

void LevelDetector::setSettings(const Settings& settings) noexcept KEEL_RT {
    KEEL_EXPECT(prepared());
    if (!prepared()) {
        return;
    }
    settings_.detection = settings.detection == LevelDetection::Rms ? LevelDetection::Rms : LevelDetection::Peak;
    settings_.attackSeconds = clampTime(settings.attackSeconds, 0.0f, kMaxAttackSeconds);
    settings_.releaseSeconds = clampTime(settings.releaseSeconds, 0.0f, kMaxReleaseSeconds);
    settings_.rmsSeconds = clampTime(settings.rmsSeconds, kMinRmsSeconds, kMaxRmsSeconds);
    detection_ = settings_.detection;
    attack_ = detail::ballisticStep(static_cast<double>(settings_.attackSeconds), sampleRate_);
    release_ = detail::ballisticStep(static_cast<double>(settings_.releaseSeconds), sampleRate_);
    average_ = detail::ballisticStep(static_cast<double>(settings_.rmsSeconds), sampleRate_);
}

} // namespace keel::dsp
