#include <keel/examples/spectral_freeze.hpp>

#include <keel/audio/layout.hpp>
#include <keel/dsp/conversions.hpp>
#include <keel/params/mapping.hpp>
#include <keel/params/spec.hpp>
#include <keel/processor/block.hpp>
#include <keel/processor/configure.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/spec.hpp>
#include <keel/render/registry.hpp>
#include <keel/spectral/operators.hpp>
#include <keel/state/tree.hpp>

#include <cmath>
#include <span>

namespace keel::examples {
namespace {

[[nodiscard]] bool isControlTick(base::SamplePosition position) noexcept {
    constexpr auto interval = static_cast<base::SamplePosition>(SpectralFreeze::kControlInterval);
    return position % interval == 0;
}

std::unique_ptr<processor::Instance> makeSpectralFreeze(const base::NonRealtime& nrt, processor::HostLink& host,
                                                        const render::ControlMap& controls) {
    static_cast<void>(controls);
    return processor::Instance::create<SpectralFreeze>(nrt, host);
}

} // namespace

const params::Table& SpectralFreeze::table() {
    static const params::Table kTable = [] {
        params::Table::Builder builder;
        builder.group("Freeze");
        builder.add(params::Spec{.id = kFreezeId,
                                 .name = "Freeze",
                                 .shortName = "Freeze",
                                 .unit = "",
                                 .mapping = params::Mapping::boolean(),
                                 .defaultPlain = 0.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable});
        builder.add(params::Spec{.id = kMixId,
                                 .name = "Mix",
                                 .shortName = "Mix",
                                 .unit = "",
                                 .mapping = params::Mapping::linear(0.0f, 1.0f),
                                 .defaultPlain = 1.0f,
                                 .smoothing = {params::Smoothing::Linear, 0.02f},
                                 .flags = params::Automatable | params::Modulatable});
        builder.add(params::Spec{.id = kShiftId,
                                 .name = "Pitch shift",
                                 .shortName = "Shift",
                                 .unit = "st",
                                 .mapping = params::Mapping::linear(-kMaxShiftSemitones, kMaxShiftSemitones),
                                 .defaultPlain = 0.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable | params::Modulatable});
        builder.group("Output");
        builder.add(params::Spec{.id = kGainId,
                                 .name = "Gain",
                                 .shortName = "Gain",
                                 .unit = "dB",
                                 .mapping = params::Mapping::linear(kMinGainDb, kMaxGainDb),
                                 .defaultPlain = 0.0f,
                                 .smoothing = {params::Smoothing::Linear, 0.01f},
                                 .flags = params::Automatable | params::Modulatable | params::HostModulatable});
        return builder.build();
    }();
    return kTable;
}

const processor::Spec& SpectralFreeze::spec() {
    static constexpr audio::ChannelLayout kLayouts[] = {audio::ChannelLayout::stereo(), audio::ChannelLayout::mono()};
    static constexpr processor::BusSpec kBuses[] = {
        processor::BusSpec{"in", processor::BusDirection::Input, processor::BusKind::Main,
                           std::span<const audio::ChannelLayout>(kLayouts), false, processor::BusSpec::kNoPair},
        processor::BusSpec{"out", processor::BusDirection::Output, processor::BusKind::Main,
                           std::span<const audio::ChannelLayout>(kLayouts), false, 0},
    };
    static const processor::Spec kSpec = [] {
        processor::Spec spec;
        spec.id = "org.keel.examples.spectral-freeze";
        spec.name = "Keel Spectral Freeze";
        spec.vendor = "Keel";
        spec.version = processor::Version{1, 0, 0};
        spec.categories = processor::CategoryAudioEffect;
        spec.capabilities = processor::CapabilityLatency | processor::CapabilityInPlace;
        spec.buses = std::span<const processor::BusSpec>(kBuses);
        spec.parameters = &table();
        spec.stateSchema = state::Schema{"spectral-freeze", 1};
        spec.controlInterval = kControlInterval;
        return spec;
    }();
    return kSpec;
}

base::Status SpectralFreeze::configure(const processor::Configure& configure) {
    freezeIndex_ = table().indexOf(kFreezeId).value_or(0);
    mixIndex_ = table().indexOf(kMixId).value_or(1);
    shiftIndex_ = table().indexOf(kShiftId).value_or(2);
    gainIndex_ = table().indexOf(kGainId).value_or(3);
    std::uint32_t channels = configure.buses.empty() ? 2u : configure.buses[0].layout.channelCount();
    channels = channels == 0 ? 1u : (channels > kMaxChannels ? kMaxChannels : channels);
    spectral::StftConfig stftConfig;
    stftConfig.fftSize = kFftSize;
    stftConfig.hop = kHop;
    stftConfig.channels = channels;
    if (configure.nrt == nullptr) {
        return base::baseError(base::BaseError::InvalidArgument, "SpectralFreeze: configure needs the NonRealtime token");
    }
    const base::Status stftStatus = stft_.configure(*configure.nrt, stftConfig);
    if (!stftStatus.ok()) {
        return stftStatus;
    }
    channels_.clear();
    channels_.resize(channels);
    for (Channel& ch : channels_) {
        const base::Status status = ch.vocoder.configure(*configure.nrt, kFftSize, kHop);
        if (!status.ok()) {
            return status;
        }
        const std::uint32_t bins = stft_.bins();
        ch.magnitude.assign(bins, 0.0f);
        ch.frequency.assign(bins, 0.0f);
        ch.heldMagnitude.assign(bins, 0.0f);
        ch.heldFrequency.assign(bins, 0.0f);
        ch.heldPhase.assign(bins, 0.0f);
        ch.shiftedMagnitude.assign(bins, 0.0f);
        ch.shiftedFrequency.assign(bins, 0.0f);
        ch.shiftedPhase.assign(bins, 0.0f);
        ch.shiftedFrom.assign(bins, 0);
        ch.shiftedTo.assign(bins, 0);
        ch.wet.assign(bins, dsp::Complex{});
    }
    scratch_.assign(configure.maxFrames, 0.0f);
    const params::Table& t = table();
    applyControls(t.at(freezeIndex_).defaultPlain, t.at(mixIndex_).defaultPlain, t.at(shiftIndex_).defaultPlain,
                  t.at(gainIndex_).defaultPlain);
    reset();
    return base::Status::success();
}

void SpectralFreeze::reset() noexcept {
    stft_.reset();
    for (Channel& ch : channels_) {
        ch.vocoder.reset();
        ch.captured = false;
    }
}

void SpectralFreeze::applyControls(float freeze, float mix, float shiftSemitones, float gainDb) noexcept {
    static_cast<void>(gainDb); // the gain is a per-sample lane
    frozen_ = freeze >= 0.5f;
    mix_ = mix < 0.0f ? 0.0f : (mix > 1.0f ? 1.0f : mix);
    ratio_ = shiftSemitones == 0.0f ? 1.0f : std::exp2(shiftSemitones / 12.0f);
}

void SpectralFreeze::handleFrame(void* context, std::uint32_t channel, std::span<dsp::Complex> bins) noexcept {
    auto* self = static_cast<SpectralFreeze*>(context);
    Channel& ch = self->channels_[channel];
    ch.vocoder.analyse(bins, ch.magnitude, ch.frequency);
    if (self->frozen_) {
        if (!ch.captured) {
            ch.heldMagnitude = ch.magnitude; // same size: no allocation
            ch.heldFrequency = ch.frequency;
            const std::span<const float> phase = ch.vocoder.analysisPhase();
            for (std::size_t k = 0; k < ch.heldPhase.size() && k < phase.size(); ++k) {
                ch.heldPhase[k] = phase[k];
            }
            ch.captured = true;
        }
    } else {
        ch.captured = false;
        if (self->ratio_ == 1.0f) {
            return; // the identity: the live frame passes through untouched
        }
    }
    const std::vector<float>& magnitude = self->frozen_ ? ch.heldMagnitude : ch.magnitude;
    const std::vector<float>& frequency = self->frozen_ ? ch.heldFrequency : ch.frequency;
    const std::span<const float> phase = self->frozen_ ? std::span<const float>(ch.heldPhase) : ch.vocoder.analysisPhase();
    if (self->ratio_ != 1.0f) {
        spectral::scaleSpectrum(magnitude, frequency, phase, self->ratio_, ch.shiftedMagnitude, ch.shiftedFrequency,
                                ch.shiftedPhase, ch.shiftedFrom, ch.shiftedTo);
        // The maps keep a moved partial on its own synthesis phase, so a stereo pair keeps its image, and
        // give the lobes a pitch shift merges one phase. Their claims are weighed by the magnitudes of the
        // frame that moved, held or live.
        ch.vocoder.synthesise(ch.shiftedMagnitude, ch.shiftedFrequency, ch.wet, ch.shiftedPhase, {}, ch.shiftedFrom,
                              ch.shiftedTo, magnitude);
    } else {
        ch.vocoder.synthesise(magnitude, frequency, ch.wet, phase);
    }
    const float wet = self->mix_;
    const float dry = 1.0f - wet;
    for (std::size_t k = 0; k < bins.size() && k < ch.wet.size(); ++k) {
        bins[k].re = dry * bins[k].re + wet * ch.wet[k].re;
        bins[k].im = dry * bins[k].im + wet * ch.wet[k].im;
    }
}

processor::ProcessStatus SpectralFreeze::process(processor::Block& block) noexcept {
    if (block.inputs.empty() || block.outputs.empty() || block.frames > scratch_.size() || channels_.empty()) {
        return processor::ProcessStatus::Error;
    }
    const audio::View<const float> in = block.inputs[0].audio;
    audio::View<float> out = block.outputs[0].audio;
    std::uint32_t channels = in.numChannels() < out.numChannels() ? in.numChannels() : out.numChannels();
    if (channels > channels_.size()) {
        channels = static_cast<std::uint32_t>(channels_.size());
    }
    if (channels == 0) {
        return processor::ProcessStatus::Continue;
    }
    const params::Lane freeze = block.lane(freezeIndex_);
    const params::Lane mix = block.lane(mixIndex_);
    const params::Lane shift = block.lane(shiftIndex_);
    block.lane(gainIndex_).render(std::span<float>(scratch_.data(), block.frames));

    const spectral::FrameHandler handler{&SpectralFreeze::handleFrame, this};
    const float* inputs[kMaxChannels] = {};
    float* outputs[kMaxChannels] = {};
    block.forEachSegment([&](const processor::Segment& segment) noexcept {
        if (isControlTick(block.position + static_cast<base::SamplePosition>(segment.start))) {
            applyControls(freeze.at(segment.start), mix.at(segment.start), shift.at(segment.start), 0.0f);
        }
        for (std::uint32_t c = 0; c < channels; ++c) {
            inputs[c] = in.data(c) + segment.start;
            outputs[c] = out.data(c) + segment.start;
        }
        stft_.process(inputs, outputs, segment.length, handler);
    });
    for (std::uint32_t c = 0; c < channels; ++c) {
        float* dst = out.data(c);
        for (base::Frames f = 0; f < block.frames; ++f) {
            dst[f] *= dsp::dbToGain(scratch_[f]);
        }
    }
    // Output channels beyond the processed ones (a mono input into a stereo output) copy the first.
    for (std::uint32_t c = channels; c < out.numChannels(); ++c) {
        float* dst = out.data(c);
        const float* src = out.data(0);
        for (base::Frames f = 0; f < block.frames; ++f) {
            dst[f] = src[f];
        }
    }
    return processor::ProcessStatus::Continue;
}

void registerSpectralFreeze() {
    static bool registered = false;
    if (registered) {
        return;
    }
    registered = true;
    render::registerModel("keel.SpectralFreeze",
                          "Spectral freeze effect over a 2048-point STFT (parameters: freeze.freeze, freeze.mix, "
                          "freeze.shift, freeze.gain); latency 2047 frames",
                          &makeSpectralFreeze);
}

} // namespace keel::examples
