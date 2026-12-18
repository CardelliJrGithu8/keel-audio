#include <keel/examples/poly_synth.hpp>

#include "poly_synth_presets.hpp"

#include <keel/dsp/conversions.hpp>
#include <keel/events/event.hpp>
#include <keel/processor/feeds.hpp>
#include <keel/processor/instance.hpp>
#include <keel/render/registry.hpp>
#include <keel/state/tree.hpp>

#include <algorithm>
#include <cmath>

namespace keel::examples {

namespace {

constexpr const char* kWaveformLabels[] = {"Sine", "Saw", "Pulse", "Triangle"}; // dsp::Waveform order

/// The first control tick at or after `position`: events land on the grid there, in every block plan.
[[nodiscard]] std::int64_t ceilDiv(std::int64_t a, std::int64_t b) noexcept {
    const std::int64_t q = a / b;
    return (a % b != 0 && ((a < 0) == (b < 0))) ? q + 1 : q;
}

[[nodiscard]] bool onGrid(base::SamplePosition position) noexcept { return position % PolySynth::kControlInterval == 0; }

[[nodiscard]] float keyToHz(float key) noexcept { return 440.0f * std::exp2((key - 69.0f) / 12.0f); }

std::unique_ptr<processor::Instance> makePolySynth(const base::NonRealtime& nrt, processor::HostLink& host,
                                                   const render::ControlMap& controls) {
    static_cast<void>(controls);
    return processor::Instance::create<PolySynth>(nrt, host);
}

} // namespace

const params::Table& PolySynth::table() {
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
        builder.add(params::Spec{.id = kUnisonId,
                                 .name = "Unison",
                                 .shortName = "Uni",
                                 .unit = "voices",
                                 .mapping = params::Mapping::discrete(1.0f, 4.0f, 4),
                                 .defaultPlain = 1.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable});
        builder.add(params::Spec{.id = kDetuneId,
                                 .name = "Detune",
                                 .shortName = "Det",
                                 .unit = "cents",
                                 .mapping = params::Mapping::linear(0.0f, 50.0f),
                                 .defaultPlain = 12.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable});
        builder.add(params::Spec{.id = kSpreadId,
                                 .name = "Spread",
                                 .shortName = "Sprd",
                                 .unit = "",
                                 .mapping = params::Mapping::linear(0.0f, 1.0f),
                                 .defaultPlain = 0.6f,
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable});
        builder.group("Filter");
        builder.add(params::Spec{.id = kCutoffId,
                                 .name = "Cutoff",
                                 .shortName = "Cut",
                                 .unit = "Hz",
                                 .mapping = params::Mapping::logarithmic(20.0f, 20000.0f),
                                 .defaultPlain = 3000.0f,
                                 .smoothing = {params::Smoothing::Exponential, 0.02f},
                                 .flags = params::Automatable | params::Modulatable | params::HostModulatable});
        builder.add(params::Spec{.id = kResonanceId,
                                 .name = "Resonance",
                                 .shortName = "Res",
                                 .unit = "Q",
                                 .mapping = params::Mapping::linear(0.5f, 10.0f),
                                 .defaultPlain = 0.70710678f,
                                 .smoothing = {params::Smoothing::Exponential, 0.02f},
                                 .flags = params::Automatable | params::Modulatable});
        builder.add(params::Spec{.id = kFilterEnvId,
                                 .name = "Filter env",
                                 .shortName = "FEnv",
                                 .unit = "oct",
                                 .mapping = params::Mapping::linear(-4.0f, 4.0f),
                                 .defaultPlain = 2.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable | params::Modulatable});
        builder.group("Envelope");
        builder.add(params::Spec{.id = kAttackId,
                                 .name = "Attack",
                                 .shortName = "Att",
                                 .unit = "s",
                                 .mapping = params::Mapping::skewed(0.001f, 5.0f, 3.0f),
                                 .defaultPlain = 0.005f,
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable});
        builder.add(params::Spec{.id = kDecayId,
                                 .name = "Decay",
                                 .shortName = "Dec",
                                 .unit = "s",
                                 .mapping = params::Mapping::skewed(0.001f, 5.0f, 3.0f),
                                 .defaultPlain = 0.2f,
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable});
        builder.add(params::Spec{.id = kSustainId,
                                 .name = "Sustain",
                                 .shortName = "Sus",
                                 .unit = "",
                                 .mapping = params::Mapping::linear(0.0f, 1.0f),
                                 .defaultPlain = 0.7f,
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable});
        builder.add(params::Spec{.id = kReleaseId,
                                 .name = "Release",
                                 .shortName = "Rel",
                                 .unit = "s",
                                 .mapping = params::Mapping::skewed(0.001f, 10.0f, 3.0f),
                                 .defaultPlain = 0.3f,
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable});
        builder.group("Output");
        builder.add(params::Spec{.id = kGainId,
                                 .name = "Gain",
                                 .shortName = "Gain",
                                 .unit = "dB",
                                 .mapping = params::Mapping::linear(-60.0f, 12.0f),
                                 .defaultPlain = -9.0f,
                                 .smoothing = {params::Smoothing::Linear, 0.01f},
                                 .flags = params::Automatable | params::Modulatable | params::HostModulatable});
        return builder.build();
    }();
    return kTable;
}

