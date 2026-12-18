#include <keel/examples/granular_sketch.hpp>

#include <keel/audio/layout.hpp>
#include <keel/dsp/conversions.hpp>
#include <keel/params/mapping.hpp>
#include <keel/params/spec.hpp>
#include <keel/processor/block.hpp>
#include <keel/processor/configure.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/spec.hpp>
#include <keel/render/registry.hpp>
#include <keel/state/tree.hpp>

#include <algorithm>
#include <cmath>
#include <span>

namespace keel::examples {
namespace {

enum Index : std::uint32_t { Density, Size, Pitch, PitchRandom, Spray, Delay, Reverse, Window, Shape, PanRandom, Freeze, Mix, Gain };

const char* const kWindowLabels[] = {"Hann", "Triangle", "Gaussian", "Tukey"};
constexpr dsp::WindowType kWindowTypes[] = {dsp::WindowType::Hann, dsp::WindowType::Triangle, dsp::WindowType::Gaussian,
                                            dsp::WindowType::Tukey};

[[nodiscard]] std::uint32_t choice(float value, std::uint32_t count) noexcept {
    const float rounded = std::round(value);
    if (!(rounded > 0.0f)) {
        return 0;
    }
    return rounded >= static_cast<float>(count - 1) ? count - 1 : static_cast<std::uint32_t>(rounded);
}

[[nodiscard]] bool isControlTick(base::SamplePosition position) noexcept {
    constexpr auto interval = static_cast<base::SamplePosition>(GranularSketch::kControlInterval);
    return position % interval == 0;
}

std::unique_ptr<processor::Instance> makeGranularSketch(const base::NonRealtime& nrt, processor::HostLink& host,
                                                        const render::ControlMap& controls) {
    static_cast<void>(controls);
    return processor::Instance::create<GranularSketch>(nrt, host);
}

grains::Config engineConfig() {
    grains::Config config;
    config.maxGrains = GranularSketch::kMaxGrains;
    config.maxStreams = 1;
    config.maxSources = 1;
    config.outputChannels = GranularSketch::kMaxChannels;
    config.interpolation = grains::Interpolation::Hermite4;
    config.grainsPerPartition = 128;
    return config;
}

} // namespace

const params::Table& GranularSketch::table() {
    static const params::Table kTable = [] {
        params::Table::Builder builder;
        builder.group("Cloud");
        builder.add(params::Spec{.id = kDensityId, .name = "Density", .shortName = "Dens", .unit = "/s",
                                 .mapping = params::Mapping::logarithmic(1.0f, 500.0f), .defaultPlain = 40.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f}, .flags = params::Automatable | params::Modulatable});
        builder.add(params::Spec{.id = kSizeId, .name = "Size", .shortName = "Size", .unit = "ms",
                                 .mapping = params::Mapping::logarithmic(5.0f, 500.0f), .defaultPlain = 80.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f}, .flags = params::Automatable | params::Modulatable});
        // Pitch plus Pitch random (either way) reaches +36 st, a read of eight ring frames per
        // output frame. Grains do not band-limit a read faster than 1x, so up there input above
        // sampleRate / 16 folds back; a product that needs that range clean band-limits its input
        // first (docs/GRAINS.md §5 and §6).
        builder.add(params::Spec{.id = kPitchId, .name = "Pitch", .shortName = "Pitch", .unit = "st",
                                 .mapping = params::Mapping::linear(-24.0f, 24.0f), .defaultPlain = 0.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f}, .flags = params::Automatable | params::Modulatable});
        builder.add(params::Spec{.id = kPitchRandomId, .name = "Pitch random", .shortName = "PRnd", .unit = "st",
                                 .mapping = params::Mapping::linear(0.0f, 12.0f), .defaultPlain = 0.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f}, .flags = params::Automatable | params::Modulatable});
        builder.add(params::Spec{.id = kSprayId, .name = "Spray", .shortName = "Spray", .unit = "ms",
                                 .mapping = params::Mapping::linear(0.0f, 500.0f), .defaultPlain = 50.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f}, .flags = params::Automatable | params::Modulatable});
        builder.add(params::Spec{.id = kDelayId, .name = "Delay", .shortName = "Delay", .unit = "ms",
                                 .mapping = params::Mapping::logarithmic(20.0f, 2000.0f), .defaultPlain = 200.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f}, .flags = params::Automatable | params::Modulatable});
        builder.add(params::Spec{.id = kReverseId, .name = "Reverse", .shortName = "Rev", .unit = "",
                                 .mapping = params::Mapping::linear(0.0f, 1.0f), .defaultPlain = 0.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f}, .flags = params::Automatable | params::Modulatable});
        builder.group("Grain");
        builder.add(params::Spec{.id = kWindowId, .name = "Window", .shortName = "Win", .unit = "",
                                 .mapping = params::Mapping::enumerated(4), .defaultPlain = 0.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f}, .flags = params::Automatable, .enumLabels = kWindowLabels});
        builder.add(params::Spec{.id = kShapeId, .name = "Shape", .shortName = "Shape", .unit = "",
                                 .mapping = params::Mapping::linear(0.0f, 1.0f), .defaultPlain = 0.5f,
                                 .smoothing = {params::Smoothing::None, 0.0f}, .flags = params::Automatable | params::Modulatable});
        builder.add(params::Spec{.id = kPanRandomId, .name = "Pan spread", .shortName = "Pan", .unit = "",
                                 .mapping = params::Mapping::linear(0.0f, 1.0f), .defaultPlain = 0.5f,
                                 .smoothing = {params::Smoothing::None, 0.0f}, .flags = params::Automatable | params::Modulatable});
        builder.group("Output");
        builder.add(params::Spec{.id = kFreezeId, .name = "Freeze", .shortName = "Freeze", .unit = "",
                                 .mapping = params::Mapping::boolean(), .defaultPlain = 0.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f}, .flags = params::Automatable});
        builder.add(params::Spec{.id = kMixId, .name = "Mix", .shortName = "Mix", .unit = "",
                                 .mapping = params::Mapping::linear(0.0f, 1.0f), .defaultPlain = 1.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f}, .flags = params::Automatable | params::Modulatable});
        builder.add(params::Spec{.id = kGainId, .name = "Gain", .shortName = "Gain", .unit = "dB",
                                 .mapping = params::Mapping::linear(-24.0f, 24.0f), .defaultPlain = 0.0f,
                                 .smoothing = {params::Smoothing::Linear, 0.01f},
                                 .flags = params::Automatable | params::Modulatable | params::HostModulatable});
        return builder.build();
    }();
    return kTable;
}

