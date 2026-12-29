// The standalone adapter over the null backend: configuration from the stream's format, block
// assembly (direct device views and the copy paths), MIDI to events with frame offsets, events
// back to MIDI, the transport, sessions, parameter text, and the Control-side housekeeping
// (reopen after a failure or a restart request, flushing while stopped).

#include <keel/audio/buffer.hpp>
#include <keel/base/file.hpp>
#include <keel/base/clock.hpp>
#include <keel/devices/detail/stream_support.hpp>
#include <keel/devices/null_backend.hpp>
#include <keel/events/event.hpp>
#include <keel/formats/standalone/host.hpp>
#include <keel/params/table.hpp>
#include <keel/processor/testing/control_tick_model.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/sidechain_model.hpp>
#include <keel/rt/scope.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace keel;
using namespace keel::formats::standalone;

namespace {

/// A stereo-only tone generator that records what its blocks carried.
class ToneModel : public processor::ModelBase {
public:
    static const params::Table& table() {
        static const params::Table kTable = [] {
            params::Table::Builder builder;
            builder.group("Tone");
            builder.add(params::Spec{.id = params::Id::of("tone.level"),
                                     .name = "Level",
                                     .shortName = "Lvl",
                                     .unit = "",
                                     .mapping = params::Mapping::linear(0.0f, 1.0f),
                                     .defaultPlain = 0.5f,
                                     .smoothing = {params::Smoothing::None, 0.0f},
                                     .flags = params::Automatable});
            return builder.build();
        }();
        return kTable;
    }
    static const processor::Spec& spec() {
        static constexpr audio::ChannelLayout kLayouts[] = {audio::ChannelLayout::stereo()};
        static constexpr processor::BusSpec kBuses[] = {
            processor::BusSpec{"out", processor::BusDirection::Output, processor::BusKind::Main,
                               std::span<const audio::ChannelLayout>(kLayouts), false, processor::BusSpec::kNoPair},
        };
        static constexpr processor::NotePortSpec kNotePorts[] = {
            processor::NotePortSpec{"notes", processor::BusDirection::Input, processor::DialectEvents | processor::DialectMidi1,
                                    processor::DialectEvents},
        };
        static const processor::Spec kSpec = [] {
            processor::Spec spec;
            spec.id = "org.keel.testing.tone";
            spec.name = "Tone";
            spec.vendor = "Keel";
            spec.version = processor::Version{1, 0, 0};
            spec.categories = processor::CategoryInstrument;
            spec.buses = std::span<const processor::BusSpec>(kBuses);
            spec.notePorts = std::span<const processor::NotePortSpec>(kNotePorts);
            spec.parameters = &table();
            spec.stateSchema = state::Schema{"tone", 1};
            spec.controlInterval = 32;
            return spec;
        }();
        return kSpec;
    }

    base::Status configure(const processor::Configure& configure) {
        levelIndex_ = table().indexOf(params::Id::of("tone.level")).value_or(0);
        configuredChannels = configure.buses.empty() ? 0 : configure.buses[0].layout.channelCount();
        maxFrames = configure.maxFrames;
        return {};
    }
    void activate() noexcept {}
    void deactivate() noexcept {}
    void reset() noexcept {}
    processor::ProcessStatus process(processor::Block& block) noexcept {
        ++blocks;
        const float level = block.lane(levelIndex_).last();
        for (std::uint32_t c = 0; c < block.outputs[0].audio.numChannels(); ++c) {
            for (base::Frames f = 0; f < block.frames; ++f) {
                block.outputs[0].audio.at(c, f) = level * (c == 0 ? 1.0f : -1.0f);
            }
        }
        if (block.transport != nullptr) {
            lastPpq = block.transport->ppqPosition;
            lastBpm = block.transport->bpm;
            lastPlaying = block.transport->playing;
        }
        lastPosition = block.position;
        eventCount = 0;
        rawCount = 0;
        for (const events::Event& e : *block.eventsIn) {
            if (eventCount < 16) {
                eventFrames[eventCount] = e.frame;
                eventKinds[eventCount] = e.kind;
                eventValues[eventCount] = e.kind == events::EventKind::NoteExpression ? e.expression.value
                                          : e.kind == events::EventKind::Midi1      ? static_cast<double>(e.midi1.status())
                                                                                    : 0.0;
                eventExpressions[eventCount] =
                    e.kind == events::EventKind::NoteExpression ? e.expression.kind : events::ExpressionKind::Volume;
            }
            ++eventCount;
            if (e.kind == events::EventKind::Midi1) {
                ++rawCount;
            }
            if (e.kind == events::EventKind::NoteOff && block.eventsOut != nullptr) {
                static_cast<void>(block.eventsOut->push(events::Event::makeMidi1(e.frame, 0xB0, 64, 0, 3)));
            }
        }
        return processor::ProcessStatus::Continue;
    }
    void flush(const events::Stream& in, events::Stream&) noexcept { flushedEvents += in.size(); }
    void save(state::Tree& tree, processor::StateContext) const { tree.set("blocks", static_cast<std::int64_t>(blocks)); }
    base::Status load(const state::Tree& tree, processor::StateContext) {
        loadedBlocks = static_cast<std::uint64_t>(tree.get<std::int64_t>("blocks", 0));
        return {};
    }
    base::Frames latency() const noexcept { return 0; }
    base::Frames tail() const noexcept { return 0; }