const processor::Spec& PolySynth::spec() {
    static constexpr audio::ChannelLayout kLayouts[] = {audio::ChannelLayout::stereo()};
    static constexpr processor::BusSpec kBuses[] = {
        processor::BusSpec{"out", processor::BusDirection::Output, processor::BusKind::Main, std::span<const audio::ChannelLayout>(kLayouts),
                           false, processor::BusSpec::kNoPair},
    };
    static constexpr processor::NotePortSpec kNotePorts[] = {
        processor::NotePortSpec{"notes", processor::BusDirection::Input,
                                processor::DialectEvents | processor::DialectMidi1 | processor::DialectMpe, processor::DialectEvents},
    };
    static constexpr processor::ControllerPage kControllerPages[] = {
        {0x1001, "Performance", "Main", {kCutoffId, kResonanceId, kFilterEnvId, kGainId,
                                        kAttackId, kReleaseId, kDetuneId, kSpreadId}},
        {0x1002, "Oscillator", "Sound", {kWaveformId, kUnisonId, kDetuneId, kSpreadId}},
        {0x1003, "Envelope", "Sound", {kAttackId, kDecayId, kSustainId, kReleaseId, kFilterEnvId}},
    };
    static const processor::Spec kSpec = [] {
        processor::Spec spec;
        spec.id = "org.keel.examples.poly-synth";
        spec.name = "Keel Poly Synth";
        spec.vendor = "Keel";
        spec.version = processor::Version{1, 0, 0};
        spec.categories = processor::CategoryInstrument | processor::CategorySynthesizer;
        spec.capabilities = processor::CapabilityTail | processor::CapabilityPerNoteModulation;
        spec.buses = std::span<const processor::BusSpec>(kBuses);
        spec.notePorts = std::span<const processor::NotePortSpec>(kNotePorts);
        spec.parameters = &table();
        spec.stateSchema = state::Schema{"poly-synth", 1};
        spec.controlInterval = kControlInterval;
        spec.controllerPages = kControllerPages;
        return spec;
    }();
    return kSpec;
}

PolySynth::PolySynth() { buildDefaultMatrix(); }

std::span<const presets::FactoryPreset> PolySynth::factoryPresets() {
    static const std::vector<presets::FactoryPreset> kTable = [] {
        namespace table = keel::resources::poly_synth_presets;
        std::vector<presets::FactoryPreset> out;
        for (std::size_t i = 0; i < table::count(); ++i) {
            const table::Entry& entry = table::at(i);
            out.push_back(presets::factoryPreset(entry.name, entry.data, entry.size, "Factory"));
        }
        return out;
    }();
    return kTable;
}

std::vector<mod::SourceSpec> PolySynth::defaultSources() {
    mod::SourceSpec mseg = mod::SourceSpec::mseg("MSEG", {{0.0f, 0.0f, 0.0f}, {0.05f, 1.0f, 0.5f}, {0.25f, 0.6f, -0.3f}, {0.7f, 0.0f, 0.0f}});
    mseg.sustainPoint = 2;
    return {mod::SourceSpec::envelope("Amp envelope", 0.005f, 0.2f, 0.7f, 0.3f),    // kAmpEnvelope
            mod::SourceSpec::envelope("Filter envelope", 0.005f, 0.2f, 0.7f, 0.3f), // kFilterEnvelope
            mod::SourceSpec::lfo("LFO", mod::LfoShape::Sine, 5.0f),                // kLfo
            mod::SourceSpec::note("Velocity", mod::NoteValue::Velocity),            // kVelocity
            mseg};                                                                  // kMseg
}

