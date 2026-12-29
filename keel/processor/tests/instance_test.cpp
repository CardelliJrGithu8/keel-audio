// The hosting contract: Spec validation and negotiation, Instance lifecycle, the block, parameter
// traffic, the framework bypass, flush, state and events (docs/ARCHITECTURE.md §4, §6).

#include <keel/base/rt_guard.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/state/binary_codec.hpp>
#include <keel/state/json_codec.hpp>
#include <keel/state/tree.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace keel;
using namespace keel::processor;
using keel::base::NonRealtime;
using keel::processor::testing::GainModel;
using keel::processor::testing::Host;

namespace {

constexpr double kRate = 48000.0;
constexpr Frames kMax = 256;

struct CountingLink final : HostLink {
    int rescans = 0;
    int restarts = 0;
    void requestParameterRescan(std::uint32_t) noexcept override { ++rescans; }
    void requestRestart() noexcept override { ++restarts; }
};

/// The gain model plus one parameter that is session state rather than sound (params::NotInPresets):
/// a hold the player keeps down while stepping through presets. GainModel's own parameters keep
/// their indices, because the extra one is added after them.
class HoldingGain : public GainModel {
public:
    static constexpr params::Id kHoldId = params::Id::of("gain.hold");
    [[nodiscard]] static const params::Table& table() {
        static const params::Table kTable = [] {
            params::Table::Builder builder;
            builder.group("Gain");
            for (std::uint32_t i = 0; i < GainModel::table().size(); ++i) {
                builder.add(GainModel::table().at(i));
            }
            builder.add(params::Spec{.id = kHoldId,
                                     .name = "Hold",
                                     .shortName = "Hold",
                                     .unit = "",
                                     .mapping = params::Mapping::boolean(),
                                     .defaultPlain = 0.0f,
                                     .smoothing = {params::Smoothing::None, 0.0f},
                                     .flags = params::Automatable | params::NotInPresets});
            return builder.build();
        }();
        return kTable;
    }
    [[nodiscard]] static const Spec& spec() {
        static const Spec kSpec = [] {
            Spec s = GainModel::spec();
            s.id = "org.keel.testing.holding-gain";
            s.parameters = &table();
            return s;
        }();
        return kSpec;
    }
};

/// The gain model with a load() that refuses a module tree carrying "refuse", the way a product
/// refuses a state it cannot take after the parameters were read (EARTHQUAKE's modulation matrix
/// naming a parameter this build lacks; High Wired Nerves while a generation is running). Before it
/// answers it runs `duringLoad`, which a test uses to act as the audio thread or the host would
/// while the load is under way.
class RefusingGain : public GainModel {
public:
    [[nodiscard]] static const Spec& spec() {
        static const Spec kSpec = [] {
            Spec s = GainModel::spec();
            s.id = "org.keel.testing.refusing-gain";
            return s;
        }();
        return kSpec;
    }

    [[nodiscard]] base::Status load(const state::Tree& tree, StateContext context) {
        if (duringLoad) {
            duringLoad();
        }
        if (tree.find("refuse") != nullptr) {
            return base::baseError(base::BaseError::Busy, "RefusingGain: refused");
        }
        return GainModel::load(tree, context);
    }

    std::function<void()> duringLoad;
};

std::unique_ptr<Instance> makeGain(const NonRealtime& nrt, HostLink& link, Frames latency = 0) {
    return Instance::create<GainModel>(nrt, link, latency);
}

void fillRamp(audio::View<float> view, float start = 0.0f) {
    for (uint32_t c = 0; c < view.numChannels(); ++c) {
        for (uint32_t f = 0; f < view.numFrames(); ++f) {
            view.at(c, f) = start + static_cast<float>(f) * 0.001f + static_cast<float>(c);
        }
    }
}

bool nearlyEqual(float a, float b, float tolerance = 1e-6f) {
    return std::fabs(a - b) <= tolerance;
}

} // namespace

KEEL_TEST(processor_spec_validation_and_negotiation) {
    const Spec& spec = GainModel::spec();
    KEEL_CHECK(isValid(spec));
    KEEL_CHECK_EQ(spec.busCount(BusDirection::Input), 1u);
    KEEL_CHECK_EQ(spec.busCount(BusDirection::Output), 1u);
    KEEL_CHECK(spec.has(CapabilityLatency));
    KEEL_CHECK_FALSE(spec.has(CapabilityEditor));

    Spec broken = spec;
    broken.id = "";
    KEEL_CHECK_FALSE(isValid(broken));
    broken = spec;
    broken.controlInterval = 24;
    KEEL_CHECK_FALSE(isValid(broken));
    broken = spec;
    broken.parameters = nullptr;
    KEEL_CHECK_FALSE(isValid(broken));

    // An instrument that cannot receive notes: Ableton Live 12 refuses to create one, and the VST3
    // validator does not (docs/hosts/README.md, 2026-09-18). An output port is not a way in.
    static constexpr NotePortSpec kNotesOut[] = {NotePortSpec{"notes out", BusDirection::Output, DialectEvents, DialectEvents}};
    static constexpr NotePortSpec kNotesIn[] = {NotePortSpec{"notes", BusDirection::Input, DialectEvents, DialectEvents}};
    broken = spec;
    broken.categories = CategoryInstrument | CategorySynthesizer;
    broken.notePorts = {};
    KEEL_CHECK_FALSE(isValid(broken));
    broken.notePorts = kNotesOut;
    KEEL_CHECK_FALSE(isValid(broken));
    broken.notePorts = kNotesIn;
    KEEL_CHECK(isValid(broken));
    broken.categories = CategoryAudioEffect | CategoryUtility; // an effect needs no note port
    broken.notePorts = {};
    KEEL_CHECK(isValid(broken));

    // ADR-0055: a port that takes a channel's bend and pressure raw has to speak the dialect they come in, and a
    // tuning made from a bend needs a range it can be made with.
    static constexpr NotePortSpec kRawWithoutMidi[] = {
        NotePortSpec{"notes", BusDirection::Input, DialectEvents, DialectEvents, ChannelVoice::RawOnly}};
    static constexpr NotePortSpec kRawWithMidi[] = {
        NotePortSpec{"notes", BusDirection::Input, DialectEvents | DialectMidi1, DialectEvents, ChannelVoice::RawOnly}};
    static constexpr NotePortSpec kNoRange[] = {
        NotePortSpec{"notes", BusDirection::Input, DialectEvents, DialectEvents, ChannelVoice::FormatDefault, 0.0f}};
    static constexpr NotePortSpec kMpeRange[] = {
        NotePortSpec{"notes", BusDirection::Input, DialectEvents, DialectEvents, ChannelVoice::FormatDefault, 48.0f}};
    static constexpr NotePortSpec kPastMidi[] = {
        NotePortSpec{"notes", BusDirection::Input, DialectEvents, DialectEvents, ChannelVoice::FormatDefault, 200.0f}};
    static constexpr NotePortSpec kNotANumber[] = {NotePortSpec{"notes", BusDirection::Input, DialectEvents, DialectEvents,
                                                                ChannelVoice::FormatDefault, std::numeric_limits<float>::quiet_NaN()}};
    broken.notePorts = kRawWithoutMidi;
    KEEL_CHECK_FALSE(isValid(broken));
    broken.notePorts = kRawWithMidi;
    KEEL_CHECK(isValid(broken));
    broken.notePorts = kNoRange;
    KEEL_CHECK_FALSE(isValid(broken));
    broken.notePorts = kMpeRange;
    KEEL_CHECK(isValid(broken));
    broken.notePorts = kPastMidi;
    KEEL_CHECK_FALSE(isValid(broken));
    broken.notePorts = kNotANumber;
    KEEL_CHECK_FALSE(isValid(broken));
    broken.notePorts = {};

    audio::ChannelLayout proposal[2] = {audio::ChannelLayout::stereo(), audio::ChannelLayout::stereo()};
    audio::ChannelLayout counter[2];
    KEEL_CHECK(negotiate(spec, proposal, counter) == Negotiation::Accepted);
    KEEL_CHECK(counter[0] == audio::ChannelLayout::stereo());
    KEEL_CHECK(counter[1] == audio::ChannelLayout::stereo());

    proposal[0] = audio::ChannelLayout::mono();
    proposal[1] = audio::ChannelLayout::mono();
    KEEL_CHECK(negotiate(spec, proposal, counter) == Negotiation::Accepted);

    proposal[0] = audio::ChannelLayout::surround51(); // unsupported: countered to the default
    proposal[1] = audio::ChannelLayout::surround51();
    KEEL_CHECK(negotiate(spec, proposal, counter) == Negotiation::Countered);
    KEEL_CHECK(counter[0] == audio::ChannelLayout::stereo());
    KEEL_CHECK(counter[1] == audio::ChannelLayout::stereo()); // the paired output follows the input

    proposal[0] = audio::ChannelLayout::mono();
    proposal[1] = audio::ChannelLayout::stereo(); // paired bus must follow its partner
    KEEL_CHECK(negotiate(spec, proposal, counter) == Negotiation::Countered);
    KEEL_CHECK(counter[1] == audio::ChannelLayout::mono());

    proposal[0] = audio::ChannelLayout::discrete(2); // same count, different kind: nearest by count
    proposal[1] = audio::ChannelLayout::discrete(2);
    KEEL_CHECK(negotiate(spec, proposal, counter) == Negotiation::Countered);
    KEEL_CHECK(counter[0] == audio::ChannelLayout::stereo());

    audio::ChannelLayout one[1] = {audio::ChannelLayout::stereo()};
    KEEL_CHECK(negotiate(spec, one, counter) == Negotiation::Rejected);
}