    std::uint32_t configuredChannels = 0;
    base::Frames maxFrames = 0;
    std::uint64_t blocks = 0;
    double lastPpq = -1.0;
    double lastBpm = 0.0;
    bool lastPlaying = false;
    base::SamplePosition lastPosition = -1;
    std::uint32_t eventCount = 0;
    std::uint32_t rawCount = 0;
    base::Frames eventFrames[16] = {};
    events::EventKind eventKinds[16] = {};
    double eventValues[16] = {};                       ///< an expression's value, a raw message's status
    events::ExpressionKind eventExpressions[16] = {};  ///< an expression's kind
    std::uint32_t flushedEvents = 0;
    std::uint64_t loadedBlocks = 0;

private:
    std::uint32_t levelIndex_ = 0;
};

static_assert(processor::Model<ToneModel>);

/// The tone model with its note port taking a channel's bend and pressure raw (ADR-0055).
class RawVoiceToneModel : public ToneModel {
public:
    static const processor::Spec& spec() {
        static constexpr processor::NotePortSpec kNotePorts[] = {
            processor::NotePortSpec{"notes", processor::BusDirection::Input, processor::DialectEvents | processor::DialectMidi1,
                                    processor::DialectEvents, processor::ChannelVoice::RawOnly},
        };
        static const processor::Spec kSpec = [] {
            processor::Spec s = ToneModel::spec();
            s.id = "org.keel.testing.tone-raw-voice";
            s.notePorts = std::span<const processor::NotePortSpec>(kNotePorts);
            return s;
        }();
        return kSpec;
    }
};

/// The tone model with its note port declaring a twelve-semitone bend range (ADR-0055).
class WideBendToneModel : public ToneModel {
public:
    static const processor::Spec& spec() {
        static constexpr processor::NotePortSpec kNotePorts[] = {
            processor::NotePortSpec{"notes", processor::BusDirection::Input, processor::DialectEvents | processor::DialectMidi1,
                                    processor::DialectEvents, processor::ChannelVoice::FormatDefault, 12.0f},
        };
        static const processor::Spec kSpec = [] {
            processor::Spec s = ToneModel::spec();
            s.id = "org.keel.testing.tone-wide-bend";
            s.notePorts = std::span<const processor::NotePortSpec>(kNotePorts);
            return s;
        }();
        return kSpec;
    }
};

static_assert(processor::Model<RawVoiceToneModel>);
static_assert(processor::Model<WideBendToneModel>);

/// A stereo-only effect: copies its input to its output and records the input's constant mask.
class ThroughModel : public processor::ModelBase {
public:
    static const params::Table& table() {
        static const params::Table kTable = [] {
            params::Table::Builder builder;
            builder.group("Through");
            builder.add(params::Spec{.id = params::Id::of("through.trim"),
                                     .name = "Trim",
                                     .shortName = "Trim",
                                     .unit = "",
                                     .mapping = params::Mapping::linear(0.0f, 1.0f),
                                     .defaultPlain = 1.0f,
                                     .smoothing = {params::Smoothing::None, 0.0f},
                                     .flags = params::Automatable});
            return builder.build();
        }();
        return kTable;
    }
    static const processor::Spec& spec() {
        static constexpr audio::ChannelLayout kLayouts[] = {audio::ChannelLayout::stereo()};
        static constexpr processor::BusSpec kBuses[] = {
            processor::BusSpec{"in", processor::BusDirection::Input, processor::BusKind::Main,
                               std::span<const audio::ChannelLayout>(kLayouts), false, 1},
            processor::BusSpec{"out", processor::BusDirection::Output, processor::BusKind::Main,
                               std::span<const audio::ChannelLayout>(kLayouts), false, 0},
        };
        static const processor::Spec kSpec = [] {
            processor::Spec spec;
            spec.id = "org.keel.testing.through";
            spec.name = "Through";
            spec.vendor = "Keel";
            spec.version = processor::Version{1, 0, 0};
            spec.categories = processor::CategoryAudioEffect;
            spec.buses = std::span<const processor::BusSpec>(kBuses);
            spec.parameters = &table();
            spec.stateSchema = state::Schema{"through", 1};
            spec.controlInterval = 32;
            return spec;
        }();
        return kSpec;
    }

    base::Status configure(const processor::Configure&) { return {}; }
    void activate() noexcept {}
    void deactivate() noexcept {}
    void reset() noexcept {}
    processor::ProcessStatus process(processor::Block& block) noexcept {
        const processor::InputBus& in = block.inputs[0];
        lastMask = in.constantMask;
        for (std::uint32_t c = 0; c < 2; ++c) {
            for (base::Frames f = 0; f < block.frames; ++f) {
                block.outputs[0].audio.at(c, f) = in.audio.at(c, f);
            }
        }
        return processor::ProcessStatus::Continue;
    }
    void flush(const events::Stream&, events::Stream&) noexcept {}
    void save(state::Tree&, processor::StateContext) const {}
    base::Status load(const state::Tree&, processor::StateContext) { return {}; }
    base::Frames latency() const noexcept { return 0; }
    base::Frames tail() const noexcept { return 0; }