const processor::Spec& GranularSketch::spec() {
    static constexpr audio::ChannelLayout kLayouts[] = {audio::ChannelLayout::stereo(), audio::ChannelLayout::mono()};
    static constexpr processor::BusSpec kBuses[] = {
        processor::BusSpec{"in", processor::BusDirection::Input, processor::BusKind::Main,
                           std::span<const audio::ChannelLayout>(kLayouts), false, processor::BusSpec::kNoPair},
        processor::BusSpec{"out", processor::BusDirection::Output, processor::BusKind::Main,
                           std::span<const audio::ChannelLayout>(kLayouts), false, 0},
    };
    static const processor::Spec kSpec = [] {
        processor::Spec spec;
        spec.id = "org.keel.examples.granular-sketch";
        spec.name = "Keel Granular Sketch";
        spec.vendor = "Keel";
        spec.version = processor::Version{1, 0, 0};
        spec.categories = processor::CategoryAudioEffect;
        spec.capabilities = processor::CapabilityInPlace;
        spec.buses = std::span<const processor::BusSpec>(kBuses);
        spec.parameters = &table();
        spec.stateSchema = state::Schema{"granular-sketch", 1};
        spec.controlInterval = kControlInterval;
        return spec;
    }();
    return kSpec;
}

GranularSketch::GranularSketch() : engine_(engineConfig()) {}