KEEL_TEST(processor_instance_adds_the_bypass_parameter_and_enforces_the_lifecycle) {
    const NonRealtime nrt;
    CountingLink link;
    std::unique_ptr<Instance> instance = makeGain(nrt, link);
    KEEL_CHECK_EQ(instance->parameters().size(), GainModel::table().size() + 1);
    KEEL_CHECK(instance->parameters().at(instance->bypassParameter()).id == params::kBypassId);
    KEEL_CHECK(instance->lifecycle() == Instance::Lifecycle::Created);
    KEEL_CHECK_EQ(instance->latency(), 0u);

    // Not configured: activation fails, processing yields silence and an error.
    KEEL_CHECK(instance->activate().error().is(base::BaseError::NotPrepared));

    Host host(nrt, std::move(instance));
    KEEL_CHECK(host.configure(kRate, kMax).ok());
    KEEL_CHECK(host.instance().isActive());
    fillRamp(host.input());

    Configure again;
    again.nrt = &nrt;
    KEEL_CHECK(host.instance().configure(again).error().is(base::BaseError::Busy));
    host.instance().deactivate();
    KEEL_CHECK(host.instance().lifecycle() == Instance::Lifecycle::Configured);
    KEEL_CHECK(host.instance().configure(again).error().is(base::BaseError::InvalidArgument)); // bus count 0

    KEEL_CHECK(host.process(64, 0) == ProcessStatus::Error); // inactive: silence
    KEEL_CHECK_EQ(host.output().at(0, 10), 0.0f);
    KEEL_CHECK(host.lastOutputMask() == allConstant(2));
    KEEL_CHECK(host.instance().activate().ok());
    KEEL_CHECK(host.process(64, 0) == ProcessStatus::Continue);
    KEEL_CHECK_EQ(host.output().at(0, 10), host.input().at(0, 10));
}

namespace {

std::atomic<int> gLongBlockReports{0};
void countLongBlockReport(const char*, const char*, const char*, int) noexcept KEEL_RT {
    gLongBlockReports.fetch_add(1, std::memory_order_relaxed);
}

} // namespace

KEEL_TEST(processor_a_block_longer_than_the_instance_was_configured_for_is_silence_and_an_error) {
    // What every adapter refuses first, sent by a caller that does not: maxFrames + 64 frames. In a
    // Release build nothing below the adapters stopped it (the precondition is compiled out there), and
    // the instance copied the block into rows sized for maxFrames. It is refused in every build now.
    const NonRealtime nrt;
    CountingLink link;
    Host host(nrt, makeGain(nrt, link));
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    const Frames frames = kMax + 64;
    audio::Buffer<float> in(nrt, 2, static_cast<std::uint32_t>(frames));
    audio::Buffer<float> out(nrt, 2, static_cast<std::uint32_t>(frames));
    KEEL_REQUIRE(in.valid() && out.valid());
    fillRamp(in.view(), 0.25f);
    for (std::uint32_t c = 0; c < 2; ++c) {
        for (std::uint32_t f = 0; f < frames; ++f) {
            out.view().at(c, f) = 0.5f; // stale: what a host's buffer holds before the plug-in writes
        }
    }
    InputBus inputBus;
    inputBus.audio = in.constView();
    inputBus.layout = audio::ChannelLayout::stereo();
    inputBus.active = true;
    OutputBus outputBus;
    outputBus.audio = out.view();
    outputBus.layout = audio::ChannelLayout::stereo();
    outputBus.active = true;

    gLongBlockReports.store(0);
    base::setAssertHandler(&countLongBlockReport);
    ProcessStatus status = ProcessStatus::Continue;
    {
        rt::RealtimeScope scope(host.threadContext());
        Block block;
        block.inputs = std::span<const InputBus>(&inputBus, 1);
        block.outputs = std::span<OutputBus>(&outputBus, 1);
        block.eventsIn = &host.eventsIn();
        block.eventsOut = &host.eventsOut();
        block.frames = frames;
        block.position = 0;
        block.flags = FlagSteadyTime;
        block.rt = &scope.token();
        status = host.instance().process(block);
    }
    base::setAssertHandler(nullptr);
    KEEL_CHECK(status == ProcessStatus::Error);
    KEEL_CHECK_EQ(audio::peak(out.constView()), 0.0f);
    KEEL_CHECK(outputBus.constantMask == allConstant(2));
#if KEEL_CHECKS_ENABLED
    KEEL_CHECK_EQ(gLongBlockReports.load(), 1); // and said so, where preconditions are checked
#else
    KEEL_CHECK_EQ(gLongBlockReports.load(), 0);
#endif

    // The instance is none the worse: a block of the size it was configured for plays.
    fillRamp(host.input());
    KEEL_CHECK(host.process(64, 0) == ProcessStatus::Continue);
    KEEL_CHECK_EQ(host.output().at(0, 10), host.input().at(0, 10));
    // Exactly maxFrames is still a block.
    KEEL_CHECK(host.process(kMax, 64) == ProcessStatus::Continue);
}

namespace {

struct LatencyLink final : HostLink {
    int changes = 0;
    Frames last = 0;
    void latencyChanged(Frames latency) noexcept override {
        ++changes;
        last = latency;
    }
};

void fillSilence(audio::View<float> view) {
    for (uint32_t c = 0; c < view.numChannels(); ++c) {
        for (uint32_t f = 0; f < view.numFrames(); ++f) {
            view.at(c, f) = 0.0f;
        }
    }
}

/// Where a unit impulse fed in at frame 0 comes out on channel 0, looked for over `frames` frames of
/// blocks of `block`; -1 when it never does.
long impulseArrival(Host& host, Frames block, Frames frames, base::SamplePosition start) {
    long arrival = -1;
    for (Frames done = 0; done < frames; done += block) {
        fillSilence(host.input());
        if (done == 0) {
            host.input().at(0, 0) = 1.0f;
        }
        static_cast<void>(host.process(block, start + done));
        for (Frames f = 0; f < block; ++f) {
            if (arrival < 0 && std::fabs(host.output().at(0, f) - 1.0f) < 1e-6f) {
                arrival = static_cast<long>(done + f);
            }
        }
    }
    return arrival;
}

} // namespace