    processor::ConstantMask lastMask = 0;
};

static_assert(processor::Model<ThroughModel>);

/// An unpaced backend whose stream can be told to fail, for the reopen logic.
class FlakyStream final : public devices::AudioStream {
public:
    FlakyStream(const base::NonRealtime& nrt, devices::StreamClient& client, const devices::StreamConfig& config)
        : client_(&client), context_(nrt, rt::RealtimeThreadContext::Config{}) {
        info_.sampleRate = 48000.0;
        info_.bufferFrames = config.bufferFrames > 0 ? config.bufferFrames : 64;
        info_.outputChannels = 2;
        info_.backend = "flaky";
        info_.outputDevice = "Flaky";
        output_ = audio::Buffer<float>(nrt, 2, info_.bufferFrames);
    }
    base::Status start(const base::NonRealtime&) override {
        client_->streamStarted(info_);
        running_ = true;
        ++starts;
        return {};
    }
    void stop(const base::NonRealtime&) override {
        if (running_) {
            running_ = false;
            client_->streamStopped();
        }
    }
    bool running() const noexcept override { return running_; }
    bool failed() const noexcept override { return failed_; }
    const devices::StreamInfo& info() const noexcept override { return info_; }
    devices::StreamStats stats() const noexcept override { return stats_.snapshot(); }
    void pump() noexcept {
        devices::detail::runCallback(context_, *client_, {}, output_.view(), info_.bufferFrames, position_, info_.sampleRate, stats_);
        position_ += info_.bufferFrames;
    }
    void fail() noexcept { failed_ = true; }
    int starts = 0;

private:
    devices::StreamClient* client_;
    rt::RealtimeThreadContext context_;
    devices::StreamInfo info_;
    audio::Buffer<float> output_;
    devices::detail::StatsAccumulator stats_;
    bool running_ = false;
    bool failed_ = false;
    base::SamplePosition position_ = 0;
};

class FlakyBackend final : public devices::AudioBackend {
public:
    const char* name() const noexcept override { return "flaky"; }
    base::Result<std::vector<devices::DeviceInfo>> enumerate(const base::NonRealtime&, devices::Direction) override {
        return std::vector<devices::DeviceInfo>{};
    }
    base::Result<std::unique_ptr<devices::AudioStream>> open(const base::NonRealtime& nrt, const devices::StreamConfig& config,
                                                             devices::StreamClient& client) override {
        ++opens;
        if (refuse) {
            return base::baseError(base::BaseError::Busy, "refused");
        }
        auto stream = std::make_unique<FlakyStream>(nrt, client, config);
        last = stream.get();
        return std::unique_ptr<devices::AudioStream>(std::move(stream));
    }
    bool takeDevicesChanged() noexcept override {
        const bool c = changed;
        changed = false;
        return c;
    }
    FlakyStream* last = nullptr;
    int opens = 0;
    bool refuse = false;
    bool changed = false;
};

struct Rig {
    const base::NonRealtime nrt;
    devices::NullAudioBackend* backend = nullptr;
    std::unique_ptr<Host> host;

    explicit Rig(const HostOptions& options = {}, std::uint32_t channels = 2) {
        devices::NullBackendOptions nullOptions;
        nullOptions.paced = false;
        nullOptions.bufferFrames = 256;
        nullOptions.channels = channels;
        auto owned = std::make_unique<devices::NullAudioBackend>(nullOptions);
        backend = owned.get();
        auto manager = std::make_unique<devices::DeviceManager>();
        manager->addAudioBackend(std::move(owned));
        manager->addMidiBackend(std::make_unique<devices::NullMidiBackend>());
        host = std::make_unique<Host>(nrt, options, std::move(manager));
    }
};

/// A device-shaped block over the test's own buffers, with a realtime token.
struct DeviceBlock {
    rt::RealtimeThreadContext context;
    audio::Buffer<float> in;
    audio::Buffer<float> out;
    DeviceBlock(const base::NonRealtime& nrt, std::uint32_t inChannels, std::uint32_t outChannels, base::Frames frames)
        : context(nrt, rt::RealtimeThreadContext::Config{}), in(nrt, inChannels, frames), out(nrt, outChannels, frames) {}

    void render(Host& host, base::Frames frames, base::SamplePosition position, std::uint64_t budgetNanos = 5'000'000) {
        rt::RealtimeScope scope(context, budgetNanos);
        devices::StreamBlock block;
        block.input = in.numChannels() > 0 ? in.constView().slice(0, frames) : audio::View<const float>{};
        block.output = out.view(frames);
        block.frames = frames;
        block.position = position;
        block.budgetNanos = budgetNanos;
        block.rt = &scope.token();
        host.render(block);
    }
};

devices::MidiMessage midi(std::uint8_t status, std::uint8_t d1, std::uint8_t d2, std::uint64_t stamp) {
    devices::MidiMessage m;
    m.bytes[0] = status;
    m.bytes[1] = d1;
    m.bytes[2] = d2;
    m.size = devices::midiMessageSize(status);
    m.timestampNanos = stamp;
    return m;
}

} // namespace

KEEL_TEST(standalone_configures_the_instance_from_the_stream) {
    Rig rig;
    Host& host = *rig.host;
    devices::StreamConfig config;
    KEEL_CHECK(!host.openStream(config).ok()); // no instance yet
    KEEL_REQUIRE(host.createInstance(&makeInstance<processor::testing::GainModel>).ok());
    KEEL_CHECK(!host.createInstance(&makeInstance<processor::testing::GainModel>).ok());
    config.outputDevice = devices::NullAudioBackend::kOutputId;
    config.inputDevice = devices::NullAudioBackend::kInputId;
    KEEL_REQUIRE(host.openStream(config).ok());
    KEEL_CHECK(host.streamRunning());
    KEEL_REQUIRE(host.streamInfo() != nullptr);
    KEEL_CHECK_EQ(host.streamInfo()->bufferFrames, 256u);
    KEEL_CHECK(host.instance().isActive());
    KEEL_CHECK_EQ(host.instance().configuration().maxFrames, 256u);
    KEEL_CHECK_NEAR(host.instance().configuration().sampleRate, 48000.0, 1e-9);
    rig.backend->pump(rig.nrt, 4);
    KEEL_CHECK_EQ(host.stats().blocks, std::uint64_t{4});
    KEEL_CHECK_EQ(host.streamStats().callbacks, std::uint64_t{4});
    KEEL_CHECK_EQ(host.instance().modelAs<processor::testing::GainModel>()->blocks(), std::uint64_t{4});
    host.closeStream();
    KEEL_CHECK_FALSE(host.streamRunning());
    KEEL_CHECK_FALSE(host.instance().isActive());
    KEEL_CHECK_EQ(host.streamStats().callbacks, std::uint64_t{4}); // the closed stream's final statistics
    KEEL_CHECK(host.streamInfo() == nullptr);
}