void PolySynth::buildDefaultMatrix() {
    matrix_.clear();
    for (mod::SourceSpec& source : defaultSources()) {
        static_cast<void>(matrix_.addSource(std::move(source)));
    }
    const std::uint32_t cutoff = table().indexOf(kCutoffId).value_or(0);
    static_cast<void>(matrix_.addConnection(mod::Connection{kVelocity, cutoff, 0.15f, mod::Polarity::Unipolar, mod::Curve::Linear, 0.0f, true}));
    static_cast<void>(matrix_.addConnection(mod::Connection{kLfo, cutoff, 0.03f, mod::Polarity::Bipolar, mod::Curve::Linear, 0.0f, true}));
}

base::Status PolySynth::configure(const processor::Configure& configure) {
    // A worker may still touch the voices, the history and the set: free nothing under it.
    if (tasks_.referenced()) {
        return base::baseError(base::BaseError::Busy,
                               "PolySynth::configure: a chunk job of this synth is still running");
    }
    sampleRate_ = configure.sampleRate;
    const params::Table& t = table();
    waveformIndex_ = t.indexOf(kWaveformId).value_or(0);
    cutoffIndex_ = t.indexOf(kCutoffId).value_or(0);
    cutoffSpec_ = &t.at(cutoffIndex_);
    resonanceIndex_ = t.indexOf(kResonanceId).value_or(0);
    attackIndex_ = t.indexOf(kAttackId).value_or(0);
    decayIndex_ = t.indexOf(kDecayId).value_or(0);
    sustainIndex_ = t.indexOf(kSustainId).value_or(0);
    releaseIndex_ = t.indexOf(kReleaseId).value_or(0);
    filterEnvIndex_ = t.indexOf(kFilterEnvId).value_or(0);
    unisonIndex_ = t.indexOf(kUnisonId).value_or(0);
    detuneIndex_ = t.indexOf(kDetuneId).value_or(0);
    spreadIndex_ = t.indexOf(kSpreadId).value_or(0);
    gainIndex_ = t.indexOf(kGainId).value_or(0);
    mod::RuntimeConfig runtimeConfig;
    runtimeConfig.sampleRate = sampleRate_;
    runtimeConfig.controlInterval = kControlInterval;
    runtimeConfig.maxVoices = kVoices;
    runtimeConfig.paramCount = t.size();
    runtimeConfig.seed = 0x506F6C79u;
    runtime_ = std::make_unique<mod::Runtime>(nrt_, runtimeConfig);
    voices::Pool::Config poolConfig;
    poolConfig.capacity = kVoices;
    poolConfig.policy = voices::StealPolicy::Oldest;
    poolConfig.unison = 1;
    pool_.configure(nrt_, poolConfig);
    pool_.attach(runtime_.get());
    history_.configure(nrt_, configure.maxFrames, kControlInterval, kVoices);
    voices_.assign(kVoices, Voice{});
    batches_.assign(kChunks, detail::VoiceBatch{});
    gainDb_.assign(configure.maxFrames, 0.0f);
    for (std::uint32_t c = 0; c < kChunks; ++c) {
        chunkMix_[c][0].assign(configure.maxFrames, 0.0f);
        chunkMix_[c][1].assign(configure.maxFrames, 0.0f);
    }
    KEEL_TRY(tasks_.configure(nrt_, kChunks, {})); // independent chunks: one level
    // Block::forEachSegment cuts at every tick and every event frame, and a segment is at least a
    // frame long, so a block has at most maxFrames segments whatever its stream carries. The table
    // was sized for the adapters' 1024 events once, and a larger stream (the offline renderer's
    // holds the whole timeline) ran it out: the segments past its end rendered as silence.
    segments_.assign(configure.maxFrames, SegmentSpan{});
    segmentCount_ = 0;
    jobFrames_ = 0;
    stats_ = Stats{};
    appliedAttack_ = -1.0f;
    KEEL_TRY(commitMatrix());
    reset(); // nothing references the set: everything resets now, a late job's state included
    return base::Status::success();
}