base::Status GranularSketch::configure(const processor::Configure& configure) {
    if (configure.nrt == nullptr) {
        return base::baseError(base::BaseError::InvalidArgument, "GranularSketch: configure needs the NonRealtime token");
    }
    const params::Id ids[13] = {kDensityId, kSizeId,   kPitchId, kPitchRandomId, kSprayId, kDelayId, kReverseId,
                                kWindowId,  kShapeId, kPanRandomId, kFreezeId,  kMixId,   kGainId};
    for (std::uint32_t i = 0; i < 13; ++i) {
        indices_[i] = table().indexOf(ids[i]).value_or(i);
    }
    sampleRate_ = configure.sampleRate;
    std::uint32_t channels = configure.buses.empty() ? 2u : configure.buses[0].layout.channelCount();
    channels_ = channels == 0 ? 1u : (channels > kMaxChannels ? kMaxChannels : channels);
    const base::Status engineStatus =
        engine_.prepare(*configure.nrt, sampleRate_, configure.maxFrames, kControlInterval, kMaxChannels);
    if (!engineStatus.ok()) {
        return engineStatus;
    }
    const auto ringFrames = static_cast<std::uint32_t>(static_cast<double>(kRingSeconds) * static_cast<double>(sampleRate_)) + configure.maxFrames;
    const base::Status ringStatus = ring_.configure(*configure.nrt, channels_, ringFrames);
    if (!ringStatus.ok()) {
        return ringStatus;
    }
    gainDb_.assign(configure.maxFrames, 0.0f);
    engine_.setSeed(kSeed);
    grains::Controls controls;
    controls.maxActiveGrains = kMaxGrains;
    engine_.setControls(controls);
    float defaults[13];
    for (std::uint32_t i = 0; i < 13; ++i) {
        defaults[i] = table().at(indices_[i]).defaultPlain;
    }
    applyControls(defaults);
    reset();
    return base::Status::success();
}

void GranularSketch::reset() noexcept {
    ring_.clear();
    headFrame_ = 0;
    engine_.reset();
    engine_.setSeed(kSeed);
    grains::Controls controls;
    controls.maxActiveGrains = kMaxGrains;
    engine_.setControls(controls);
    frozen_ = false;
}

void GranularSketch::applyControls(const float* v) noexcept {
    grains::StreamControls s;
    s.active = true;
    s.source = 0;
    s.trigger = grains::TriggerMode::Density;
    s.density = std::clamp(v[Density], 0.1f, 2000.0f);
    s.triggerJitter = 0.5f;
    s.positionMode = grains::PositionMode::BehindWriteHead;
    s.position = static_cast<double>(std::clamp(v[Delay], 1.0f, 3000.0f)) * 0.001;
    s.spray = std::clamp(v[Spray], 0.0f, 1000.0f) * 0.001f;
    s.sizeSeconds = std::clamp(v[Size], 1.0f, 1000.0f) * 0.001f;
    s.sizeRandom = 0.2f;
    s.pitchSemitones = v[Pitch];
    s.pitchRandomSemitones = v[PitchRandom];
    s.reverseProbability = std::clamp(v[Reverse], 0.0f, 1.0f);
    s.window = kWindowTypes[choice(v[Window], 4)];
    s.windowShape = std::clamp(v[Shape], 0.0f, 1.0f);
    s.panRandom = std::clamp(v[PanRandom], 0.0f, 1.0f);
    s.gain = 1.0f;
    engine_.setStreamControls(0, s);
    frozen_ = v[Freeze] >= 0.5f;
    mix_ = std::clamp(v[Mix], 0.0f, 1.0f);
}