KEEL_TEST(standalone_passes_device_input_to_output_directly) {
    Rig rig;
    Host& host = *rig.host;
    KEEL_REQUIRE(host.createInstance(&makeInstance<processor::testing::GainModel>).ok());
    devices::StreamConfig config;
    config.inputDevice = devices::NullAudioBackend::kInputId;
    KEEL_REQUIRE(host.openStream(config).ok());
    DeviceBlock block(rig.nrt, 2, 2, 256);
    for (std::uint32_t c = 0; c < 2; ++c) {
        for (std::uint32_t f = 0; f < 256; ++f) {
            block.in.view().at(c, f) = static_cast<float>(f + 1) * (c == 0 ? 0.001f : -0.001f);
        }
    }
    block.render(host, 200, 0);
    for (std::uint32_t c = 0; c < 2; ++c) {
        for (std::uint32_t f = 0; f < 200; ++f) {
            KEEL_CHECK_NEAR(block.out.view().at(c, f), block.in.view().at(c, f), 1e-6f); // gain 1.0
        }
    }
    KEEL_CHECK_EQ(block.out.view().at(0, 200), 0.0f); // beyond the block: untouched
    KEEL_CHECK_EQ(host.stats().blocks, std::uint64_t{1});
    KEEL_CHECK_EQ(host.stats().processErrors, std::uint64_t{0});
    processor::DeadlineSample sample;
    KEEL_REQUIRE(host.instance().feeds().deadlines.read(sample));
    KEEL_CHECK_EQ(sample.blocks, std::uint64_t{1});
    KEEL_CHECK(sample.lastNs > 0.0);
    KEEL_CHECK(sample.budgetPercent > 0.0);
}

KEEL_TEST(standalone_copies_when_the_device_has_fewer_channels) {
    Rig rig({}, 1); // a mono device; the tone model only offers stereo
    Host& host = *rig.host;
    KEEL_REQUIRE(host.createInstance(&makeInstance<ToneModel>).ok());
    KEEL_REQUIRE(host.openStream(devices::StreamConfig{}).ok());
    KEEL_REQUIRE_EQ(host.streamInfo()->outputChannels, 1u);
    const ToneModel* tone = host.instance().modelAs<ToneModel>();
    KEEL_REQUIRE(tone != nullptr);
    KEEL_CHECK_EQ(tone->configuredChannels, 2u); // the layout stays stereo; the copy drops the second channel
    DeviceBlock block(rig.nrt, 0, 1, 256);
    block.render(host, 256, 0);
    for (std::uint32_t f = 0; f < 256; ++f) {
        KEEL_CHECK_NEAR(block.out.view().at(0, f), 0.5f, 1e-6f);
    }
    // A wider device: the bus renders straight into the device buffer; both channels arrive.
    Rig wide({}, 4);
    KEEL_REQUIRE(wide.host->createInstance(&makeInstance<ToneModel>).ok());
    KEEL_REQUIRE(wide.host->openStream(devices::StreamConfig{}).ok());
    DeviceBlock wideBlock(wide.nrt, 0, 4, 256);
    wideBlock.render(*wide.host, 128, 0);
    KEEL_CHECK_NEAR(wideBlock.out.view().at(0, 5), 0.5f, 1e-6f);
    KEEL_CHECK_NEAR(wideBlock.out.view().at(1, 5), -0.5f, 1e-6f);
    KEEL_CHECK_EQ(wideBlock.out.view().at(2, 5), 0.0f);
    KEEL_CHECK_EQ(wideBlock.out.view().at(3, 5), 0.0f);
}

// Spectral Scrambler's ask (KEEL_AUDIT.md §2.5): an effect's standalone must not feed the speakers
// back into the microphone before the person asks for the input. Switched off, the model hears
// silence it can skip (the constant bits) on both of the host's input paths - the device buffer
// used directly, and the copy when the device has fewer channels than the bus - and switching back
// needs no reopen.
KEEL_TEST(standalone_an_input_switched_off_reaches_the_model_as_silence_and_back_without_a_reopen) {
    for (const std::uint32_t deviceChannels : {2u, 1u}) {
        Rig rig({}, deviceChannels);
        Host& host = *rig.host;
        KEEL_REQUIRE(host.createInstance(&makeInstance<ThroughModel>).ok());
        KEEL_CHECK(host.modelTakesAudioInput());
        KEEL_CHECK(host.inputEnabled()); // the host's default; the application shell chooses the model's
        devices::StreamConfig config;
        config.inputDevice = devices::NullAudioBackend::kInputId;
        KEEL_REQUIRE(host.openStream(config).ok());
        KEEL_REQUIRE_EQ(host.streamInfo()->inputChannels, deviceChannels);
        const ThroughModel* model = host.instance().modelAs<ThroughModel>();
        KEEL_REQUIRE(model != nullptr);
        DeviceBlock block(rig.nrt, deviceChannels, deviceChannels, 256);
        for (std::uint32_t c = 0; c < deviceChannels; ++c) {
            for (std::uint32_t f = 0; f < 256; ++f) {
                block.in.view().at(c, f) = c == 0 ? 0.25f : -0.5f;
            }
        }

        host.setInputEnabled(false);
        KEEL_CHECK_FALSE(host.inputEnabled());
        block.render(host, 256, 0);
        float loudest = 0.0f;
        for (std::uint32_t c = 0; c < deviceChannels; ++c) {
            for (std::uint32_t f = 0; f < 256; ++f) {
                loudest = std::max(loudest, std::fabs(block.out.view().at(c, f)));
            }
        }
        std::printf("    %u-channel device, input off: loudest output %.3f, input constant mask %llu\n", deviceChannels,
                    static_cast<double>(loudest), static_cast<unsigned long long>(model->lastMask));
        KEEL_CHECK_EQ(loudest, 0.0f);
        KEEL_CHECK_EQ(model->lastMask, processor::allConstant(2));

        host.setInputEnabled(true);
        block.render(host, 256, 256);
        KEEL_CHECK_NEAR(block.out.view().at(0, 100), 0.25f, 1e-6f);
        if (deviceChannels == 2) {
            KEEL_CHECK_NEAR(block.out.view().at(1, 100), -0.5f, 1e-6f);
            KEEL_CHECK_EQ(model->lastMask, processor::ConstantMask{0});
        }
        KEEL_CHECK(host.streamRunning());
        KEEL_CHECK_EQ(host.stats().blocks, std::uint64_t{2});
    }

    Rig tone;
    KEEL_REQUIRE(tone.host->createInstance(&makeInstance<ToneModel>).ok());
    KEEL_CHECK_FALSE(tone.host->modelTakesAudioInput()); // an instrument: no input to switch
}

