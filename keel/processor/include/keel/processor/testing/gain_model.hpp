#pragma once

#include <keel/audio/buffer.hpp>
#include <keel/events/event.hpp>
#include <keel/params/spec.hpp>
#include <keel/params/table.hpp>
#include <keel/processor/model.hpp>
#include <keel/processor/model_link.hpp>
#include <keel/rt/denormals.hpp>
#include <keel/state/tree.hpp>

#include <atomic>
#include <cstdint>
#include <vector>

// A reference Model for tests, benchmarks and adapter smoke tests: stereo in and out, a linear
// gain parameter rendered from its lane per sample, an optional reporting latency (the signal is
// delayed by it, so latency-compensated bypass can be checked), a mute switch, note counting with
// NoteEnd emission, and a little state. Everything it does is block-partition independent.

namespace keel::processor::testing {

class GainModel : public ModelBase {
public:
    static constexpr params::Id kGainId = params::Id::of("gain.gain");
    static constexpr params::Id kMuteId = params::Id::of("gain.mute");

    /// The parameter table (built once, at first use, on the calling thread).
    [[nodiscard]] static const params::Table& table() {
        static const params::Table kTable = [] {
            params::Table::Builder builder;
            builder.group("Gain");
            builder.add(params::Spec{.id = kGainId,
                                     .name = "Gain",
                                     .shortName = "Gain",
                                     .unit = "",
                                     .mapping = params::Mapping::linear(0.0f, 2.0f),
                                     .defaultPlain = 1.0f,
                                     .smoothing = {params::Smoothing::None, 0.0f},
                                     .flags = params::Automatable | params::Modulatable | params::HostModulatable});
            builder.add(params::Spec{.id = kMuteId,
                                     .name = "Mute",
                                     .shortName = "Mute",
                                     .unit = "",
                                     .mapping = params::Mapping::boolean(),
                                     .defaultPlain = 0.0f,
                                     .smoothing = {params::Smoothing::None, 0.0f},
                                     .flags = params::Automatable});
            return builder.build();
        }();
        return kTable;
    }

    [[nodiscard]] static const Spec& spec() {
        static constexpr audio::ChannelLayout kLayouts[] = {audio::ChannelLayout::stereo(), audio::ChannelLayout::mono()};
        static constexpr BusSpec kBuses[] = {
            BusSpec{"in", BusDirection::Input, BusKind::Main, std::span<const audio::ChannelLayout>(kLayouts), false,
                    BusSpec::kNoPair},
            BusSpec{"out", BusDirection::Output, BusKind::Main, std::span<const audio::ChannelLayout>(kLayouts), false, 0},
        };
        static constexpr NotePortSpec kNotePorts[] = {
            NotePortSpec{"notes", BusDirection::Input, DialectEvents | DialectMidi1, DialectEvents},
            NotePortSpec{"notes out", BusDirection::Output, DialectEvents, DialectEvents},
        };
        static const Spec kSpec = [] {
            Spec spec;
            spec.id = "org.keel.testing.gain";
            spec.name = "Keel Gain";
            spec.vendor = "Keel";
            spec.version = Version{1, 0, 0};
            spec.categories = CategoryAudioEffect | CategoryUtility;
            spec.capabilities = CapabilityLatency | CapabilityInPlace | CapabilityNoteEnd;
            spec.buses = std::span<const BusSpec>(kBuses);
            spec.notePorts = std::span<const NotePortSpec>(kNotePorts);
            spec.parameters = &table();
            spec.stateSchema = state::Schema{"gain", 1};
            spec.controlInterval = 32;
            return spec;
        }();
        return kSpec;
    }

    explicit GainModel(Frames latency = 0) noexcept : latency_(latency), reportedLatency_(latency) {}

    [[nodiscard]] base::Status configure(const Configure& configure) {
        ++configures_;
        link_ = configure.link;
        // A latency reported since the last configure is the one the delay is built for now.
        latency_ = reportedLatency_.load(std::memory_order_acquire);
        gainIndex_ = table().indexOf(kGainId).value_or(0);
        muteIndex_ = table().indexOf(kMuteId).value_or(1);
        const std::uint32_t channels = configure.buses.empty() ? 2u : configure.buses[0].layout.channelCount();
        rings_.clear();
        if (latency_ > 0) {
            rings_.emplace_back(*configure.nrt, channels, latency_ + configure.maxFrames);
        }
        gain_.assign(configure.maxFrames, 1.0f);
        write_ = 0;
        configured_ = true;
        return base::Status::success();
    }