processor::ProcessStatus GranularSketch::process(processor::Block& block) noexcept {
    if (block.inputs.empty() || block.outputs.empty() || block.frames > gainDb_.size() || channels_ == 0) {
        return processor::ProcessStatus::Error;
    }
    const audio::View<const float> in = block.inputs[0].audio;
    audio::View<float> out = block.outputs[0].audio;
    const std::uint32_t inChannels = std::min(in.numChannels(), channels_);
    const std::uint32_t outChannels = out.numChannels();
    if (inChannels == 0 || outChannels == 0) {
        return processor::ProcessStatus::Continue;
    }
    params::Lane lanes[13];
    for (std::uint32_t i = 0; i < 13; ++i) {
        lanes[i] = block.lane(indices_[i]);
    }
    lanes[Gain].render(std::span<float>(gainDb_.data(), block.frames));

    block.forEachSegment([&](const processor::Segment& segment) noexcept {
        const base::SamplePosition position = block.position + static_cast<base::SamplePosition>(segment.start);
        if (isControlTick(position)) {
            float values[13];
            for (std::uint32_t i = 0; i < 13; ++i) {
                values[i] = lanes[i].at(segment.start);
            }
            applyControls(values);
        }
        // The input enters the ring first (unless frozen), then the cloud reads behind the head.
        const float* inputs[kMaxChannels] = {};
        for (std::uint32_t c = 0; c < inChannels; ++c) {
            inputs[c] = in.data(c) + segment.start;
        }
        if (!frozen_) {
            ring_.write(inputs, segment.length);
            headFrame_ = position + static_cast<base::SamplePosition>(segment.length);
        }
        grains::SourceView ringView = ring_.view();
        ringView.headFrame = headFrame_; // births rewind the head to their own frame (docs/GRAINS.md §3)
        engine_.sources().set(0, ringView);
        audio::View<float> wet = out.slice(segment.start, segment.length);
        engine_.process(wet, position, block.workers, block.rt, block.budgetNanos);
        // Mix with the dry signal read back from the ring: the last frames before the head
        // (frozen: the ring holds the frozen snapshot, so the dry path holds too).
        const grains::SourceView ring = ring_.view();
        const std::int64_t head = ring.writeHead;
        const float dry = 1.0f - mix_;
        for (std::uint32_t c = 0; c < outChannels; ++c) {
            const std::uint32_t source = c < inChannels ? c : 0;
            float* dst = wet.channel(c).data();
            const float* wetSource = wet.channel(c < kMaxChannels ? c : 0).data();
            const float* ringChannel = ring.channels[source];
            for (base::Frames f = 0; f < segment.length; ++f) {
                const std::int64_t at = head - static_cast<std::int64_t>(segment.length) + static_cast<std::int64_t>(f);
                const float drySample = frozen_ ? 0.0f : ringChannel[static_cast<std::uint32_t>(at) & ring.mask];
                dst[f] = wetSource[f] * mix_ + drySample * dry;
            }
        }
    });
    for (std::uint32_t c = 0; c < outChannels; ++c) {
        float* dst = out.data(c);
        for (base::Frames f = 0; f < block.frames; ++f) {
            dst[f] *= dsp::dbToGain(gainDb_[f]);
        }
    }
    return processor::ProcessStatus::Continue;
}

void registerGranularSketch() {
    static bool registered = false;
    if (registered) {
        return;
    }
    registered = true;
    render::registerModel("keel.GranularSketch",
                          "Granular sketch effect: a cloud of grains read from behind the live input's write head "
                          "(parameters: sketch.density, sketch.size, sketch.pitch, sketch.pitchRandom, sketch.spray, "
                          "sketch.delay, sketch.reverse, sketch.window, sketch.shape, sketch.panRandom, sketch.freeze, "
                          "sketch.mix, sketch.gain)",
                          &makeGranularSketch);
}

} // namespace keel::examples