base::Status PolySynth::commitMatrix() {
    if (runtime_ == nullptr) {
        return base::baseError(base::BaseError::NotPrepared, "configure before committing the matrix");
    }
    auto plan = matrix_.compile(nrt_, table(), mod::PlanConfig{sampleRate_, kControlInterval});
    if (!plan.ok()) {
        return plan.error();
    }
    static_cast<void>(runtime_->publish(std::move(plan.value())));
    static_cast<void>(runtime_->reclaim());
    return base::Status::success();
}

void PolySynth::reset() noexcept {
    pool_.releaseAll();
    if (runtime_ != nullptr) {
        runtime_->reset(); // releaseAll only gates the modulation envelopes off
    }
    if (lateJob_ && tasks_.busy()) {
        // A task of the job that did not complete may still read the history and render the
        // voices: they are reset when it lets go.
        resetPending_ = true;
        return;
    }
    lateJob_ = false;
    blockHeld_ = false;
    resetPending_ = false;
    history_.clear();
    resetVoices();
}

void PolySynth::resetVoices() noexcept {
    for (Voice& v : voices_) {
        v.oscillator.reset();
        v.filter.reset();
        v.sounding = false;
        v.amplitude = 0.0f;
        v.sequence = 0;
    }
    for (detail::VoiceBatch& batch : batches_) {
        for (int lane = 0; lane < detail::VoiceBatch::kLanes; ++lane) {
            batch.oscillator.reset(lane);
            batch.filter.reset(lane);
            batch.left[lane] = 0.0f;
            batch.right[lane] = 0.0f;
        }
    }
}

void PolySynth::prepareBlock(processor::Block& block) noexcept {
    if (runtime_ == nullptr) {
        return;
    }
    // After a chunk job that did not complete, a task of it may still be inside, reading the
    // segment table and the history and writing the voices (docs/MULTICORE.md §4). The block is
    // held while one is; the first block after the last has left takes them back. Decided once,
    // here, before anything of the block is written.
    holding_ = false;
    if (lateJob_) {
        if (tasks_.busy()) {
            hold();
        } else {
            reclaim();
        }
    }
    runtime_->beginBlock();
    if (!holding_) {
        history_.beginBlock();
    }
    pipeline_ = block.params;
    // The block's transport is the one at frame 0; a Transport event in the stream is a change
    // later in the block (the CLAP adapter's in-block transport events), so it is applied after and
    // wins for this block, as it did when the adapter handed the last event over as the block's.
    if (block.transport != nullptr && block.transport->hasTempo) {
        runtime_->setTempo(block.transport->bpm);
    }
    if (block.eventsIn != nullptr) {
        for (const events::Event& e : *block.eventsIn) {
            const std::int64_t tickIndex = ceilDiv(block.position + static_cast<std::int64_t>(e.frame), kControlInterval);
            switch (e.kind) {
            case events::EventKind::NoteOn:
            case events::EventKind::NoteOff:
            case events::EventKind::NoteChoke:
            case events::EventKind::NoteExpression:
                static_cast<void>(pool_.handle(e, tickIndex));
                break;
            case events::EventKind::Midi1: {
                const std::uint8_t status = e.midi1.status();
                if (status == 0xB0) {
                    runtime_->controller(e.midi1.bytes[1] & 0x7F, static_cast<float>(e.midi1.bytes[2] & 0x7F) / 127.0f, tickIndex);
                } else if (status == 0xD0) {
                    runtime_->controller(mod::kControllerAfterTouch, static_cast<float>(e.midi1.bytes[1] & 0x7F) / 127.0f, tickIndex);
                    static_cast<void>(pool_.handle(e, tickIndex));
                } else if (status == 0xE0) {
                    const std::uint32_t bend = (static_cast<std::uint32_t>(e.midi1.bytes[2] & 0x7F) << 7) | (e.midi1.bytes[1] & 0x7F);
                    runtime_->controller(mod::kControllerPitchBend, static_cast<float>(bend) / 16383.0f, tickIndex);
                }
                break;
            }
            case events::EventKind::Transport:
                runtime_->setTempo(e.transport.hasTempo ? e.transport.bpm : 120.0);
                break;
            default:
                break;
            }
        }
    }
}