    void activate() noexcept { ++activations_; }
    void deactivate() noexcept { ++deactivations_; }

    void reset() noexcept {
        ++resets_;
        write_ = 0;
        for (audio::Buffer<float>& ring : rings_) {
            ring.clear();
        }
    }

    [[nodiscard]] ProcessStatus process(Block& block) noexcept {
        ++blocks_;
        lastFlags_ = block.flags;
        // A latency change asked for with changeLatencyInProcess() is reported from here, the audio
        // thread, as a product whose latency follows an automated parameter reports it.
        if (const Frames asked = latencyAsked_.exchange(kNoLatencyAsked, std::memory_order_acq_rel); asked != kNoLatencyAsked) {
            reportedLatency_.store(asked, std::memory_order_release);
            if (link_ != nullptr) {
                link_->latencyChanged(asked);
            }
        }
        flushingBlocks_ += rt::DenormalGuard::isFlushEnabled() ? 1u : 0u;
        if (block.inputs.empty() || block.outputs.empty()) {
            return ProcessStatus::Error;
        }
        const audio::View<const float> in = block.inputs[0].audio;
        audio::View<float> out = block.outputs[0].audio;
        const Frames frames = block.frames;
        const params::Lane gain = block.lane(gainIndex_);
        gain.render(std::span<float>(gain_.data(), frames));
        // The mute follows its lane per frame, as everything this model does must for its output not to
        // depend on the block plan: read once per block, a mute that moved inside a block silenced all of
        // it or none of it, by where the host's block ended (moving-controls check, 2026-10-05). A lane
        // that holds still keeps the one test per block.
        const params::Lane mute = block.lane(muteIndex_);
        const bool muteMoves = !mute.isConstant();
        const bool mutedThroughout = !muteMoves && mute.constantValue() >= 0.5f;
        const bool muted = mute.last() >= 0.5f; // what the block answers with
        const std::uint32_t channels = in.numChannels() < out.numChannels() ? in.numChannels() : out.numChannels();

        if (rings_.empty()) {
            for (std::uint32_t c = 0; c < channels; ++c) {
                const float* src = in.data(c);
                float* dst = out.data(c);
                for (Frames f = 0; f < frames; ++f) {
                    const bool silent = muteMoves ? mute.at(f) >= 0.5f : mutedThroughout;
                    dst[f] = silent ? 0.0f : src[f] * gain_[f];
                }
            }
        } else {
            audio::View<float> ring = rings_[0].view();
            const std::uint32_t size = ring.numFrames();
            for (std::uint32_t c = 0; c < channels; ++c) {
                const float* src = in.data(c);
                float* dst = out.data(c);
                float* history = ring.data(c);
                std::uint32_t w = write_;
                for (Frames f = 0; f < frames; ++f) {
                    history[w] = src[f];
                    const std::uint32_t delayedIndex = (w + size - latency_) % size;
                    const bool silent = muteMoves ? mute.at(f) >= 0.5f : mutedThroughout;
                    dst[f] = silent ? 0.0f : history[delayedIndex] * gain_[f];
                    w = (w + 1 == size) ? 0 : w + 1;
                }
            }
            write_ = (write_ + frames) % size;
        }
        for (std::uint32_t c = channels; c < out.numChannels(); ++c) {
            float* dst = out.data(c);
            for (Frames f = 0; f < frames; ++f) {
                dst[f] = 0.0f;
            }
            block.outputs[0].constantMask = markConstant(block.outputs[0].constantMask, c);
        }

        if (block.eventsIn != nullptr) {
            for (const events::Event& event : *block.eventsIn) {
                if (event.kind == events::EventKind::NoteOn) {
                    ++notesSeen_;
                } else if (event.kind == events::EventKind::NoteOff && block.eventsOut != nullptr) {
                    static_cast<void>(block.eventsOut->push(events::Event::makeNoteEnd(event.frame, event.noteOff.note)));
                }
            }
        }
        return muted ? ProcessStatus::Sleep : ProcessStatus::Continue;
    }

    void flush(const events::Stream& in, events::Stream& out) noexcept {
        static_cast<void>(out);
        ++flushes_;
        flushingFlushes_ += rt::DenormalGuard::isFlushEnabled() ? 1u : 0u;
        flushedEvents_ += in.size();
    }