// COLLISION's ask (2026-09-25): only the main input bus was ever fed, so a sidechain product's
// standalone could never hear its key, whatever device it was given. The device's input channels are
// now dealt out - the main input from the first channel, then the other input buses in Spec order from
// what is left - and a bus the device cannot reach hears silence and says so (Host::inputFeeds).
KEEL_TEST(standalone_deals_the_device_input_to_the_sidechain_after_the_main_input) {
    struct Case {
        std::uint32_t deviceChannels;
        std::uint32_t sideFirst;
        std::uint32_t sideChannels; ///< device channels the sidechain takes
        std::uint32_t sideLayout;   ///< the sidechain bus's configured channels
    };
    // Device channel c carries 0.1 * (c + 1). The probe adds its sidechain to its main input.
    for (const Case& expected : {Case{4, 2, 2, 2}, Case{3, 2, 1, 1}, Case{2, 2, 0, 2}}) {
        Rig rig({}, expected.deviceChannels);
        Host& host = *rig.host;
        KEEL_REQUIRE(host.createInstance(&makeInstance<processor::testing::SidechainModel>).ok());
        devices::StreamConfig config;
        config.inputDevice = devices::NullAudioBackend::kInputId;
        KEEL_REQUIRE(host.openStream(config).ok());
        const std::vector<Host::InputFeed> feeds = host.inputFeeds();
        KEEL_REQUIRE_EQ(feeds.size(), std::size_t{2});
        std::printf("    %u-channel input: '%s' takes %u from channel %u; '%s' takes %u from channel %u (%u configured)\n",
                    expected.deviceChannels, feeds[0].bus, feeds[0].deviceChannels, feeds[0].firstDeviceChannel + 1, feeds[1].bus,
                    feeds[1].deviceChannels, feeds[1].firstDeviceChannel + 1, feeds[1].channels);
        KEEL_CHECK(feeds[0].main);
        KEEL_CHECK_EQ(feeds[0].firstDeviceChannel, 0u);
        KEEL_CHECK_EQ(feeds[0].deviceChannels, 2u);
        KEEL_CHECK_FALSE(feeds[1].main);
        KEEL_CHECK_EQ(feeds[1].deviceChannels, expected.sideChannels);
        if (expected.sideChannels > 0) {
            KEEL_CHECK_EQ(feeds[1].firstDeviceChannel, expected.sideFirst);
        }
        KEEL_CHECK_EQ(feeds[1].channels, expected.sideLayout);

        DeviceBlock block(rig.nrt, expected.deviceChannels, expected.deviceChannels, 256);
        for (std::uint32_t c = 0; c < expected.deviceChannels; ++c) {
            for (std::uint32_t f = 0; f < 256; ++f) {
                block.in.view().at(c, f) = 0.1f * static_cast<float>(c + 1);
            }
        }
        block.render(host, 256, 0);
        const auto* model = host.instance().modelAs<processor::testing::SidechainModel>();
        KEEL_REQUIRE(model != nullptr);
        const processor::testing::SidechainModel::Seen& seen = model->seen();
        const float key = expected.sideChannels > 0 ? 0.3f : 0.0f; // device channel 3
        KEEL_CHECK_EQ(seen.active, expected.sideChannels > 0);
        KEEL_CHECK_NEAR(seen.firstSample, key, 1e-6f);
        KEEL_CHECK_NEAR(block.out.view().at(0, 10), 0.1f + key, 1e-6f);
        if (expected.sideChannels == 0) {
            KEEL_CHECK_EQ(seen.constantMask, processor::allConstant(seen.channels));
        }

        host.setInputEnabled(false); // switched off, the sidechain hears silence with the main input
        block.render(host, 256, 256);
        KEEL_CHECK_EQ(model->seen().firstSample, 0.0f);
        KEEL_CHECK_EQ(block.out.view().at(0, 10), 0.0f);
    }
}