// A host deactivates and reactivates around a device change or a restart with nothing changed. Until
// 2026-09-24 both adapters re-ran Model::configure on every activation, and a model that keeps state in
// what configure() allocates lost it: Bad Memory's learned memory went from 277 + 277 frames to none
// (their measurement). Instance::configureIfChanged configures only when something the model sized for
// moved; otherwise the allocations stay and the signal state is cleared.
KEEL_TEST(processor_an_unchanged_reactivation_keeps_the_model_and_clears_its_signal) {
    const NonRealtime nrt;
    CountingLink link;
    Host host(nrt, makeGain(nrt, link, 8)); // an 8-frame delay: signal state reset() has to clear
    KEEL_REQUIRE(host.reactivate(kRate, kMax).ok());
    const GainModel* model = host.instance().modelAs<GainModel>();
    KEEL_REQUIRE(model != nullptr);
    KEEL_CHECK_EQ(model->configures(), 1u);
    fillRamp(host.input(), 1.0f);
    KEEL_CHECK(host.process(64, 0) == ProcessStatus::Continue); // the delay holds input now

    const std::uint32_t resets = model->resets();
    KEEL_REQUIRE(host.reactivate(kRate, kMax).ok()); // nothing changed
    KEEL_CHECK_EQ(model->configures(), 1u);
    KEEL_CHECK_EQ(model->resets(), resets + 1);
    // Cleared, not kept: silence in gives silence out, the 8 frames the delay held included.
    fillSilence(host.input());
    KEEL_CHECK(host.process(64, 64) == ProcessStatus::Continue);
    float loudest = 0.0f;
    for (Frames f = 0; f < 64; ++f) {
        loudest = std::max(loudest, std::fabs(host.output().at(0, f)));
    }
    KEEL_CHECK_EQ(loudest, 0.0f);

    // Each thing a model sizes for makes it configure again; the same call twice does not.
    KEEL_REQUIRE(host.reactivate(kRate, kMax * 2).ok());
    KEEL_CHECK_EQ(model->configures(), 2u);
    KEEL_REQUIRE(host.reactivate(kRate * 2.0, kMax * 2).ok());
    KEEL_CHECK_EQ(model->configures(), 3u);
    KEEL_REQUIRE(host.reactivate(kRate * 2.0, kMax * 2, audio::ChannelLayout::mono()).ok());
    KEEL_CHECK_EQ(model->configures(), 4u);
    KEEL_REQUIRE(host.reactivate(kRate * 2.0, kMax * 2, audio::ChannelLayout::mono(), RenderMode::Offline).ok());
    KEEL_CHECK_EQ(model->configures(), 5u);
    KEEL_REQUIRE(host.reactivate(kRate * 2.0, kMax * 2, audio::ChannelLayout::mono(), RenderMode::Offline).ok());
    KEEL_CHECK_EQ(model->configures(), 5u);
    // An explicit configure still configures.
    KEEL_REQUIRE(host.configure(kRate * 2.0, kMax * 2, audio::ChannelLayout::mono(), RenderMode::Offline).ok());
    KEEL_CHECK_EQ(model->configures(), 6u);

    // Not while active, as configure().
    const std::vector<BusConfig> buses = defaultBusConfigs(host.instance().spec());
    Configure again;
    again.nrt = &nrt;
    again.buses = std::span<const BusConfig>(buses.data(), buses.size());
    KEEL_CHECK(host.instance().configureIfChanged(again).error().is(base::BaseError::Busy));
}

// Spectral Scrambler's LIVE switch moves its latency between 0 and 2048 frames and a host may automate
// it with no editor open (2026-09-24). A model reports the change through Configure::link from the
// audio thread; the Instance tells the host once, on the Control side; the host's restart brings a
// configure, and both the model's delay and the framework's bypass path are then 2048 frames.
KEEL_TEST(processor_a_latency_reported_from_process_reaches_the_host_once_and_reconfigures) {
    const NonRealtime nrt;
    LatencyLink link;
    Host host(nrt, makeGain(nrt, link));
    KEEL_REQUIRE(host.reactivate(kRate, kMax).ok());
    GainModel* model = host.instance().modelAs<GainModel>();
    KEEL_REQUIRE(model != nullptr);
    KEEL_CHECK_FALSE(host.instance().serviceRequested());
    host.instance().service(); // nothing waiting: nothing to tell
    KEEL_CHECK_EQ(link.changes, 0);

    // The host automates the switch; the audio thread reports it.
    model->changeLatencyInProcess(2048);
    fillSilence(host.input());
    KEEL_CHECK(host.process(64, 0) == ProcessStatus::Continue);
    KEEL_CHECK(host.instance().serviceRequested());
    KEEL_CHECK_EQ(host.instance().latency(), 2048u); // latency() answers the new value at once
    KEEL_CHECK_EQ(link.changes, 0);                  // nothing reached the host from the audio thread
    host.instance().service();
    KEEL_CHECK_EQ(link.changes, 1);
    KEEL_CHECK_EQ(link.last, 2048u);
    KEEL_CHECK_FALSE(host.instance().serviceRequested());
    host.instance().service();
    KEEL_CHECK_EQ(link.changes, 1); // once

    // The switch touched again at the same value: the host already has it.
    model->changeLatencyInProcess(2048);
    KEEL_CHECK(host.process(64, 64) == ProcessStatus::Continue);
    host.instance().service();
    KEEL_CHECK_EQ(link.changes, 1);

    // The host's restart. The rate, the bounds and the buses are as they were, but the latency is not,
    // so the reactivation configures, and an impulse comes out 2048 frames late through the model's
    // own delay and through the framework's dry path under bypass alike.
    const std::uint32_t configured = model->configures();
    KEEL_REQUIRE(host.reactivate(kRate, kMax).ok());
    KEEL_CHECK_EQ(model->configures(), configured + 1);
    const long processed = impulseArrival(host, kMax, 2560, 0);
    KEEL_CHECK_EQ(processed, 2048L);
    host.instance().values().set(host.instance().bypassParameter(), 1.0f);
    for (Frames done = 0; done < 1024; done += kMax) { // past the crossfade (10 ms)
        fillSilence(host.input());
        static_cast<void>(host.process(kMax, 2560 + done));
    }
    const long bypassed = impulseArrival(host, kMax, 2560, 2560 + 1024);
    KEEL_CHECK_EQ(bypassed, 2048L);
    std::printf("    reported 2048: one latencyChanged; after the restart the impulse arrives at %ld processed, %ld bypassed\n",
                processed, bypassed);

    // Two reports before the Control side looks: the host hears the last, once.
    model->changeLatencyInProcess(1024);
    KEEL_CHECK(host.process(64, 9000) == ProcessStatus::Continue);
    model->changeLatencyInProcess(512);
    KEEL_CHECK(host.process(64, 9064) == ProcessStatus::Continue);
    host.instance().service();
    KEEL_CHECK_EQ(link.changes, 2);
    KEEL_CHECK_EQ(link.last, 512u);
}

namespace {

/// RefusingGain that notes what each block said about loads and the gain it rendered with.
class LoadWatchingGain : public RefusingGain {
public:
    [[nodiscard]] ProcessStatus process(Block& block) noexcept {
        loadsSeen = block.loads;
        gainSeen = block.lane(GainModel::table().indexOf(GainModel::kGainId).value_or(0)).last();
        return GainModel::process(block);
    }
    std::uint32_t loadsSeen = ~std::uint32_t{0};
    float gainSeen = -1.0f;
};

} // namespace

// A Moment In Time's ask (2026-09-25). Its "take RECORD as given on the first tick after a load" was
// consumed by a tick inside a long Model::load, against the old value, and the loaded value then
// arrived as a press that recorded over the loaded take; they fixed it with a settle. Block::loads
// changes in exactly the first block whose values come from a completed load, together with them.
KEEL_TEST(processor_block_loads_moves_in_the_first_block_that_carries_a_loads_values) {
    const NonRealtime nrt;
    CountingLink link;
    Host host(nrt, Instance::create<LoadWatchingGain>(nrt, link));
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    Instance& instance = host.instance();
    LoadWatchingGain* model = instance.modelAs<LoadWatchingGain>();
    KEEL_REQUIRE(model != nullptr);
    const uint32_t gain = GainModel::table().indexOf(GainModel::kGainId).value();
    base::SamplePosition position = 0;
    const auto render = [&] {
        static_cast<void>(host.process(64, position));
        position += 64;
    };

    instance.values().set(gain, 1.75f);
    render();
    const std::uint32_t before = model->loadsSeen;
    KEEL_CHECK_EQ(model->gainSeen, 1.75f);
    state::Tree saved;
    instance.save(saved, StateContext::Preset);
    state::Tree incoming = saved;
    incoming.child("parameters").set("gain.gain", 0.25);

    // A plain edit is not a load.
    instance.values().set(gain, 1.5f);
    render();
    KEEL_CHECK_EQ(model->loadsSeen, before);
    KEEL_CHECK_EQ(model->gainSeen, 1.5f);

    // Blocks inside a long Model::load keep the old values and the old count.
    std::vector<std::uint32_t> loadsDuring;
    std::vector<float> gainDuring;
    model->duringLoad = [&] {
        for (int b = 0; b < 3; ++b) {
            render();
            loadsDuring.push_back(model->loadsSeen);
            gainDuring.push_back(model->gainSeen);
        }
    };
    KEEL_REQUIRE(instance.load(incoming, StateContext::Preset).ok());
    model->duringLoad = nullptr;
    KEEL_REQUIRE_EQ(loadsDuring.size(), std::size_t{3});
    for (std::size_t b = 0; b < loadsDuring.size(); ++b) {
        KEEL_CHECK_EQ(loadsDuring[b], before);
        KEEL_CHECK_EQ(gainDuring[b], 1.5f);
    }
    // The first block after it carries the loaded gain and the new count, together.
    render();
    const std::uint32_t afterLoad = model->loadsSeen;
    const float gainAfterLoad = model->gainSeen;
    KEEL_CHECK_EQ(afterLoad, before + 1);
    KEEL_CHECK_EQ(gainAfterLoad, 0.25f);
    render();
    KEEL_CHECK_EQ(model->loadsSeen, before + 1); // once

    // A refused load publishes nothing and does not count.
    state::Tree refused = saved;
    refused.child("parameters").set("gain.gain", 0.75);
    refused.child("gain").set("refuse", true);
    KEEL_CHECK_FALSE(instance.load(refused, StateContext::Preset).ok());
    render();
    KEEL_CHECK_EQ(model->loadsSeen, before + 1);
    KEEL_CHECK_EQ(model->gainSeen, 0.25f);

    // An undo step is a load as well.
    KEEL_REQUIRE(instance.loadStep(saved, incoming).ok());
    render();
    KEEL_CHECK_EQ(model->loadsSeen, before + 2);
    KEEL_CHECK_EQ(model->gainSeen, 1.75f);
    std::printf("    loads seen: %u before, %u during the load (gain %.2f), %u in the first block after it (gain %.2f)\n", before,
                loadsDuring[0], static_cast<double>(gainDuring[0]), afterLoad, static_cast<double>(gainAfterLoad));
}