void PolySynth::applyControls() noexcept {
    // Unsmoothed parameters: the pipeline's target is their value at this tick, automation
    // included, so notes landing now and the envelopes advancing now use the tick's values.
    if (pipeline_ == nullptr) {
        return;
    }
    pool_.setUnison(static_cast<std::uint32_t>(std::lround(pipeline_->value(unisonIndex_))), pipeline_->value(detuneIndex_),
                    pipeline_->value(spreadIndex_));
    const float attack = pipeline_->value(attackIndex_);
    const float decay = pipeline_->value(decayIndex_);
    const float sustain = pipeline_->value(sustainIndex_);
    const float release = pipeline_->value(releaseIndex_);
    if (attack != appliedAttack_ || decay != appliedDecay_ || sustain != appliedSustain_ || release != appliedRelease_) {
        runtime_->setEnvelopeTimes(kAmpEnvelope, attack, decay, sustain, release);
        runtime_->setEnvelopeTimes(kFilterEnvelope, attack, decay, sustain * 0.5f, release);
        appliedAttack_ = attack;
        appliedDecay_ = decay;
        appliedSustain_ = sustain;
        appliedRelease_ = release;
    }
}

void PolySynth::modulate(const params::Tick& tick, params::ModulationInput& input) noexcept {
    if (runtime_ == nullptr) {
        return;
    }
    applyControls();
    static_cast<void>(pool_.tick(tick.index));    // the tick's events land: voices allocate and release
    runtime_->tick(tick, input, pool_.slots()); // envelopes gate and advance, sources evaluate
    // Voices whose release ended return to the pool here, at the tick, so the next note's
    // allocation sees the same pool in every block plan.
    for (std::uint32_t v = 0; v < kVoices; ++v) {
        if (pool_.active(v) && !pool_.held(v) && !runtime_->voiceEnvelopeActive(kAmpEnvelope, v)) {
            pool_.finished(v);
        }
    }
    recordTick(tick.frame);
}

void PolySynth::hold() noexcept {
    holding_ = true;
    blockHeld_ = true;
    ++stats_.heldBlocks;
}

void PolySynth::reclaim() noexcept {
    lateJob_ = false;
    ++stats_.reclaims;
    if (resetPending_) {
        history_.clear();
        resetVoices();
    } else {
        // A voice that missed frames (its chunk stopped part-way, or never ran, or a block was
        // held) is silent until its next tick, where applyTick starts its oscillator and filter
        // from rest as for a new note; every other voice plays on as if the job had completed.
        for (std::uint32_t c = 0; c < kChunks; ++c) {
            if (!blockHeld_ && chunkRendered_[c]) {
                continue;
            }
            detail::VoiceBatch& batch = batches_[c];
            const std::uint32_t firstVoice = c * (kVoices / kChunks);
            for (std::uint32_t v = firstVoice; v < firstVoice + kVoices / kChunks; ++v) {
                Voice& voice = voices_[v];
                if (!voice.sounding) {
                    continue;
                }
                const int lane = static_cast<int>(v - firstVoice);
                voice.sounding = false;
                voice.amplitude = 0.0f;
                batch.left[lane] = 0.0f;
                batch.right[lane] = 0.0f;
                ++stats_.restartedVoices;
            }
        }
    }
    // The history needs nothing back: a voice reads it only at a tick of the block it renders,
    // which records its own row, so the carry of the blocks held in between is never read.
    blockHeld_ = false;
    resetPending_ = false;
}

void PolySynth::recordTick(Frames frame) noexcept {
    // While a late job holds the history, the tick is recorded into a row of its own, which
    // nothing reads: only the levels it reports to the pool count, so that stealing chooses as it
    // would have.
    const std::span<VoiceTick> row =
        holding_ ? std::span<VoiceTick>(holdRow_, kVoices) : history_.push(frame);
    for (std::uint32_t v = 0; v < kVoices && v < row.size(); ++v) {
        const mod::VoiceSlot& slot = pool_.slot(v);
        VoiceTick& rec = row[v];
        if (!slot.active) {
            rec = VoiceTick{};
            continue;
        }
        const voices::Voice& info = pool_.voice(v);
        const float tuning = slot.expression[static_cast<int>(events::ExpressionKind::Tuning)];
        const float velocityGain = 0.2f + 0.8f * slot.velocity * slot.velocity;
        const float volume = std::clamp(slot.expression[static_cast<int>(events::ExpressionKind::Volume)], 0.0f, 4.0f);
        rec.active = true;
        rec.sequence = slot.sequence;
        rec.hz = keyToHz(slot.key + tuning + info.detuneSemitones);
        rec.cutoffMod = runtime_->voiceModulation(cutoffIndex_, v);
        rec.filterEnv = runtime_->voiceSource(kFilterEnvelope, v);
        rec.amplitude = runtime_->voiceSource(kAmpEnvelope, v) * velocityGain * volume / static_cast<float>(info.unisonCount);
        rec.pan = std::clamp(info.pan + (slot.expression[static_cast<int>(events::ExpressionKind::Pan)] - 0.5f), 0.0f, 1.0f);
        // The level Quietest would steal by, reported at the tick it belongs to (Pool::reportLevel):
        // from process() it would be the block's last, and the victim would follow the block plan.
        pool_.reportLevel(v, rec.amplitude);
    }
}