KEEL_TEST(standalone_turns_midi_into_events_with_estimated_offsets) {
    Rig rig;
    Host& host = *rig.host;
    KEEL_REQUIRE(host.createInstance(&makeInstance<ToneModel>).ok());
    KEEL_REQUIRE(host.openStream(devices::StreamConfig{}).ok());
    const ToneModel* tone = host.instance().modelAs<ToneModel>();
    KEEL_REQUIRE(tone != nullptr);
    const std::uint64_t period = 256ull * 1000000000ull / 48000ull; // 5.33 ms
    const std::uint64_t now = base::monotonicNanos();
    // Arrived during the previous period: the offset is the age from that period's start.
    host.midiReceived(midi(0x90, 60, 100, now - period));           // frame 0
    host.midiReceived(midi(0x90, 64, 100, now - period / 2));       // about frame 128
    host.midiReceived(midi(0xB0, 1, 20, now));                      // control change: raw MIDI, last frame
    host.midiReceived(midi(0x80, 60, 0, now - 3 * period));         // older than the block: frame 0
    host.midiReceived(midi(0xF8, 0, 0, now));                       // clock: raw, one byte
    KEEL_CHECK_EQ(host.stats().midiIn, std::uint64_t{5});
    DeviceBlock block(rig.nrt, 0, 2, 256);
    block.render(host, 256, 0, period);
    KEEL_CHECK_EQ(tone->eventCount, 5u);
    KEEL_CHECK_EQ(tone->rawCount, 2u);
    // Events arrive frame-ordered: the two frame-0 events first (note on 60, note off 60).
    KEEL_CHECK_EQ(tone->eventFrames[0], 0u);
    KEEL_CHECK_EQ(tone->eventFrames[1], 0u);
    KEEL_CHECK(tone->eventKinds[0] == events::EventKind::NoteOn);
    KEEL_CHECK(tone->eventKinds[1] == events::EventKind::NoteOff);
    KEEL_CHECK(tone->eventFrames[2] >= 100 && tone->eventFrames[2] <= 160);
    KEEL_CHECK(tone->eventKinds[2] == events::EventKind::NoteOn);
    KEEL_CHECK(tone->eventFrames[3] >= 200);
    KEEL_CHECK(tone->eventFrames[4] >= 200);
    // The note off made the model emit a raw control change, which waits for the MIDI output.
    const HostStats stats = host.stats();
    KEEL_CHECK_EQ(stats.eventsDropped, std::uint64_t{0});
    KEEL_CHECK_EQ(stats.midiOut, std::uint64_t{0});
    const IdleReport report = host.idle(); // no output port: the message is dropped and counted
    KEEL_CHECK_FALSE(report.streamFailed);
    KEEL_CHECK_EQ(host.stats().midiOutDropped, std::uint64_t{1});
    // A second block without MIDI carries nothing.
    block.render(host, 256, 256, period);
    KEEL_CHECK_EQ(tone->eventCount, 0u);
}

namespace {

/// One block carrying a bend of half its range up (14-bit 12288) and channel pressure 64 through a tone model of
/// type `Tone`: how many raw messages it saw, and its expressions as (kind, value). False when it could not run.
template <class Tone>
bool bendThroughStandalone(std::uint32_t& raw, std::vector<std::pair<events::ExpressionKind, double>>& expressions) {
    Rig rig;
    Host& host = *rig.host;
    if (!host.createInstance(&makeInstance<Tone>).ok() || !host.openStream(devices::StreamConfig{}).ok()) {
        return false;
    }
    const Tone* tone = host.instance().template modelAs<Tone>();
    if (tone == nullptr) {
        return false;
    }
    const std::uint64_t now = base::monotonicNanos();
    host.midiReceived(midi(0xE0, 0x00, 0x60, now));
    host.midiReceived(midi(0xD0, 64, 0, now));
    DeviceBlock block(rig.nrt, 0, 2, 256);
    block.render(host, 256, 0, 256ull * 1000000000ull / 48000ull);
    raw = tone->rawCount;
    expressions.clear();
    for (std::uint32_t i = 0; i < tone->eventCount && i < 16; ++i) {
        if (tone->eventKinds[i] == events::EventKind::NoteExpression) {
            expressions.emplace_back(tone->eventExpressions[i], tone->eventValues[i]);
        }
    }
    return true;
}

} // namespace

// ADR-0055. The standalone app reads a channel's bend at the range the product's note port declares, and a port
// that takes the bend and pressure raw gets the messages as they came. Until 2026-10-05 every bend was decoded at
// the app's two semitones and none passed raw, so a product that reads the raw message - High Wired Nerves - heard
// no bend in its standalone app.
KEEL_TEST(standalone_reads_a_channels_bend_at_the_ports_range_or_passes_it_raw) {
    std::uint32_t raw = 0;
    std::vector<std::pair<events::ExpressionKind, double>> seen;
    KEEL_REQUIRE(bendThroughStandalone<ToneModel>(raw, seen)); // as before: decoded at two semitones
    KEEL_CHECK_EQ(raw, 0u);
    KEEL_REQUIRE_EQ(seen.size(), std::size_t{2});
    KEEL_CHECK(seen[0].first == events::ExpressionKind::Tuning);
    KEEL_CHECK_NEAR(seen[0].second, 1.0, 1e-6);
    KEEL_CHECK(seen[1].first == events::ExpressionKind::Pressure);
    KEEL_CHECK_NEAR(seen[1].second, 64.0 / 127.0, 1e-6);

    KEEL_REQUIRE(bendThroughStandalone<WideBendToneModel>(raw, seen)); // the port's twelve semitones
    KEEL_REQUIRE_EQ(seen.size(), std::size_t{2});
    KEEL_CHECK_NEAR(seen[0].second, 6.0, 1e-6);

    KEEL_REQUIRE(bendThroughStandalone<RawVoiceToneModel>(raw, seen)); // as they came
    KEEL_CHECK_EQ(raw, 2u);
    KEEL_CHECK(seen.empty());
}