// Every bus in its default layout, active, in Spec order: what Instance::configure accepts from a test
// or a tool that negotiates nothing.
KEEL_TEST(processor_default_bus_configs_follow_the_spec) {
    const NonRealtime nrt;
    CountingLink link;
    const std::vector<BusConfig> buses = defaultBusConfigs(GainModel::spec());
    KEEL_REQUIRE_EQ(buses.size(), GainModel::spec().buses.size());
    for (std::size_t i = 0; i < buses.size(); ++i) {
        KEEL_CHECK(buses[i].layout == GainModel::spec().buses[i].defaultLayout());
        KEEL_CHECK(buses[i].active);
    }
    std::unique_ptr<Instance> instance = makeGain(nrt, link);
    Configure configure;
    configure.nrt = &nrt;
    configure.buses = std::span<const BusConfig>(buses.data(), buses.size());
    KEEL_CHECK(instance->configure(configure).ok());
}

KEEL_TEST(processor_instance_renders_parameter_lanes_from_edits_and_host_points) {
    const NonRealtime nrt;
    CountingLink link;
    Host host(nrt, makeGain(nrt, link));
    KEEL_CHECK(host.configure(kRate, kMax).ok());
    fillRamp(host.input(), 1.0f);
    const uint32_t gain = GainModel::table().indexOf(GainModel::kGainId).value();

    host.instance().values().set(gain, 2.0f);
    KEEL_CHECK(host.process(128, 0) == ProcessStatus::Continue);
    KEEL_CHECK(nearlyEqual(host.output().at(0, 5), host.input().at(0, 5) * 2.0f));
    KEEL_CHECK(nearlyEqual(host.output().at(1, 100), host.input().at(1, 100) * 2.0f));

    // A host point at frame 70 steps the unsmoothed gain at its own frame (ADR-0007, amended 2026-10-09;
    // until then it waited for the control tick at 96).
    host.pushAutomation(70, gain, 0.5f);
    KEEL_CHECK(host.process(128, 128) == ProcessStatus::Continue);
    KEEL_CHECK(nearlyEqual(host.output().at(0, 69), host.input().at(0, 69) * 2.0f));
    KEEL_CHECK(nearlyEqual(host.output().at(0, 70), host.input().at(0, 70) * 0.5f));
    KEEL_CHECK_EQ(host.instance().values().get(gain), 0.5f); // last write wins: the host's value

    // Mute reports Sleep.
    const uint32_t mute = GainModel::table().indexOf(GainModel::kMuteId).value();
    host.instance().values().set(mute, 1.0f);
    KEEL_CHECK(host.process(64, 256) == ProcessStatus::Sleep);
    KEEL_CHECK_EQ(host.output().at(0, 3), 0.0f);
}

KEEL_TEST(processor_block_segments_split_at_ticks_and_events) {
    const NonRealtime nrt;
    CountingLink link;
    Host host(nrt, makeGain(nrt, link));
    KEEL_CHECK(host.configure(kRate, kMax).ok());
    const events::NoteId note{.channel = 0, .key = 60};
    KEEL_CHECK(host.eventsIn().push(events::Event::makeNoteOn(5, note, 1.0f)));
    KEEL_CHECK(host.eventsIn().push(events::Event::makeNoteOn(40, note, 1.0f)));
    KEEL_CHECK(host.eventsIn().push(events::Event::makeNoteOff(40, note, 0.5f)));

    // Assemble a block by hand to exercise the splitter with the instance's pipeline.
    Block block;
    block.eventsIn = &host.eventsIn();
    block.params = &host.instance().pipeline();
    block.frames = 64;
    block.position = 0;
    std::vector<Frames> starts;
    std::vector<Frames> lengths;
    std::vector<uint32_t> eventCounts;
    block.forEachSegment([&](const Segment& segment) {
        starts.push_back(segment.start);
        lengths.push_back(segment.length);
        eventCounts.push_back(static_cast<uint32_t>(segment.events.size()));
    });
    KEEL_REQUIRE_EQ(starts.size(), 4u);
    KEEL_CHECK_EQ(starts[0], 0u);
    KEEL_CHECK_EQ(lengths[0], 5u);
    KEEL_CHECK_EQ(eventCounts[0], 0u);
    KEEL_CHECK_EQ(starts[1], 5u);
    KEEL_CHECK_EQ(lengths[1], 27u);
    KEEL_CHECK_EQ(eventCounts[1], 1u);
    KEEL_CHECK_EQ(starts[2], 32u);
    KEEL_CHECK_EQ(lengths[2], 8u);
    KEEL_CHECK_EQ(eventCounts[2], 0u);
    KEEL_CHECK_EQ(starts[3], 40u);
    KEEL_CHECK_EQ(lengths[3], 24u);
    KEEL_CHECK_EQ(eventCounts[3], 2u);

    // The model counts note-ons and answers note-offs with NoteEnd.
    KEEL_CHECK(host.process(64, 0) == ProcessStatus::Continue);
    KEEL_CHECK_EQ(host.eventsOut().size(), 1u);
    KEEL_CHECK(host.eventsOut()[0].kind == events::EventKind::NoteEnd);
    KEEL_CHECK_EQ(host.eventsOut()[0].frame, 40u);
}

KEEL_TEST(processor_bypass_crossfades_to_the_latency_compensated_dry_signal) {
    const NonRealtime nrt;
    CountingLink link;
    constexpr Frames kLatency = 16;
    Host host(nrt, makeGain(nrt, link, kLatency));
    KEEL_CHECK(host.configure(kRate, kMax).ok());
    KEEL_CHECK_EQ(host.instance().latency(), kLatency);
    const uint32_t gain = GainModel::table().indexOf(GainModel::kGainId).value();
    host.instance().values().set(gain, 2.0f);

    // Processed: the input delayed by the latency, doubled.
    fillRamp(host.input(), 1.0f);
    KEEL_CHECK(host.process(kMax, 0) == ProcessStatus::Continue);
    KEEL_CHECK(nearlyEqual(host.output().at(0, 100), host.input().at(0, 100 - kLatency) * 2.0f));
    KEEL_CHECK_FALSE(host.instance().bypassed());

    // Engage bypass: the crossfade takes 10 ms (480 frames), so after two full blocks it is complete
    // and the output is the dry input delayed by the same latency, unscaled.
    host.instance().values().set(host.instance().bypassParameter(), 1.0f);
    KEEL_CHECK(host.process(kMax, kMax) == ProcessStatus::Continue);
    KEEL_CHECK(host.instance().bypassed());
    const float mid = host.output().at(0, 10);
    KEEL_CHECK(mid < host.input().at(0, 10 - kLatency + kMax) * 2.0f + 1.0f); // in between, not exact yet
    KEEL_CHECK(host.process(kMax, 2 * kMax) == ProcessStatus::Continue);
    KEEL_CHECK(host.process(kMax, 3 * kMax) == ProcessStatus::Continue);
    for (Frames f = kLatency; f < kMax; f += 37) {
        KEEL_CHECK(nearlyEqual(host.output().at(0, f), host.input().at(0, f - kLatency)));
        KEEL_CHECK(nearlyEqual(host.output().at(1, f), host.input().at(1, f - kLatency)));
    }

    // Disengage: back to the processed signal after the ramp.
    host.instance().values().set(host.instance().bypassParameter(), 0.0f);
    for (int i = 4; i < 8; ++i) {
        KEEL_CHECK(host.process(kMax, static_cast<base::SamplePosition>(i) * kMax) == ProcessStatus::Continue);
    }
    KEEL_CHECK_FALSE(host.instance().bypassed());
    KEEL_CHECK(nearlyEqual(host.output().at(0, 100), host.input().at(0, 100 - kLatency) * 2.0f));

    // The host bypass flag has the same effect without a parameter change.
    KEEL_CHECK(host.process(kMax, 8 * kMax, FlagSteadyTime | FlagHostBypass) == ProcessStatus::Continue);
    KEEL_CHECK(host.instance().bypassed());
}