void PolySynth::applyTick(const SegmentSpan& segment, std::uint32_t firstVoice,
                          std::uint32_t endVoice) noexcept {
    // A control tick's segment: the controls staged for the tick and the per-voice record for it.
    if (cutoffSpec_ == nullptr) {
        return;
    }
    const dsp::Waveform waveform = segment.controls.waveform;
    const float cutoffPlain = segment.controls.cutoff;
    const float resonance = segment.controls.resonance;
    const float filterEnvOctaves = segment.controls.filterEnv;
    const params::Spec& cutoffSpec = *cutoffSpec_;
    const std::span<const VoiceTick> row = history_.at(segment.start);
    // The chunk's batch: its lanes are set alongside the scalar voices (the edition in force
    // reads its own); the waveform is the tick's for every lane.
    detail::VoiceBatch& batch = batches_[firstVoice / static_cast<std::uint32_t>(detail::VoiceBatch::kLanes)];
    batch.oscillator.waveform = waveform;
    for (std::uint32_t v = firstVoice; v < endVoice && v < row.size(); ++v) {
        Voice& voice = voices_[v];
        const VoiceTick& rec = row[v];
        const int lane = static_cast<int>(v - firstVoice);
        if (!rec.active) {
            voice.sounding = false;
            voice.amplitude = 0.0f;
            batch.left[lane] = 0.0f;
            batch.right[lane] = 0.0f;
            continue;
        }
        if (!voice.sounding || voice.sequence != rec.sequence) {
            voice.oscillator.reset();
            voice.filter.reset();
            batch.oscillator.reset(lane);
            batch.filter.reset(lane);
            voice.sequence = rec.sequence;
            voice.sounding = true;
        }
        float cutoff = mod::Runtime::applyModulation(cutoffSpec, cutoffPlain, rec.cutoffMod);
        cutoff *= std::exp2(filterEnvOctaves * rec.filterEnv);
        cutoff = std::clamp(cutoff, 20.0f, static_cast<float>(sampleRate_ * 0.45));
        if (jobBatching_) {
            batch.oscillator.set(lane, static_cast<double>(rec.hz), sampleRate_);
            batch.filter.set(lane, static_cast<double>(cutoff), static_cast<double>(resonance), sampleRate_);
        } else {
            voice.oscillator.setWaveform(waveform);
            voice.oscillator.set(static_cast<double>(rec.hz), sampleRate_);
            voice.filter.set(static_cast<double>(cutoff), static_cast<double>(resonance), sampleRate_);
        }
        voice.amplitude = rec.amplitude;
        voice.pan = rec.pan;
        batch.left[lane] = rec.amplitude * (1.0f - rec.pan);
        batch.right[lane] = rec.amplitude * rec.pan;
    }
}

void PolySynth::renderChunk(std::uint32_t chunk) noexcept {
    if (tasks_.abandoned()) {
        return; // a task that starts after its job was given up touches nothing, its mix included
    }
    const Frames frames = jobFrames_;
    float* mixL = chunkMix_[chunk][0].data();
    float* mixR = chunkMix_[chunk][1].data();
    for (Frames f = 0; f < frames; ++f) {
        mixL[f] = 0.0f;
        mixR[f] = 0.0f;
    }
    chunkRendered_[chunk] = jobBatching_ && kernels_ != nullptr
                                ? renderChunkBatched(chunk, mixL, mixR, frames)
                                : renderChunkScalar(chunk, mixL, mixR, frames);
}