KEEL_TEST(standalone_transport_runs_freely) {
    HostOptions options;
    options.tempo = 90.0;
    Rig rig(options);
    Host& host = *rig.host;
    KEEL_REQUIRE(host.createInstance(&makeInstance<ToneModel>).ok());
    KEEL_REQUIRE(host.openStream(devices::StreamConfig{}).ok());
    const ToneModel* tone = host.instance().modelAs<ToneModel>();
    DeviceBlock block(rig.nrt, 0, 2, 256);
    block.render(host, 256, 0);
    KEEL_CHECK_NEAR(tone->lastPpq, 0.0, 1e-12);
    KEEL_CHECK_NEAR(tone->lastBpm, 90.0, 1e-12);
    KEEL_CHECK(tone->lastPlaying);
    block.render(host, 256, 256);
    KEEL_CHECK_NEAR(tone->lastPpq, 256.0 * 90.0 / (60.0 * 48000.0), 1e-12);
    KEEL_CHECK_EQ(tone->lastPosition, base::SamplePosition{256});
    host.setPlaying(false);
    host.setTempo(120.0);
    block.render(host, 256, 512);
    KEEL_CHECK_FALSE(tone->lastPlaying);
    KEEL_CHECK_NEAR(tone->lastBpm, 120.0, 1e-12);
    const double stoppedPpq = tone->lastPpq;
    block.render(host, 256, 768);
    KEEL_CHECK_NEAR(tone->lastPpq, stoppedPpq, 1e-12); // stopped: no advance
    KEEL_CHECK_NEAR(host.tempo(), 120.0, 1e-12);
    KEEL_CHECK_FALSE(host.playing());
}

KEEL_TEST(standalone_parameters_and_sessions) {
    Rig rig;
    Host& host = *rig.host;
    KEEL_REQUIRE(host.createInstance(&makeInstance<processor::testing::GainModel>).ok());
    KEEL_CHECK_FALSE(host.setParameterText("gain.nope", "1"));
    KEEL_CHECK_FALSE(host.setParameterText("gain.gain", "not a number"));
    KEEL_CHECK(host.setParameterText("gain.gain", "0.25"));
    const std::uint32_t gainIndex = host.instance().parameters().indexOf(processor::testing::GainModel::kGainId).value_or(99);
    KEEL_REQUIRE(gainIndex != 99u);
    KEEL_CHECK_NEAR(host.instance().values().get(gainIndex), 0.25f, 1e-6f);
    KEEL_CHECK(host.dirty());

    const char* path = "keel_standalone_test_session.json";
    KEEL_REQUIRE(host.saveSession(path).ok());
    KEEL_CHECK_FALSE(host.dirty());
    KEEL_CHECK(host.setParameterText("gain.gain", "1.5"));
    KEEL_CHECK_NEAR(host.instance().values().get(gainIndex), 1.5f, 1e-6f);
    KEEL_REQUIRE(host.loadSession(path).ok());
    KEEL_CHECK_NEAR(host.instance().values().get(gainIndex), 0.25f, 1e-6f);
    KEEL_CHECK_FALSE(host.dirty());
    KEEL_CHECK(host.instance().modelAs<processor::testing::GainModel>()->loadedContext() == processor::StateContext::Project);
    auto bytes = base::readFile(rig.nrt, path);
    KEEL_REQUIRE(bytes.ok());
    const std::string text(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size());
    KEEL_CHECK(text.find("gain.gain") != std::string::npos); // JSON, readable
    KEEL_CHECK(!host.loadSession("keel_no_such_session.json").ok());
    static_cast<void>(base::removeFile(rig.nrt, path));

    // Edits while no stream runs are consumed by the idle flush without a configured instance.
    KEEL_CHECK(host.setParameterText("gain.mute", "1"));
    static_cast<void>(host.idle());
    KEEL_CHECK(host.setParameterText("gain.mute", "0"));
}

// A model's own Control work (Model::serviceControl, Virtual Theremin's ask, its KEEL_AUDIT.md §5.5):
// every idle runs it, window or none, and what it set is the value the instance holds.
KEEL_TEST(standalone_idle_runs_a_models_control_work) {
    Rig rig;
    Host& host = *rig.host;
    KEEL_REQUIRE(host.createInstance(&makeInstance<processor::testing::ControlTickModel>).ok());
    auto* model = host.instance().modelAs<processor::testing::ControlTickModel>();
    KEEL_REQUIRE(model != nullptr);
    const std::uint32_t gainIndex = host.instance().parameters().indexOf(processor::testing::GainModel::kGainId).value_or(99);
    KEEL_REQUIRE(gainIndex != 99u);
    model->moveTo(0.25f);
    static_cast<void>(host.idle());
    KEEL_CHECK_EQ(model->ticks(), 1u);
    KEEL_CHECK_NEAR(host.instance().values().get(gainIndex), 0.25f, 1e-6f);
    model->moveTo(0.75f);
    static_cast<void>(host.idle());
    KEEL_CHECK_EQ(model->ticks(), 2u);
    KEEL_CHECK_NEAR(host.instance().values().get(gainIndex), 0.75f, 1e-6f);
}