KEEL_TEST(processor_flush_applies_parameter_traffic_without_audio) {
    const NonRealtime nrt;
    CountingLink link;
    std::unique_ptr<Instance> owned = makeGain(nrt, link);
    Instance& instance = *owned;
    Host host(nrt, std::move(owned));
    KEEL_CHECK(host.configure(kRate, kMax).ok());
    const uint32_t gain = GainModel::table().indexOf(GainModel::kGainId).value();

    instance.deactivate(); // flush works while inactive
    host.pushAutomation(0, gain, 0.25f);
    const events::NoteId note{.channel = 0, .key = 60};
    KEEL_CHECK(host.eventsIn().push(events::Event::makeNoteOff(0, note, 0.5f)));
    instance.flush(host.eventsIn(), host.eventsOut());
    KEEL_CHECK_EQ(instance.values().get(gain), 0.25f);
    KEEL_CHECK_EQ(instance.automation().size(), 0u);

    KEEL_CHECK(instance.activate().ok());
    fillRamp(host.input(), 1.0f);
    host.eventsIn().clear();
    KEEL_CHECK(host.process(64, 0) == ProcessStatus::Continue);
    KEEL_CHECK(nearlyEqual(host.output().at(0, 20), host.input().at(0, 20) * 0.25f));
}

KEEL_TEST(processor_state_round_trip_restores_parameters_and_model_state) {
    const NonRealtime nrt;
    CountingLink link;
    Host source(nrt, makeGain(nrt, link));
    KEEL_CHECK(source.configure(kRate, kMax).ok());
    const uint32_t gain = GainModel::table().indexOf(GainModel::kGainId).value();
    source.instance().values().set(gain, 1.5f);
    source.instance().values().set(source.instance().bypassParameter(), 1.0f);
    KEEL_CHECK(source.process(64, 0) == ProcessStatus::Continue);
    KEEL_CHECK(source.process(64, 64) == ProcessStatus::Continue);

    state::Tree tree;
    source.instance().save(tree, StateContext::Preset);
    KEEL_CHECK(tree.get<std::string>("format", "") == "keel-instance");
    KEEL_REQUIRE(tree.findChild("parameters") != nullptr);
    KEEL_CHECK_EQ(tree.findChild("parameters")->get<double>("gain.gain", 0.0), 1.5);
    // A preset is a sound, and the bypass is the host's: it is not in the file (2026-09-23).
    KEEL_CHECK_FALSE(tree.findChild("parameters")->has(params::kBypassId.view()));
    KEEL_REQUIRE(tree.findChild("gain") != nullptr);
    KEEL_CHECK_EQ(tree.findChild("gain")->get<std::int64_t>("version", -1), 1);
    KEEL_CHECK_EQ(tree.findChild("gain")->get<std::int64_t>("blocks", -1), 2);

    CountingLink targetLink;
    Host target(nrt, makeGain(nrt, targetLink));
    KEEL_CHECK(target.configure(kRate, kMax).ok());
    KEEL_CHECK(target.instance().load(tree, StateContext::Duplicate).ok());
    KEEL_CHECK_EQ(target.instance().values().get(gain), 1.5f);
    // Loaded as a duplicate, which is not a preset load, a value the file does not carry takes its
    // default. Before 2026-09-23 a preset carried the bypass and this read 1.
    KEEL_CHECK_EQ(target.instance().values().get(target.instance().bypassParameter()), 0.0f);
    KEEL_CHECK_EQ(targetLink.rescans, 1);
    fillRamp(target.input(), 1.0f);
    KEEL_CHECK(target.process(64, 0) == ProcessStatus::Continue);

    state::Tree wrong;
    wrong.set("format", "something-else");
    KEEL_CHECK(target.instance().load(wrong, StateContext::Project).error().is(base::BaseError::Corrupt));
    state::Tree newer = tree;
    newer.set("formatVersion", std::int64_t{99});
    KEEL_CHECK(target.instance().load(newer, StateContext::Project).error().is(base::BaseError::VersionTooNew));
    state::Tree tooNewModule = tree;
    tooNewModule.child("gain").set("version", std::int64_t{7});
    KEEL_CHECK(target.instance().load(tooNewModule, StateContext::Project).error().is(base::BaseError::VersionTooNew));
}

KEEL_TEST(processor_rejected_schema_load_preserves_state_and_dirty_edits) {
    const NonRealtime nrt;
    for (const StateContext context :
         {StateContext::Preset, StateContext::Duplicate, StateContext::Project, StateContext::Undo}) {
        for (const bool binary : {false, true}) {
            CountingLink link;
            Host host(nrt, makeGain(nrt, link));
            KEEL_REQUIRE(host.configure(kRate, kMax).ok());
            const auto gain = host.instance().parameters().indexOf(GainModel::kGainId).value();
            host.instance().bridge().set(gain, 1.75f);
            KEEL_REQUIRE(host.instance().bridge().dirty());
            state::Tree before;
            host.instance().save(before, context);
            const auto original = state::binary::encode(before);

            // Both an unsupported future version and a missing migration must fail before
            // applying the incoming parameter batch or calling the model's load().
            for (const std::int64_t version : {std::int64_t{7}, std::int64_t{0}}) {
                state::Tree incoming = before;
                incoming.child("parameters").set("gain.gain", 0.25);
                incoming.child("gain").set("version", version);
                const std::string json = state::json::encode(incoming, false);
                const auto bytes = state::binary::encode(incoming);
                const auto status = host.instance().loadBytes(
                    binary ? std::span<const std::byte>(bytes) : std::as_bytes(std::span(json)), context);
                KEEL_CHECK_FALSE(status.ok());
                KEEL_CHECK(status.error().is(version == 7 ? base::BaseError::VersionTooNew
                                                          : base::BaseError::Unsupported));
                state::Tree after;
                host.instance().save(after, context);
                KEEL_CHECK(state::binary::encode(after) == original);
                KEEL_CHECK_EQ(host.instance().values().get(gain), 1.75f);
                KEEL_CHECK(host.instance().bridge().dirty());
                KEEL_CHECK_EQ(host.instance().modelAs<GainModel>()->loads(), 0u);
                KEEL_CHECK_EQ(link.rescans, 0);
            }
        }
    }
}

