#include <keel/examples/reference_chain.hpp>

#include <keel/processor/feeds.hpp>

#include <keel/audio/layout.hpp>
#include <keel/params/mapping.hpp>
#include <keel/params/spec.hpp>
#include <keel/processor/block.hpp>
#include <keel/processor/configure.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/spec.hpp>
#include <keel/render/registry.hpp>
#include <keel/state/tree.hpp>

#include <cmath>
#include <span>

namespace keel::examples {
namespace {

const char* const kWaveformLabels[] = {"Sine", "Saw", "Pulse", "Triangle"};
const char* const kModeLabels[] = {"Off", "Low-pass", "Band-pass", "High-pass"};

[[nodiscard]] std::uint32_t choice(float value, std::uint32_t count) noexcept {
    const float rounded = std::round(value);
    if (!(rounded > 0.0f)) {
        return 0;
    }
    return rounded >= static_cast<float>(count - 1) ? count - 1 : static_cast<std::uint32_t>(rounded);
}

[[nodiscard]] bool isControlTick(base::SamplePosition position) noexcept {
    constexpr auto interval = static_cast<base::SamplePosition>(ReferenceChain::kControlInterval);
    const base::SamplePosition remainder = position % interval;
    return remainder == 0;
}

std::unique_ptr<processor::Instance> makeReferenceChain(const base::NonRealtime& nrt, processor::HostLink& host,
                                                        const render::ControlMap& controls) {
    static_cast<void>(controls);
    return processor::Instance::create<ReferenceChain>(nrt, host);
}

} // namespace

const params::Table& ReferenceChain::table() {
    static const params::Table kTable = [] {
        params::Table::Builder builder;
        builder.group("Oscillator");
        builder.add(params::Spec{.id = kWaveformId,
                                 .name = "Waveform",
                                 .shortName = "Wave",
                                 .unit = "",
                                 .mapping = params::Mapping::enumerated(4),
                                 .defaultPlain = 1.0f, // Saw
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable,
                                 .enumLabels = kWaveformLabels});
        builder.add(params::Spec{.id = kFrequencyId,
                                 .name = "Frequency",
                                 .shortName = "Freq",
                                 .unit = "Hz",
                                 .mapping = params::Mapping::logarithmic(kMinFrequency, kMaxFrequency),
                                 .defaultPlain = 220.0f,
                                 .smoothing = {params::Smoothing::Exponential, 0.02f},
                                 .flags = params::Automatable | params::Modulatable});
        builder.group("Gain");
        builder.add(params::Spec{.id = kGainId,
                                 .name = "Gain",
                                 .shortName = "Gain",
                                 .unit = "dB",
                                 .mapping = params::Mapping::linear(kMinGainDb, kMaxGainDb),
                                 .defaultPlain = 0.0f,
                                 .smoothing = {params::Smoothing::Linear, 0.01f},
                                 .flags = params::Automatable | params::Modulatable | params::HostModulatable});
        builder.group("Filter");
        builder.add(params::Spec{.id = kCutoffId,
                                 .name = "Cutoff",
                                 .shortName = "Cutoff",
                                 .unit = "Hz",
                                 .mapping = params::Mapping::logarithmic(kMinFrequency, kMaxFrequency),
                                 .defaultPlain = 2000.0f,
                                 .smoothing = {params::Smoothing::Exponential, 0.02f},
                                 .flags = params::Automatable | params::Modulatable});
        builder.add(params::Spec{.id = kResonanceId,
                                 .name = "Resonance",
                                 .shortName = "Res",
                                 .unit = "Q",
                                 .mapping = params::Mapping::linear(kMinQ, kMaxQ),
                                 .defaultPlain = 0.70710678f,
                                 .smoothing = {params::Smoothing::Exponential, 0.02f},
                                 .flags = params::Automatable | params::Modulatable});
        builder.add(params::Spec{.id = kModeId,
                                 .name = "Filter mode",
                                 .shortName = "Mode",
                                 .unit = "",
                                 .mapping = params::Mapping::enumerated(4),
                                 .defaultPlain = 1.0f, // Low-pass
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable,
                                 .enumLabels = kModeLabels});
        return builder.build();
    }();
    return kTable;
}

const processor::Spec& ReferenceChain::spec() {
    static constexpr audio::ChannelLayout kLayouts[] = {audio::ChannelLayout::stereo(), audio::ChannelLayout::mono()};
    static constexpr processor::BusSpec kBuses[] = {
        processor::BusSpec{"out", processor::BusDirection::Output, processor::BusKind::Main,
                           std::span<const audio::ChannelLayout>(kLayouts), false, processor::BusSpec::kNoPair},
    };
    // An instrument has to be able to receive notes. This model is driven by its frequency
    // parameter and ignores what arrives here, but a plug-in that tells a host it is an instrument
    // and then declares no event input is describing something that cannot be put on a MIDI track.
    // Ableton Live 12.4.5 refused to create it without this port - its log: "plugin has instrument
    // category, but no valid event input bus" (docs/hosts/README.md, 2026-09-18) - and
    // processor::isValid now refuses the same Spec before a host sees it.
    static constexpr processor::NotePortSpec kNotePorts[] = {
        processor::NotePortSpec{"notes", processor::BusDirection::Input,
                                processor::DialectEvents | processor::DialectMidi1, processor::DialectEvents},
    };
    static const processor::Spec kSpec = [] {
        processor::Spec spec;
        spec.id = "org.keel.examples.reference-chain";
        spec.name = "Keel Reference Chain";
        spec.vendor = "Keel";
        spec.version = processor::Version{1, 0, 0};
        spec.categories = processor::CategoryInstrument | processor::CategorySynthesizer;
        spec.buses = std::span<const processor::BusSpec>(kBuses);
        spec.notePorts = std::span<const processor::NotePortSpec>(kNotePorts);
        spec.parameters = &table();
        spec.stateSchema = state::Schema{"reference-chain", 1};
        spec.controlInterval = kControlInterval;
        return spec;
    }();
    return kSpec;
}

base::Status ReferenceChain::configure(const processor::Configure& configure) {
    sampleRate_ = configure.sampleRate;
    waveformIndex_ = table().indexOf(kWaveformId).value_or(0);
    frequencyIndex_ = table().indexOf(kFrequencyId).value_or(1);
    gainIndex_ = table().indexOf(kGainId).value_or(2);
    cutoffIndex_ = table().indexOf(kCutoffId).value_or(3);
    resonanceIndex_ = table().indexOf(kResonanceId).value_or(4);
    modeIndex_ = table().indexOf(kModeId).value_or(5);
    gainDb_.assign(configure.maxFrames, 0.0f);
    // The table defaults, until the first control tick delivers the live values.
    const params::Table& t = table();
    applyControls(t.at(waveformIndex_).defaultPlain, t.at(frequencyIndex_).defaultPlain, t.at(cutoffIndex_).defaultPlain,
                  t.at(resonanceIndex_).defaultPlain, t.at(modeIndex_).defaultPlain);
    reset();
    return base::Status::success();
}

void ReferenceChain::reset() noexcept {
    oscillator_.reset();
    filter_.reset();
}

void ReferenceChain::applyControls(float waveform, float hz, float cutoff, float q, float mode) noexcept {
    oscillator_.setWaveform(static_cast<dsp::Waveform>(choice(waveform, 4)));
    oscillator_.set(static_cast<double>(hz), static_cast<double>(sampleRate_));
    mode_ = static_cast<FilterMode>(choice(mode, 4));
    if (mode_ != FilterMode::Off) {
        filter_.set(static_cast<double>(cutoff), static_cast<double>(q), static_cast<double>(sampleRate_));
    }
}

processor::ProcessStatus ReferenceChain::process(processor::Block& block) noexcept {
    if (block.outputs.empty() || block.frames > gainDb_.size()) {
        return processor::ProcessStatus::Error;
    }
    audio::View<float> out = block.outputs[0].audio;
    if (out.numChannels() == 0) {
        return processor::ProcessStatus::Continue;
    }
    const params::Lane waveform = block.lane(waveformIndex_);
    const params::Lane frequency = block.lane(frequencyIndex_);
    const params::Lane cutoff = block.lane(cutoffIndex_);
    const params::Lane resonance = block.lane(resonanceIndex_);
    const params::Lane mode = block.lane(modeIndex_);
    block.lane(gainIndex_).render(std::span<float>(gainDb_.data(), block.frames));

    float* first = out.data(0);
    block.forEachSegment([&](const processor::Segment& segment) noexcept {
        // Control-rate values are read on the absolute control grid only. A segment also starts
        // at every block boundary and every event frame; reading a lane there would sample the
        // ramp between two ticks at a plan-dependent frame and break RS-12b.
        if (isControlTick(block.position + static_cast<base::SamplePosition>(segment.start))) {
            applyControls(waveform.at(segment.start), frequency.at(segment.start), cutoff.at(segment.start),
                          resonance.at(segment.start), mode.at(segment.start));
        }
        for (Frames f = segment.start; f < segment.end(); ++f) {
            float s = oscillator_.tick() * dsp::dbToGain(gainDb_[f]);
            if (mode_ != FilterMode::Off) {
                const dsp::SvfOut filtered = filter_.tick(s);
                s = mode_ == FilterMode::LowPass ? filtered.lp : (mode_ == FilterMode::BandPass ? filtered.bp : filtered.hp);
            }
            first[f] = s;
        }
    });
    for (std::uint32_t c = 1; c < out.numChannels(); ++c) {
        float* dst = out.data(c);
        for (Frames f = 0; f < block.frames; ++f) {
            dst[f] = first[f];
        }
    }
    if (block.feeds != nullptr && block.frames > 0) {
        // Every channel carries the same signal: one peak and RMS serve them all.
        float peak = 0.0f;
        float sumSquares = 0.0f;
        for (Frames f = 0; f < block.frames; ++f) {
            const float a = first[f] < 0.0f ? -first[f] : first[f];
            peak = a > peak ? a : peak;
            sumSquares += first[f] * first[f];
        }
        processor::MeterSample sample;
        sample.channels = out.numChannels() < processor::MeterSample::kMaxChannels ? out.numChannels()
                                                                                     : processor::MeterSample::kMaxChannels;
        const float rms = std::sqrt(sumSquares / static_cast<float>(block.frames));
        for (std::uint32_t c = 0; c < sample.channels; ++c) {
            sample.peak[c] = peak;
            sample.rms[c] = rms;
        }
        sample.position = block.position;
        block.feeds->meters.publish(sample);
    }
    return processor::ProcessStatus::Continue;
}

void registerReferenceChain() {
    static bool registered = false;
    if (registered) {
        return;
    }
    registered = true;
    render::registerModel("keel.ReferenceChain",
                          "Oscillator -> gain -> filter reference chain (parameters: chain.waveform, chain.frequency, "
                          "chain.gain, chain.cutoff, chain.resonance, chain.mode)",
                          &makeReferenceChain);
}

} // namespace keel::examples