KEEL_TEST(standalone_reopens_after_a_failure_or_restart_request) {
    const base::NonRealtime nrt;
    auto owned = std::make_unique<FlakyBackend>();
    FlakyBackend* backend = owned.get();
    auto manager = std::make_unique<devices::DeviceManager>();
    manager->addAudioBackend(std::move(owned));
    Host host(nrt, {}, std::move(manager));
    KEEL_REQUIRE(host.createInstance(&makeInstance<processor::testing::GainModel>).ok());
    devices::StreamConfig config;
    config.bufferFrames = 32;
    KEEL_REQUIRE(host.openStream(config).ok());
    KEEL_CHECK_EQ(backend->opens, 1);
    backend->last->pump();
    KEEL_CHECK_EQ(host.stats().blocks, std::uint64_t{1});

    IdleReport report = host.idle();
    KEEL_CHECK_FALSE(report.streamFailed);
    KEEL_CHECK_FALSE(report.streamReopened);
    KEEL_CHECK_FALSE(report.devicesChanged);

    backend->last->fail();
    backend->changed = true;
    report = host.idle();
    KEEL_CHECK(report.streamFailed);
    KEEL_CHECK(report.streamReopened);
    KEEL_CHECK(report.devicesChanged);
    KEEL_CHECK(report.reopenStatus.ok());
    KEEL_CHECK_EQ(backend->opens, 2);
    KEEL_CHECK(host.streamRunning());
    KEEL_CHECK(host.instance().isActive());
    KEEL_CHECK_EQ(host.streamConfig().bufferFrames, 32u);
    backend->last->pump();
    KEEL_CHECK_EQ(host.stats().blocks, std::uint64_t{2});

    // The product asks for a restart (HostLink): same outcome, reported as such.
    static_cast<processor::HostLink&>(host).requestRestart();
    report = host.idle();
    KEEL_CHECK(report.restartRequested);
    KEEL_CHECK(report.streamReopened);
    KEEL_CHECK_EQ(backend->opens, 3);

    // A reopen that fails leaves the host without a stream; the next idle flushes instead.
    backend->last->fail();
    backend->refuse = true;
    report = host.idle();
    KEEL_CHECK(report.streamFailed);
    KEEL_CHECK_FALSE(report.streamReopened);
    KEEL_CHECK(!report.reopenStatus.ok());
    KEEL_CHECK_FALSE(host.streamRunning());
    KEEL_CHECK_FALSE(host.instance().isActive());
    static_cast<void>(host.idle());
}

// A reopen after a device failure, with the same device and buffer, keeps what the model built
// (Instance::configureIfChanged, 2026-09-24). A latency the model reports from the audio thread reaches
// the Instance's service() at the next idle, which reopens the stream, and that configure is sized for it.
KEEL_TEST(standalone_a_reopen_keeps_the_model_and_a_reported_latency_reconfigures) {
    const base::NonRealtime nrt;
    auto owned = std::make_unique<FlakyBackend>();
    FlakyBackend* backend = owned.get();
    auto manager = std::make_unique<devices::DeviceManager>();
    manager->addAudioBackend(std::move(owned));
    Host host(nrt, {}, std::move(manager));
    KEEL_REQUIRE(host.createInstance(&makeInstance<processor::testing::GainModel>).ok());
    devices::StreamConfig config;
    config.bufferFrames = 32;
    KEEL_REQUIRE(host.openStream(config).ok());
    processor::testing::GainModel* model = host.instance().modelAs<processor::testing::GainModel>();
    KEEL_REQUIRE(model != nullptr);
    KEEL_CHECK_EQ(model->configures(), 1u);
    backend->last->pump();

    backend->last->fail();
    IdleReport report = host.idle();
    KEEL_CHECK(report.streamReopened);
    KEEL_CHECK_EQ(model->configures(), 1u);

    model->changeLatencyInProcess(2048);
    backend->last->pump(); // the audio thread reports it
    report = host.idle();
    KEEL_CHECK(report.restartRequested);
    KEEL_CHECK(report.streamReopened);
    KEEL_CHECK_EQ(model->configures(), 2u);
    KEEL_CHECK_EQ(host.instance().latency(), 2048u);
}

KEEL_TEST(standalone_resize_requests_are_polled) {
    Rig rig;
    Host& host = *rig.host;
    std::uint32_t w = 1;
    std::uint32_t h = 1;
    KEEL_CHECK_FALSE(host.takeResizeRequest(w, h));
    static_cast<processor::HostLink&>(host).requestResize(640, 480);
    KEEL_CHECK(host.takeResizeRequest(w, h));
    KEEL_CHECK_EQ(w, 640u);
    KEEL_CHECK_EQ(h, 480u);
    KEEL_CHECK_FALSE(host.takeResizeRequest(w, h));
}

KEEL_TEST(standalone_reports_an_unrouted_sidechain_as_inactive_silence) {
    // The standalone app cannot route a device input to a sidechain bus (ADR-0049 rule 5 leaves that
    // out of the first slice), so an optional input arrives deactivated - and, by rule 2, as silence
    // at its configured width rather than as an empty view a model would have to branch on.
    Rig rig;
    Host& host = *rig.host;
    KEEL_REQUIRE(host.createInstance(&makeInstance<processor::testing::SidechainModel>).ok());
    devices::StreamConfig config;
    config.inputDevice = devices::NullAudioBackend::kInputId;
    KEEL_REQUIRE(host.openStream(config).ok());
    DeviceBlock block(rig.nrt, 2, 2, 256);
    for (std::uint32_t c = 0; c < 2; ++c) {
        for (std::uint32_t f = 0; f < 256; ++f) {
            block.in.view().at(c, f) = 0.5f;
        }
    }
    block.render(host, 128, 0);
    const processor::testing::SidechainModel* model =
        host.instance().modelAs<processor::testing::SidechainModel>();
    KEEL_REQUIRE(model != nullptr);
    KEEL_CHECK_FALSE(model->seen().active);
    KEEL_CHECK_EQ(model->seen().channels, 2u);
    KEEL_CHECK(model->seen().constantMask == processor::allConstant(2));
    KEEL_CHECK_EQ(model->seen().absoluteSum, 0.0f);
    KEEL_CHECK_EQ(host.stats().processErrors, std::uint64_t{0});
    for (std::uint32_t c = 0; c < 2; ++c) {
        KEEL_CHECK_NEAR(block.out.view().at(c, 10), 0.5f, 1e-6f); // the main path, unchanged
    }
}