// A refusal from Model::load comes after the parameters were read, so it must undo them: until
// 2026-09-24 the batch was published before Model::load ran, and a refused load left the plug-in
// playing the incoming values while the host, never asked to rescan, showed the old ones. The value
// and the output are what tell the fixed code from the old; the rescan count and the dirty flag only
// guard against regressions.
KEEL_TEST(processor_a_model_refusal_leaves_the_parameters_and_the_sound_as_they_were) {
    const NonRealtime nrt;
    for (const StateContext context :
         {StateContext::Preset, StateContext::Duplicate, StateContext::Project, StateContext::Undo}) {
        for (const bool binary : {false, true}) {
            // Every context loads through loadBytes; an undo step also through loadStep, as History does.
            for (const bool step : {false, true}) {
                if (step && context != StateContext::Undo) {
                    continue;
                }
                for (const bool refuse : {true, false}) {
                    // From unsaved edits, and from a state just saved: a refusal must not mark a clean
                    // state dirty any more than it may clean a dirty one.
                    for (const bool clean : {false, true}) {
                        CountingLink link;
                        Host host(nrt, Instance::create<RefusingGain>(nrt, link));
                        KEEL_REQUIRE(host.configure(kRate, kMax).ok());
                        Instance& instance = host.instance();
                        const auto gain = instance.parameters().indexOf(GainModel::kGainId).value();
                        base::SamplePosition position = 0;
                        const auto render = [&] {
                            audio::View<float> in = host.input();
                            for (uint32_t c = 0; c < in.numChannels(); ++c) {
                                for (Frames f = 0; f < kMax; ++f) {
                                    in.at(c, f) = 1.0f;
                                }
                            }
                            KEEL_CHECK(host.process(kMax, position) == ProcessStatus::Continue);
                            position += kMax;
                            return host.output().at(0, kMax - 1);
                        };
                        instance.bridge().set(gain, 1.75f);
                        KEEL_CHECK_EQ(render(), 1.75f);
                        if (clean) {
                            instance.bridge().markClean();
                        }

                        state::Tree saved;
                        instance.save(saved, context);
                        state::Tree incoming = saved;
                        incoming.child("parameters").set("gain.gain", 0.25);
                        if (refuse) {
                            incoming.child("gain").set("refuse", true);
                        }
                        const std::string json = state::json::encode(incoming, false);
                        const std::vector<std::byte> bytes = state::binary::encode(incoming);
                        const std::span<const std::byte> data =
                            binary ? std::span<const std::byte>(bytes) : std::as_bytes(std::span(json));
                        KEEL_CHECK_EQ(instance.bridge().dirty(), !clean);

                        float seenByLoad = -1.0f;
                        float heardDuringLoad = -1.0f;
                        RefusingGain* model = instance.modelAs<RefusingGain>();
                        KEEL_REQUIRE(model != nullptr);
                        model->duringLoad = [&] {
                            seenByLoad = instance.values().get(gain);
                            heardDuringLoad = render();
                        };
                        base::Status status = base::Status::success();
                        if (step) {
                            // The step goes through the codec too, so JSON and binary both reach loadStep.
                            base::Result<state::Tree> decoded =
                                binary ? state::binary::decode(data) : state::json::decode(json);
                            KEEL_REQUIRE(decoded.ok());
                            status = instance.loadStep(decoded.value(), saved);
                        } else {
                            status = instance.loadBytes(data, context);
                        }
                        model->duringLoad = nullptr;
                        const float heardAfter = render();

                        // Model::load reads the incoming values on the Control thread either way, and the
                        // audio thread does not hear them while it runs.
                        KEEL_CHECK_EQ(seenByLoad, 0.25f);
                        KEEL_CHECK_EQ(heardDuringLoad, 1.75f);
                        if (refuse) {
                            KEEL_REQUIRE(!status.ok());
                            KEEL_CHECK(status.error().is(base::BaseError::Busy));
                            KEEL_CHECK_EQ(instance.values().get(gain), 1.75f);
                            KEEL_CHECK_EQ(heardAfter, 1.75f);
                            KEEL_CHECK_EQ(link.rescans, 0);
                            KEEL_CHECK_EQ(instance.bridge().dirty(), !clean);
                            KEEL_CHECK_EQ(model->loads(), 0u);
                        } else {
                            KEEL_CHECK(status.ok());
                            KEEL_CHECK_EQ(instance.values().get(gain), 0.25f);
                            KEEL_CHECK_EQ(heardAfter, 0.25f);
                            KEEL_CHECK_EQ(link.rescans, 1);
                            KEEL_CHECK_EQ(model->loads(), 1u);
                        }
                    }
                }
            }
        }
    }
}

// What the host automates while Model::load runs, on the audio thread, against a load that is
// refused: a refusal takes back only what the load wrote, and puts back what the audio side holds.
KEEL_TEST(processor_a_model_refusal_keeps_what_the_host_set_during_the_load) {
    const NonRealtime nrt;
    struct Case {
        StateContext context;
        bool step;
        bool refuse;
        bool automateBypass; ///< the bypass, which a preset load never writes; else the gain
    };
    for (const Case& c : {Case{StateContext::Preset, false, true, true}, Case{StateContext::Project, false, true, false},
                          Case{StateContext::Undo, true, true, true}, Case{StateContext::Project, false, false, false}}) {
        CountingLink link;
        Host host(nrt, Instance::create<RefusingGain>(nrt, link));
        KEEL_REQUIRE(host.configure(kRate, kMax).ok());
        Instance& instance = host.instance();
        const auto gain = instance.parameters().indexOf(GainModel::kGainId).value();
        const auto bypass = instance.bypassParameter();
        base::SamplePosition position = 0;
        const auto render = [&] {
            audio::View<float> in = host.input();
            for (uint32_t ch = 0; ch < in.numChannels(); ++ch) {
                for (Frames f = 0; f < kMax; ++f) {
                    in.at(ch, f) = 1.0f;
                }
            }
            static_cast<void>(host.process(kMax, position));
            position += kMax;
            return host.output().at(0, kMax - 1);
        };
        instance.values().set(gain, 1.75f);
        static_cast<void>(render());
        state::Tree saved;
        instance.save(saved, c.context);
        state::Tree incoming = saved;
        incoming.child("parameters").set("gain.gain", 0.25);
        if (c.refuse) {
            incoming.child("gain").set("refuse", true);
        }
        RefusingGain* model = instance.modelAs<RefusingGain>();
        KEEL_REQUIRE(model != nullptr);
        const std::uint32_t automated = c.automateBypass ? bypass : gain;
        model->duringLoad = [&] {
            host.pushAutomation(0, automated, 1.0f);
            static_cast<void>(render());
        };
        const base::Status status = c.step ? instance.loadStep(incoming, saved) : instance.load(incoming, c.context);
        model->duringLoad = nullptr;
        const float heardAfter = render();
        KEEL_CHECK_EQ(status.ok(), !c.refuse);
        if (c.refuse && c.automateBypass) {
            // Neither a preset load nor this step wrote the bypass: the host's value stays, and the
            // gain the load did write goes back.
            KEEL_CHECK_EQ(instance.values().get(bypass), 1.0f);
            KEEL_CHECK_EQ(instance.values().get(gain), 1.75f);
        } else if (c.refuse) {
            // The load wrote the gain and the host set it meanwhile: the value the audio side holds,
            // the host's, is what the refusal leaves.
            KEEL_CHECK_EQ(instance.values().get(gain), 1.0f);
            KEEL_CHECK_EQ(heardAfter, 1.0f);
        } else {
            // Recorded, not wanted: on success the batch publishes the loaded value over host
            // automation that reached the audio side while Model::load ran. Before 2026-09-24 the
            // batch closed before Model::load and the host's 1.0 survived. The host's next point
            // puts its value back.
            KEEL_CHECK_EQ(instance.values().get(gain), 0.25f);
            KEEL_CHECK_EQ(heardAfter, 0.25f);
        }
    }
}