    void save(state::Tree& tree, StateContext context) const {
        tree.set("blocks", static_cast<std::int64_t>(blocks_));
        tree.set("savedContext", static_cast<std::int64_t>(context));
    }

    [[nodiscard]] base::Status load(const state::Tree& tree, StateContext context) {
        loadedBlocks_ = static_cast<std::uint64_t>(tree.get<std::int64_t>("blocks", 0));
        loadedContext_ = context;
        ++loads_;
        return base::Status::success();
    }

    /// The latency last reported; the delay keeps the configured one until the next configure.
    [[nodiscard]] Frames latency() const noexcept { return reportedLatency_.load(std::memory_order_acquire); }
    [[nodiscard]] Frames tail() const noexcept { return 0; }

    /// Any thread: the next process() call changes the latency to `frames` and reports it through
    /// Configure::link, the way a product's latency follows an automated switch.
    void changeLatencyInProcess(Frames frames) noexcept { latencyAsked_.store(frames, std::memory_order_release); }

    // ---- observability -----------------------------------------------------------------------------
    [[nodiscard]] std::uint64_t blocks() const noexcept { return blocks_; }
    /// The flags the last block came with (Block::flags): what an adapter claimed about it.
    [[nodiscard]] std::uint32_t lastFlags() const noexcept { return lastFlags_; }
    [[nodiscard]] std::uint32_t notesSeen() const noexcept { return notesSeen_; }
    [[nodiscard]] std::uint32_t resets() const noexcept { return resets_; }
    [[nodiscard]] std::uint32_t activations() const noexcept { return activations_; }
    [[nodiscard]] std::uint32_t deactivations() const noexcept { return deactivations_; }
    [[nodiscard]] std::uint32_t flushes() const noexcept { return flushes_; }
    [[nodiscard]] std::uint32_t flushedEvents() const noexcept { return flushedEvents_; }
    /// How many process() and flush() calls found flush-to-zero on (RS-11): an adapter test clears
    /// the mode on its own thread (rt::DenormalsPreserved) and then expects these to equal
    /// blocks() and flushes(), which they can only do if the adapter turned it on.
    [[nodiscard]] std::uint64_t flushingBlocks() const noexcept { return flushingBlocks_; }
    [[nodiscard]] std::uint32_t flushingFlushes() const noexcept { return flushingFlushes_; }
    [[nodiscard]] std::uint64_t loadedBlocks() const noexcept { return loadedBlocks_; }
    [[nodiscard]] std::uint32_t loads() const noexcept { return loads_; }
    [[nodiscard]] StateContext loadedContext() const noexcept { return loadedContext_; }
    [[nodiscard]] bool configured() const noexcept { return configured_; }
    /// How many times configure() ran: an adapter that re-configures on every activation shows here.
    [[nodiscard]] std::uint32_t configures() const noexcept { return configures_; }

private:
    static constexpr Frames kNoLatencyAsked = ~Frames{0};

    Frames latency_ = 0;                        ///< what the delay was configured for
    std::atomic<Frames> reportedLatency_{0};    ///< what latency() answers
    std::atomic<Frames> latencyAsked_{kNoLatencyAsked};
    ModelLink* link_ = nullptr;
    std::uint32_t configures_ = 0;
    std::uint32_t gainIndex_ = 0;
    std::uint32_t muteIndex_ = 1;
    std::vector<audio::Buffer<float>> rings_;
    std::vector<float> gain_;
    std::uint32_t write_ = 0;
    bool configured_ = false;
    std::uint64_t blocks_ = 0;
    std::uint32_t lastFlags_ = 0;
    std::uint32_t notesSeen_ = 0;
    std::uint32_t resets_ = 0;
    std::uint32_t activations_ = 0;
    std::uint32_t deactivations_ = 0;
    std::uint32_t flushes_ = 0;
    std::uint32_t flushedEvents_ = 0;
    std::uint64_t flushingBlocks_ = 0;
    std::uint32_t flushingFlushes_ = 0;
    std::uint64_t loadedBlocks_ = 0;
    std::uint32_t loads_ = 0;
    StateContext loadedContext_ = StateContext::Project;
};

static_assert(Model<GainModel>);

} // namespace keel::processor::testing