bool PolySynth::renderChunkBatched(std::uint32_t chunk, float* mixL, float* mixR, Frames frames) noexcept {
    const std::uint32_t firstVoice = chunk * (kVoices / kChunks);
    const std::uint32_t endVoice = firstVoice + kVoices / kChunks;
    detail::VoiceBatch& batch = batches_[chunk];
    for (std::uint32_t i = 0; i < segmentCount_; ++i) {
        if (tasks_.abandoned()) {
            return false; // the block is over
        }
        if (chunkProbe_ != nullptr) {
            chunkProbe_(chunkProbeContext_, chunk, i);
        }
        const SegmentSpan segment = segments_[i];
        if (segment.grid) {
            applyTick(segment, firstVoice, endVoice);
        }
        const Frames end = std::min(segment.start + segment.length, frames);
        bool sounding = false;
        for (std::uint32_t v = firstVoice; v < endVoice; ++v) {
            sounding = sounding || voices_[v].sounding;
        }
        if (sounding && end > segment.start) { // a silent batch adds exact zeros: skipped
            kernels_->render[static_cast<int>(batch.oscillator.waveform)](batch, mixL, mixR, segment.start, end);
        }
    }
    return true;
}

bool PolySynth::renderChunkScalar(std::uint32_t chunk, float* mixL, float* mixR, Frames frames) noexcept {
    const std::uint32_t firstVoice = chunk * (kVoices / kChunks);
    const std::uint32_t endVoice = firstVoice + kVoices / kChunks;
    for (std::uint32_t i = 0; i < segmentCount_; ++i) {
        if (tasks_.abandoned()) {
            return false; // the block is over
        }
        if (chunkProbe_ != nullptr) {
            chunkProbe_(chunkProbeContext_, chunk, i);
        }
        const SegmentSpan segment = segments_[i];
        if (segment.grid) {
            applyTick(segment, firstVoice, endVoice);
        }
        const Frames end = std::min(segment.start + segment.length, frames);
        for (std::uint32_t v = firstVoice; v < endVoice; ++v) {
            Voice& voice = voices_[v];
            if (!voice.sounding) {
                continue;
            }
            const float left = voice.amplitude * (1.0f - voice.pan);
            const float right = voice.amplitude * voice.pan;
            for (Frames f = segment.start; f < end; ++f) {
                const float s = voice.filter.tick(voice.oscillator.tick()).lp;
                mixL[f] += s * left;
                mixR[f] += s * right;
            }
        }
    }
    return true;
}

void PolySynth::renderChunkTask(void* context, std::uint32_t task, std::uint32_t worker, rt::Realtime& rt) noexcept {
    static_cast<void>(worker);
    static_cast<void>(rt);
    static_cast<PolySynth*>(context)->renderChunk(task);
}