// The batch now stays open for as long as Model::load takes, and a product's load can be long (a
// matrix rebuilt, a generation refused). The audio thread must go on as before for the whole of it:
// one bounded seqlock attempt per block, the old values, no allocation, lock or wait. A render thread
// runs blocks without pause while the Control thread loads through a model that holds the load open
// for at least 200 ms and until the render thread has run 64 blocks inside it (at most 10 s). A block
// counts as inside the load only when the load had begun before it started and had not reached its
// end after it finished, so a block that could have seen the published batch is never counted.
KEEL_TEST(processor_a_long_model_load_keeps_the_audio_thread_on_the_old_values) {
    const NonRealtime nrt;
    for (const bool refuse : {true, false}) {
        CountingLink link;
        Host host(nrt, Instance::create<RefusingGain>(nrt, link));
        KEEL_REQUIRE(host.configure(kRate, kMax).ok());
        Instance& instance = host.instance();
        const auto gain = instance.parameters().indexOf(GainModel::kGainId).value();
        instance.values().set(gain, 1.75f);
        audio::View<float> in = host.input();
        for (uint32_t c = 0; c < in.numChannels(); ++c) {
            for (Frames f = 0; f < kMax; ++f) {
                in.at(c, f) = 1.0f;
            }
        }
        state::Tree saved;
        instance.save(saved, StateContext::Project);
        state::Tree incoming = saved;
        incoming.child("parameters").set("gain.gain", 0.25);
        if (refuse) {
            incoming.child("gain").set("refuse", true);
        }
        const std::vector<std::byte> bytes = state::binary::encode(incoming);

        std::atomic<bool> loading{false};
        std::atomic<bool> loaded{false};
        std::atomic<bool> stop{false};
        std::atomic<uint32_t> blocks{0};
        std::atomic<uint32_t> blocksInLoad{0};
        std::atomic<uint32_t> wrongInLoad{0};
        std::atomic<uint32_t> blocksAfter{0};
        std::atomic<uint32_t> wrongAfter{0};
        std::atomic<uint32_t> notContinuing{0};
        const float expectedAfter = refuse ? 1.75f : 0.25f;
        const uint64_t violationsBefore = base::guard::totalViolations();
        keel::testing::RealtimeProbe::reset();
        base::guard::setHandler(&keel::testing::detail::countViolation);

        std::thread render([&] {
            base::SamplePosition position = 0;
            while (!stop.load()) {
                const bool loadingBefore = loading.load();
                const bool loadedBefore = loaded.load();
                const ProcessStatus status = host.process(kMax, position);
                position += kMax;
                const float first = host.output().at(0, 0);
                const float last = host.output().at(0, kMax - 1);
                const bool loadingAfter = loading.load();
                blocks.fetch_add(1);
                if (status != ProcessStatus::Continue) {
                    notContinuing.fetch_add(1);
                }
                if (loadingBefore && loadingAfter) {
                    blocksInLoad.fetch_add(1);
                    if (first != 1.75f || last != 1.75f) {
                        wrongInLoad.fetch_add(1);
                    }
                } else if (loadedBefore) {
                    blocksAfter.fetch_add(1);
                    if (first != expectedAfter || last != expectedAfter) {
                        wrongAfter.fetch_add(1);
                    }
                }
                std::this_thread::yield();
            }
        });
        const auto waitFor = [](const std::atomic<uint32_t>& counter, uint32_t target) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (counter.load() < target && std::chrono::steady_clock::now() < deadline) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        };
        waitFor(blocks, 16); // the render thread is running on the old values before the load starts
        if (blocks.load() < 16u) {
            // A starved render thread may not have copied 1.75 yet, and would then fail as a wrong
            // value inside the load: fail it as what it is.
            stop.store(true);
            render.join();
            base::guard::setHandler(nullptr);
            std::printf("    %s: the render thread ran %u blocks in 10 s before the load\n",
                        refuse ? "refused" : "accepted", blocks.load());
            KEEL_FAIL("render thread starved before the load began");
            return;
        }

        RefusingGain* model = instance.modelAs<RefusingGain>();
        KEEL_REQUIRE(model != nullptr);
        float seenByLoad = -1.0f;
        model->duringLoad = [&] {
            seenByLoad = instance.values().get(gain);
            loading.store(true);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            waitFor(blocksInLoad, 64);
            loading.store(false);
        };
        const auto loadStarted = std::chrono::steady_clock::now();
        const base::Status status = instance.loadBytes(std::span<const std::byte>(bytes), StateContext::Project);
        const auto loadMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - loadStarted).count();
        loaded.store(true);
        waitFor(blocksAfter, 16);
        stop.store(true);
        render.join();
        base::guard::setHandler(nullptr);
        model->duringLoad = nullptr;

        const uint32_t violations = keel::testing::RealtimeProbe::violations();
        const uint64_t counted = base::guard::totalViolations() - violationsBefore;
        KEEL_CHECK_EQ(status.ok(), !refuse);
        KEEL_CHECK_EQ(seenByLoad, 0.25f);
        KEEL_CHECK(blocksInLoad.load() >= 64u);
        KEEL_CHECK_EQ(wrongInLoad.load(), 0u);
        KEEL_CHECK(blocksAfter.load() >= 16u);
        KEEL_CHECK_EQ(wrongAfter.load(), 0u);
        KEEL_CHECK_EQ(notContinuing.load(), 0u);
        KEEL_CHECK_EQ(violations, 0u);
        KEEL_CHECK_EQ(counted, uint64_t{0});
        KEEL_CHECK_EQ(instance.values().get(gain), expectedAfter);
        std::printf("    %s: load took %lld ms; %u blocks, %u inside the load (%u wrong), %u after it (%u wrong), "
                    "%u RT-guard violations%s\n",
                    refuse ? "refused" : "accepted", static_cast<long long>(loadMs), blocks.load(), blocksInLoad.load(),
                    wrongInLoad.load(), blocksAfter.load(), wrongAfter.load(), violations,
                    base::guard::isCompiledIn() ? "" : " (allocation guard not compiled in)");
    }
}

KEEL_TEST(processor_frozen_v1_state_fixture_preserves_parameter_identity) {
    // Hand-authored compatibility fixture, deliberately not regenerated by save(). It fixes
    // the version-1 wire contract, not provenance from a previously released product binary.
    constexpr std::string_view fixture = R"({"format":"keel-instance","formatVersion":1,
        "context":2,"parameters":{"gain.mute":true,"removed.parameter":0.9,"gain.gain":0.375},
        "gain":{"version":1,"blocks":123}})";
    const NonRealtime nrt;
    CountingLink link;
    Host host(nrt, makeGain(nrt, link));
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    host.instance().values().set(host.instance().bypassParameter(), 1.0f);
    KEEL_REQUIRE(host.instance().loadBytes(std::as_bytes(std::span(fixture)), StateContext::Project).ok());
    const auto gain = host.instance().parameters().indexOf(GainModel::kGainId).value();
    const auto mute = host.instance().parameters().indexOf(GainModel::kMuteId).value();
    KEEL_CHECK_EQ(host.instance().values().get(gain), 0.375f);
    KEEL_CHECK_EQ(host.instance().values().get(mute), 1.0f);
    KEEL_CHECK_EQ(host.instance().values().get(host.instance().bypassParameter()), 0.0f);
    KEEL_CHECK_EQ(host.instance().modelAs<GainModel>()->loadedBlocks(), 123u);
    KEEL_CHECK_EQ(link.rescans, 1);
}

// A preset is a sound. A parameter marked NotInPresets, and the bypass, are the player's and the
// host's: a preset neither saves them nor changes them, whether it carries them or not, while a
// project restores them like anything else (A Moment In Time, 2026-09-23: stepping through presets
// while EXPAND held a capture switched EXPAND off on every load, and a preset loaded on a bypassed
// plug-in un-bypassed it).
KEEL_TEST(processor_a_preset_leaves_session_parameters_and_the_bypass_where_they_are) {
    const NonRealtime nrt;
    CountingLink link;
    Host host(nrt, Instance::create<HoldingGain>(nrt, link));
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    Instance& instance = host.instance();
    const auto gain = instance.parameters().indexOf(GainModel::kGainId).value();
    const auto hold = instance.parameters().indexOf(HoldingGain::kHoldId).value();
    const auto bypass = instance.bypassParameter();
    instance.values().set(gain, 1.5f);
    instance.values().set(hold, 1.0f);
    instance.values().set(bypass, 1.0f);

    state::Tree preset;
    instance.save(preset, StateContext::Preset);
    KEEL_REQUIRE(preset.findChild("parameters") != nullptr);
    KEEL_CHECK(preset.findChild("parameters")->has("gain.gain"));
    KEEL_CHECK_FALSE(preset.findChild("parameters")->has("gain.hold"));
    KEEL_CHECK_FALSE(preset.findChild("parameters")->has(params::kBypassId.view()));

    // The preset's sound comes back; the hold and the bypass stay where the player left them.
    instance.values().set(gain, 0.25f);
    KEEL_REQUIRE(instance.load(preset, StateContext::Preset).ok());
    KEEL_CHECK_EQ(instance.values().get(gain), 1.5f);
    KEEL_CHECK_EQ(instance.values().get(hold), 1.0f);
    KEEL_CHECK_EQ(instance.values().get(bypass), 1.0f);

    // Even a preset that does carry them - an old one, or a hand-written one - does not move them.
    state::Tree carrying = preset;
    carrying.child("parameters").set("gain.hold", 0.0);
    carrying.child("parameters").set(params::kBypassId.view(), 0.0);
    KEEL_REQUIRE(instance.load(carrying, StateContext::Preset).ok());
    KEEL_CHECK_EQ(instance.values().get(hold), 1.0f);
    KEEL_CHECK_EQ(instance.values().get(bypass), 1.0f);

    // A preset with no parameter block resets the sound to its defaults, and still not these.
    state::Tree empty;
    empty.set("format", "keel-instance");
    KEEL_REQUIRE(instance.load(empty, StateContext::Preset).ok());
    KEEL_CHECK_EQ(instance.values().get(gain), params::defaultPlainSnapped(HoldingGain::table().at(gain)));
    KEEL_CHECK_EQ(instance.values().get(hold), 1.0f);
    KEEL_CHECK_EQ(instance.values().get(bypass), 1.0f);

    // A project is the session: it saves and restores both.
    state::Tree project;
    instance.save(project, StateContext::Project);
    KEEL_CHECK(project.findChild("parameters")->has("gain.hold"));
    KEEL_CHECK(project.findChild("parameters")->has(params::kBypassId.view()));
    KEEL_REQUIRE(instance.load(carrying, StateContext::Project).ok());
    KEEL_CHECK_EQ(instance.values().get(hold), 0.0f);
    KEEL_CHECK_EQ(instance.values().get(bypass), 0.0f);
}

// The context is written into saved state, so the numbers stay what they were: a new one goes last.
static_assert(static_cast<int>(StateContext::Preset) == 0 && static_cast<int>(StateContext::Duplicate) == 1 &&
              static_cast<int>(StateContext::Project) == 2 && static_cast<int>(StateContext::Undo) == 3);