processor::ProcessStatus PolySynth::process(processor::Block& block) noexcept {
    if (block.outputs.empty() || runtime_ == nullptr || block.frames > gainDb_.size() || block.rt == nullptr) {
        return processor::ProcessStatus::Error;
    }
    audio::View<float> out = block.outputs[0].audio;
    if (out.numChannels() == 0) {
        runtime_->endBlock();
        return processor::ProcessStatus::Continue;
    }
    bool completed = false;
    if (!holding_) {
        block.lane(gainIndex_).render(std::span<float>(gainDb_.data(), block.frames));
        // The block's segments, and the controls at their ticks, listed here so that the chunk
        // tasks read only what the job owns: never the pipeline, which the next block renders again.
        const params::Pipeline* const lanes = block.params;
        segmentCount_ = 0;
        block.forEachSegment([&](const processor::Segment& segment) noexcept {
            if (segmentCount_ >= segments_.size()) { // never: block.frames <= maxFrames (Instance::process)
                return;
            }
            SegmentSpan span{segment.start, segment.length,
                             lanes != nullptr &&
                                 onGrid(block.position + static_cast<base::SamplePosition>(segment.start)),
                             TickControls{}};
            if (span.grid) {
                const Frames frame = segment.start;
                span.controls.waveform = static_cast<dsp::Waveform>(
                    std::clamp(static_cast<int>(std::lround(lanes->lane(waveformIndex_).at(frame))), 0, 3));
                span.controls.cutoff = lanes->lane(cutoffIndex_).at(frame);
                span.controls.resonance = lanes->lane(resonanceIndex_).at(frame);
                span.controls.filterEnv = lanes->lane(filterEnvIndex_).at(frame);
            }
            segments_[segmentCount_++] = span;
        });
        jobFrames_ = block.frames;
        jobBatching_ = batching_;
        kernels_ = &detail::voiceKernels(); // the block's target
        for (bool& rendered : chunkRendered_) {
            rendered = false; // a chunk task that renders every segment sets its own
        }
        // The chunks render in parallel when the block brings workers, serially otherwise; the
        // audio thread sums them in chunk order either way.
        const rt::Executor::Outcome outcome =
            executor_.run(tasks_, block.workers, rt::TaskFunction{&PolySynth::renderChunkTask, this},
                          *block.rt, block.budgetNanos);
        completed = outcome == rt::Executor::Outcome::Completed;
        // A task of a job that did not complete may still be inside it: the job keeps what it
        // owns until the set is no longer busy, and the blocks until then are held (prepareBlock).
        lateJob_ = !completed;
    }
    float* left = out.data(0);
    float* right = out.numChannels() > 1 ? out.data(1) : nullptr;
    float peak = 0.0f;
    float sumSquares = 0.0f;
    if (!completed) {
        // The job did not complete, or a late one holds the voices: the block is silent (the M10
        // rule, docs/MULTICORE.md §2 and §4).
        for (Frames f = 0; f < block.frames; ++f) {
            left[f] = 0.0f;
            if (right != nullptr) {
                right[f] = 0.0f;
            }
        }
    } else {
        for (Frames f = 0; f < block.frames; ++f) {
            float l = 0.0f;
            float r = 0.0f;
            for (std::uint32_t c = 0; c < kChunks; ++c) {
                l += chunkMix_[c][0][f];
                r += chunkMix_[c][1][f];
            }
            const float gain = dsp::dbToGain(gainDb_[f]);
            l *= gain;
            r *= gain;
            left[f] = l;
            if (right != nullptr) {
                right[f] = r;
            }
            const float a = std::max(std::fabs(l), std::fabs(r));
            peak = std::max(peak, a);
            sumSquares += l * l;
        }
    }
    if (block.feeds != nullptr && block.frames > 0) {
        processor::MeterSample meter;
        meter.channels = std::min<std::uint32_t>(out.numChannels(), processor::MeterSample::kMaxChannels);
        const float rms = std::sqrt(sumSquares / static_cast<float>(block.frames));
        for (std::uint32_t c = 0; c < meter.channels; ++c) {
            meter.peak[c] = peak;
            meter.rms[c] = rms;
        }
        meter.position = block.position;
        block.feeds->meters.publish(meter);
        processor::VoiceInfo info;
        info.active = pool_.activeCount();
        info.capacity = pool_.capacity();
        info.stolen = static_cast<std::uint32_t>(pool_.steals());
        info.eventsLandedEarly = pool_.eventsLandedEarly();
        block.feeds->voices.publish(info);
        processor::ModulationSample sample;
        sample.count = runtime_->snapshot(std::span<float>(sample.values, processor::ModulationSample::kMaxValues));
        block.feeds->modulation.publish(sample);
    }
    runtime_->endBlock();
    pipeline_ = nullptr;
    // Events queued for a tick beyond this block land next block: keep the host calling.
    return (pool_.activeCount() > 0 || pool_.pendingEvents() > 0) ? processor::ProcessStatus::Continue : processor::ProcessStatus::Sleep;
}

void PolySynth::save(state::Tree& tree, processor::StateContext) const {
    // With the table, each connection's destination is written by parameter id as well as by
    // position, so inserting a parameter in a later version does not re-point saved routings.
    matrix_.save(tree.child("matrix"), &table());
}

base::Status PolySynth::load(const state::Tree& tree, processor::StateContext) {
    if (const state::Tree* m = tree.findChild("matrix"); m != nullptr) {
        // A patch saved before a source existed gets it back at its default (mod::Matrix::load).
        KEEL_TRY(matrix_.load(*m, &table(), defaultSources()));
    } else {
        buildDefaultMatrix();
    }
    if (runtime_ != nullptr) {
        return commitMatrix();
    }
    return base::Status::success();
}

void registerPolySynth() {
    static bool registered = false;
    if (registered) {
        return;
    }
    registered = true;
    render::registerModel("keel.PolySynth",
                          "Polyphonic synthesizer (voice pool with unison, per-voice envelopes and the modulation matrix; "
                          "parameters: synth.waveform, synth.cutoff, synth.resonance, synth.attack/decay/sustain/release, "
                          "synth.filterEnv, synth.unison, synth.detune, synth.spread, synth.gain)",
                          &makePolySynth);
}

} // namespace keel::examples