// An undo snapshot restores an edit: every parameter comes back as from a project, the session ones and
// the bypass included, and the window's size is neither saved nor put back (state_context.hpp).
KEEL_TEST(processor_an_undo_snapshot_keeps_every_parameter_and_leaves_the_window_alone) {
    const NonRealtime nrt;
    CountingLink link;
    Host host(nrt, Instance::create<HoldingGain>(nrt, link));
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    Instance& instance = host.instance();
    const auto gain = instance.parameters().indexOf(GainModel::kGainId).value();
    const auto hold = instance.parameters().indexOf(HoldingGain::kHoldId).value();
    const auto bypass = instance.bypassParameter();
    KEEL_CHECK(std::string_view(toString(StateContext::Undo)) == "undo");
    instance.values().set(gain, 1.5f);
    instance.values().set(hold, 1.0f);
    instance.values().set(bypass, 1.0f);
    instance.setEditorState({840.0f, 520.0f, 1.25f});

    state::Tree snapshot;
    instance.save(snapshot, StateContext::Undo);
    KEEL_REQUIRE(snapshot.findChild("parameters") != nullptr);
    KEEL_CHECK(snapshot.findChild("parameters")->has("gain.hold"));
    KEEL_CHECK(snapshot.findChild("parameters")->has(params::kBypassId.view()));
    KEEL_CHECK(snapshot.findChild("editor") == nullptr);
    KEEL_CHECK_EQ(snapshot.get<std::int64_t>("context", -1), std::int64_t{3});

    instance.values().set(gain, 0.25f);
    instance.values().set(hold, 0.0f);
    instance.values().set(bypass, 0.0f);
    instance.setEditorState({1200.0f, 700.0f, 1.0f});
    // A snapshot that does carry a size - one taken as a project - still does not move the window.
    state::Tree sized = snapshot;
    sized.child("editor").set("width", 640.0);
    sized.child("editor").set("height", 480.0);
    sized.child("editor").set("zoom", 1.0);
    KEEL_REQUIRE(instance.load(sized, StateContext::Undo).ok());
    KEEL_CHECK_EQ(instance.values().get(gain), 1.5f);
    KEEL_CHECK_EQ(instance.values().get(hold), 1.0f);
    KEEL_CHECK_EQ(instance.values().get(bypass), 1.0f);
    KEEL_CHECK_EQ(instance.editorState().width, 1200.0f);
    KEEL_CHECK_EQ(instance.editorState().height, 700.0f);
    KEEL_CHECK(instance.modelAs<HoldingGain>()->loadedContext() == StateContext::Undo);
}

KEEL_TEST(processor_state_keeps_the_editor_size_in_projects_not_presets) {
    const NonRealtime nrt;
    CountingLink link;
    Host source(nrt, makeGain(nrt, link));
    KEEL_REQUIRE(source.configure(kRate, kMax).ok());
    Instance& instance = source.instance();
    KEEL_CHECK_EQ(instance.editorState().width, 0.0f); // nothing is recorded until an editor is resized
    state::Tree untouched;
    instance.save(untouched, StateContext::Project);
    KEEL_CHECK(untouched.findChild("editor") == nullptr);

    instance.setEditorState({840.0f, 520.5f, 1.25f});
    for (const StateContext context : {StateContext::Project, StateContext::Duplicate}) {
        for (const bool binary : {true, false}) {
            state::Tree tree;
            instance.save(tree, context);
            const std::vector<std::byte> bytes = state::binary::encode(tree);
            const std::string json = state::json::encode(tree, false);
            CountingLink targetLink;
            Host target(nrt, makeGain(nrt, targetLink));
            KEEL_REQUIRE(target.configure(kRate, kMax).ok());
            KEEL_REQUIRE(target.instance().loadBytes(binary ? std::span<const std::byte>(bytes) : std::as_bytes(std::span(json)), context).ok());
            const Instance::EditorState restored = target.instance().editorState();
            KEEL_CHECK_EQ(restored.width, 840.0f);
            KEEL_CHECK_EQ(restored.height, 520.5f);
            KEEL_CHECK_EQ(restored.zoom, 1.25f);
        }
    }

    // A preset is a sound: it carries no window size, and loading anything as a preset leaves the
    // window's size alone.
    state::Tree preset;
    instance.save(preset, StateContext::Preset);
    KEEL_CHECK(preset.findChild("editor") == nullptr);
    CountingLink otherLink;
    Host other(nrt, makeGain(nrt, otherLink));
    KEEL_REQUIRE(other.configure(kRate, kMax).ok());
    other.instance().setEditorState({600.0f, 400.0f, 1.0f});
    KEEL_REQUIRE(other.instance().loadBytes(instance.saveBytes(StateContext::Project), StateContext::Preset).ok());
    KEEL_CHECK_EQ(other.instance().editorState().width, 600.0f);

    // A size no window could have had is ignored, and the load itself still succeeds.
    state::Tree broken;
    instance.save(broken, StateContext::Project);
    broken.child("editor").set("width", -3.0);
    CountingLink guardedLink;
    Host guarded(nrt, makeGain(nrt, guardedLink));
    KEEL_REQUIRE(guarded.configure(kRate, kMax).ok());
    KEEL_REQUIRE(guarded.instance().load(broken, StateContext::Project).ok());
    KEEL_CHECK_EQ(guarded.instance().editorState().width, 0.0f);
}

KEEL_TEST(processor_process_is_realtime_safe) {
    if (!base::guard::isCompiledIn()) {
        KEEL_SKIP("allocation guard is compiled into Guarded test executables only");
    }
    const NonRealtime nrt;
    CountingLink link;
    Host host(nrt, makeGain(nrt, link, 8));
    KEEL_CHECK(host.configure(kRate, kMax).ok());
    fillRamp(host.input());
    const uint32_t gain = GainModel::table().indexOf(GainModel::kGainId).value();
    const events::NoteId note{.channel = 0, .key = 60};

    const uint64_t allocationsBefore = base::guard::allocationCount();
    uint32_t violations = 0;
    ProcessStatus last = ProcessStatus::Error;
    {
        keel::testing::RealtimeProbe probe;
        for (int b = 0; b < 6; ++b) {
            host.pushAutomation(3, gain, b % 2 == 0 ? 1.5f : 0.5f);
            static_cast<void>(host.eventsIn().push(events::Event::makeNoteOn(1, note, 1.0f)));
            static_cast<void>(host.eventsIn().push(events::Event::makeNoteOff(9, note, 0.5f)));
            if (b == 2) {
                host.pushAutomation(0, host.instance().bypassParameter(), 1.0f);
            }
            last = host.process(kMax, static_cast<base::SamplePosition>(b) * kMax + 5); // and its publication
        }
        host.instance().reset();
        violations = keel::testing::RealtimeProbe::violations();
    }
    KEEL_CHECK_EQ(violations, 0u);
    KEEL_CHECK_EQ(base::guard::allocationCount() - allocationsBefore, 0u);
    KEEL_CHECK(last == ProcessStatus::Continue);
}

KEEL_TEST(instance_load_bytes_unwraps_a_preset_envelope) {
    // A preset file (docs/PRESETS.md) is the keel-preset envelope around the instance's state:
    // loadBytes() takes it like the bare state, so every state path loads presets.
    NonRealtime nrt;
    HostLink link;
    Host host(nrt, makeGain(nrt, link));
    KEEL_REQUIRE(host.configure(48000.0, 64).ok());
    const std::uint32_t gain = host.instance().parameters().indexOf(GainModel::kGainId).value_or(0);
    const std::string envelope = "{\"format\": \"keel-preset\", \"formatVersion\": 1, \"meta\": {\"name\": \"Half\"}, "
                                 "\"modules\": {\"format\": \"keel-instance\", \"formatVersion\": 1, \"parameters\": {\"gain.gain\": 0.5}}}";
    host.instance().bridge().set(gain, 1.75f);
    KEEL_CHECK(host.instance().bridge().dirty());
    KEEL_REQUIRE(host.instance().loadBytes(std::as_bytes(std::span<const char>(envelope.data(), envelope.size())), StateContext::Preset).ok());
    KEEL_CHECK_NEAR(host.instance().values().get(gain), 0.5f, 1e-6f);
    KEEL_CHECK_FALSE(host.instance().bridge().dirty());

    // A newer envelope is refused; the value stays.
    const std::string newer = "{\"format\": \"keel-preset\", \"formatVersion\": 99, \"meta\": {}, \"modules\": {}}";
    KEEL_CHECK_FALSE(host.instance().loadBytes(std::as_bytes(std::span<const char>(newer.data(), newer.size())), StateContext::Preset).ok());
    KEEL_CHECK_NEAR(host.instance().values().get(gain), 0.5f, 1e-6f);
}
