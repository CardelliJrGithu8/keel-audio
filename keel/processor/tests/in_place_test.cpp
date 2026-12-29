// A host that processes in place: an output bus on the same samples as an input bus, as a CLAP host
// does through in_place_pair and a VST3 host may do with any plug-in. The framework bypass must play
// the input as it arrived, a model that never agreed to share (CapabilityInPlace) must never see the
// sharing, and what the bypass reports as constant must hold for what it wrote.
//
// Until 2026-10-05 none of the three held. The bypass read its dry signal from the input view after
// the model had run, which in place is the model's output: with no latency bypass changed nothing
// (COLLISION, 2026-10-04: 24 dB of ducking still applied), and with latency it replayed the effect one
// latency late (Beef Up Down Low, 2026-10-04: max error 1.33 against the delayed input).

#include <keel/audio/ops.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/testing/test.hpp>

#include <bit>
#include <cstdint>
#include <memory>
#include <vector>

using namespace keel;
using namespace keel::processor;
using keel::base::NonRealtime;
using keel::processor::testing::GainModel;
using keel::processor::testing::Host;

namespace {

constexpr double kRate = 48000.0; // the bypass ramp is 10 ms: 480 frames
constexpr Frames kMax = 256;

struct QuietLink final : HostLink {
    void requestParameterRescan(std::uint32_t) noexcept override {}
    void requestRestart() noexcept override {}
};

/// The input at absolute frame `frame` of channel `channel`: never constant, never zero.
float signalAt(std::uint32_t channel, std::uint64_t frame) noexcept {
    return 0.125f + static_cast<float>(frame % 97) * 0.003f + static_cast<float>(channel) * 0.25f;
}

void fillBlock(audio::View<float> in, std::uint64_t start) noexcept {
    for (std::uint32_t c = 0; c < in.numChannels(); ++c) {
        for (Frames f = 0; f < in.numFrames(); ++f) {
            in.at(c, f) = signalAt(c, start + f);
        }
    }
}

void fillConstant(audio::View<float> in, float value) noexcept {
    for (std::uint32_t c = 0; c < in.numChannels(); ++c) {
        for (Frames f = 0; f < in.numFrames(); ++f) {
            in.at(c, f) = value;
        }
    }
}

/// A model written as a model that never agreed to share buffers may be: it clears its output and
/// then reads its input, which in place reads back the zeros it has just written. It notes whether it
/// was ever handed an input on the same samples as its output.
template <bool kShares>
class ClearingModel : public ModelBase {
public:
    static constexpr params::Id kLevelId = params::Id::of("clearing.level");

    [[nodiscard]] static const params::Table& table() {
        static const params::Table kTable = [] {
            params::Table::Builder builder;
            builder.group("Clearing");
            builder.add(params::Spec{.id = kLevelId,
                                     .name = "Level",
                                     .shortName = "Level",
                                     .unit = "",
                                     .mapping = params::Mapping::linear(0.0f, 1.0f),
                                     .defaultPlain = 0.5f,
                                     .smoothing = {params::Smoothing::None, 0.0f},
                                     .flags = params::Automatable});
            return builder.build();
        }();
        return kTable;
    }

    [[nodiscard]] static const Spec& spec() {
        static constexpr audio::ChannelLayout kLayouts[] = {audio::ChannelLayout::stereo()};
        static constexpr BusSpec kBuses[] = {
            BusSpec{"in", BusDirection::Input, BusKind::Main, std::span<const audio::ChannelLayout>(kLayouts), false,
                    BusSpec::kNoPair},
            BusSpec{"out", BusDirection::Output, BusKind::Main, std::span<const audio::ChannelLayout>(kLayouts), false, 0},
        };
        static const Spec kSpec = [] {
            Spec spec;
            spec.id = kShares ? "org.keel.testing.clearing-shares" : "org.keel.testing.clearing";
            spec.name = "Keel Clearing";
            spec.vendor = "Keel";
            spec.version = Version{1, 0, 0};
            spec.categories = CategoryAudioEffect | CategoryUtility;
            spec.capabilities = kShares ? CapabilityInPlace : 0u;
            spec.buses = std::span<const BusSpec>(kBuses);
            spec.parameters = &table();
            spec.stateSchema = state::Schema{"clearing", 1};
            spec.controlInterval = 32;
            return spec;
        }();
        return kSpec;
    }

    [[nodiscard]] base::Status configure(const Configure&) { return base::Status::success(); }

    [[nodiscard]] ProcessStatus process(Block& block) noexcept {
        const audio::View<const float> in = block.inputs[0].audio;
        const audio::View<float> out = block.outputs[0].audio;
        shared_ = shared_ || in.aliases(out);
        audio::clear(out);
        for (std::uint32_t c = 0; c < out.numChannels(); ++c) {
            for (Frames f = 0; f < block.frames; ++f) {
                out.at(c, f) = in.at(c, f) * 0.5f;
            }
        }
        return ProcessStatus::Continue;
    }

    [[nodiscard]] bool sawShared() const noexcept { return shared_; }

private:
    bool shared_ = false;
};

static_assert(Model<ClearingModel<false>>);
static_assert(Model<ClearingModel<true>>);

} // namespace

KEEL_TEST(processor_bypass_in_place_plays_the_input_as_it_arrived) {
    const NonRealtime nrt;
    QuietLink link;
    for (const Frames latency : {Frames{0}, Frames{16}}) {
        Host separate(nrt, Instance::create<GainModel>(nrt, link, latency));
        Host shared(nrt, Instance::create<GainModel>(nrt, link, latency));
        shared.setInPlace(true);
        KEEL_REQUIRE(separate.configure(kRate, kMax).ok());
        KEEL_REQUIRE(shared.configure(kRate, kMax).ok());
        // The host really shares: one buffer for the main input and the main output.
        KEEL_REQUIRE_EQ(shared.sharedOutputs(), std::size_t{1});
        KEEL_REQUIRE(shared.output().data(0) == shared.input().data(0));
        const std::uint32_t gain = GainModel::table().indexOf(GainModel::kGainId).value();
        for (Host* host : {&separate, &shared}) {
            host->instance().values().set(gain, 2.0f);
        }

        constexpr int kBlocks = 8;
        std::vector<float> arrived[2]; // the input of every frame, as the host passed it
        std::uint32_t differences = 0;
        std::uint32_t dryChecked = 0;
        std::uint32_t dryWrong = 0;
        for (int b = 0; b < kBlocks; ++b) {
            if (b == 2) {
                for (Host* host : {&separate, &shared}) {
                    host->instance().values().set(host->instance().bypassParameter(), 1.0f);
                }
            }
            const std::uint64_t start = static_cast<std::uint64_t>(b) * kMax;
            fillBlock(separate.input(), start);
            fillBlock(shared.input(), start);
            for (std::uint32_t c = 0; c < 2; ++c) {
                for (Frames f = 0; f < kMax; ++f) {
                    arrived[c].push_back(signalAt(c, start + f));
                }
            }
            KEEL_REQUIRE(separate.process(kMax, static_cast<base::SamplePosition>(start)) == ProcessStatus::Continue);
            KEEL_REQUIRE(shared.process(kMax, static_cast<base::SamplePosition>(start)) == ProcessStatus::Continue);
            for (std::uint32_t c = 0; c < 2; ++c) {
                for (Frames f = 0; f < kMax; ++f) {
                    const float inPlace = shared.output().at(c, f);
                    differences += std::bit_cast<std::uint32_t>(inPlace) ==
                                           std::bit_cast<std::uint32_t>(separate.output().at(c, f))
                                       ? 0u
                                       : 1u;
                    // From block 5 the 480-frame ramp that began at block 2 is long over: every frame
                    // is the input as it arrived, `latency` frames late, bit for bit.
                    const std::uint64_t frame = start + f;
                    if (b >= 5 && frame >= latency) {
                        ++dryChecked;
                        dryWrong += inPlace == arrived[c][frame - latency] ? 0u : 1u;
                    }
                }
            }
        }
        KEEL_CHECK_EQ(differences, 0u);
        KEEL_CHECK_EQ(dryChecked, 2u * 3u * kMax);
        KEEL_CHECK_EQ(dryWrong, 0u);
        KEEL_CHECK(shared.instance().bypassed());
    }
}

KEEL_TEST(processor_a_model_that_never_agreed_to_share_reads_the_input_the_host_passed) {
    const NonRealtime nrt;
    QuietLink link;
    Host host(nrt, Instance::create<ClearingModel<false>>(nrt, link));
    host.setInPlace(true);
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    KEEL_REQUIRE_EQ(host.sharedOutputs(), std::size_t{1});
    std::vector<float> passed;
    for (int b = 0; b < 3; ++b) {
        fillBlock(host.input(), static_cast<std::uint64_t>(b) * kMax);
        passed.assign(host.input().data(1), host.input().data(1) + kMax);
        KEEL_REQUIRE(host.process(kMax, static_cast<base::SamplePosition>(b) * kMax) == ProcessStatus::Continue);
        std::uint32_t wrong = 0;
        for (Frames f = 0; f < kMax; ++f) {
            wrong += host.output().at(1, f) == passed[f] * 0.5f ? 0u : 1u;
        }
        KEEL_CHECK_EQ(wrong, 0u);
    }
    KEEL_CHECK_FALSE(host.instance().modelAs<ClearingModel<false>>()->sawShared());

    // The same model declaring CapabilityInPlace is handed the shared samples untouched - copying them
    // would cost every product that did the work to accept them - so its clear-then-read is its own
    // bug, and silence is what it makes of it.
    Host agreed(nrt, Instance::create<ClearingModel<true>>(nrt, link));
    agreed.setInPlace(true);
    KEEL_REQUIRE(agreed.configure(kRate, kMax).ok());
    fillBlock(agreed.input(), 0);
    KEEL_REQUIRE(agreed.process(kMax, 0) == ProcessStatus::Continue);
    KEEL_CHECK(agreed.instance().modelAs<ClearingModel<true>>()->sawShared());
    KEEL_CHECK_EQ(agreed.output().at(0, 100), 0.0f);
}

KEEL_TEST(processor_bypass_reports_a_constant_channel_only_for_what_it_wrote) {
    const NonRealtime nrt;
    QuietLink link;
    const std::uint32_t gain = GainModel::table().indexOf(GainModel::kGainId).value();

    // A ramp that ends inside a block: the block began as a blend of the model's output (0.5) and the
    // dry input (0.25), so it is not one value, whatever the input's own hint says. Until 2026-10-05
    // the input's hint was copied whenever the ramp ENDED dry.
    {
        Host host(nrt, Instance::create<GainModel>(nrt, link));
        KEEL_REQUIRE(host.configure(kRate, kMax).ok());
        host.instance().values().set(gain, 2.0f);
        host.instance().values().set(host.instance().bypassParameter(), 1.0f);
        fillConstant(host.input(), 0.25f);
        host.setInputConstantMask(0, allConstant(2));
        KEEL_REQUIRE(host.process(kMax, 0) == ProcessStatus::Continue);  // frames 0..255 of the ramp
        KEEL_CHECK_EQ(host.lastOutputMask(), ConstantMask{0});
        KEEL_REQUIRE(host.process(kMax, kMax) == ProcessStatus::Continue); // the ramp ends at frame 479
        KEEL_CHECK(host.output().at(0, 0) != host.output().at(0, kMax - 1));
        KEEL_CHECK_EQ(host.lastOutputMask(), ConstantMask{0});
        KEEL_REQUIRE(host.process(kMax, 2 * kMax) == ProcessStatus::Continue); // dry throughout
        KEEL_CHECK_EQ(host.lastOutputMask(), allConstant(2));
        KEEL_CHECK_EQ(host.output().at(0, 0), 0.25f);
        KEEL_CHECK_EQ(host.output().at(1, kMax - 1), 0.25f);
    }

    // With latency the dry is the input of `latency` frames ago, so the current input's hint says
    // nothing about it: a silent block, flagged constant, still plays the end of the last one.
    {
        constexpr Frames kLatency = 16;
        Host host(nrt, Instance::create<GainModel>(nrt, link, kLatency));
        KEEL_REQUIRE(host.configure(kRate, kMax).ok());
        host.instance().values().set(gain, 2.0f);
        host.instance().values().set(host.instance().bypassParameter(), 1.0f);
        for (int b = 0; b < 4; ++b) {
            fillBlock(host.input(), static_cast<std::uint64_t>(b) * kMax);
            KEEL_REQUIRE(host.process(kMax, static_cast<base::SamplePosition>(b) * kMax) == ProcessStatus::Continue);
        }
        fillConstant(host.input(), 0.0f);
        host.setInputConstantMask(0, allConstant(2));
        KEEL_REQUIRE(host.process(kMax, 4 * kMax) == ProcessStatus::Continue);
        KEEL_CHECK_EQ(host.output().at(0, 0), signalAt(0, 4 * kMax - kLatency));
        KEEL_CHECK_EQ(host.output().at(0, kLatency), 0.0f);
        KEEL_CHECK_EQ(host.lastOutputMask(), ConstantMask{0});
    }

    // With no latency and the dry path alone on every frame, the input's hint is the output's: a
    // constant input channel stays reported as one.
    {
        Host host(nrt, Instance::create<GainModel>(nrt, link));
        KEEL_REQUIRE(host.configure(kRate, kMax).ok());
        host.instance().values().set(host.instance().bypassParameter(), 1.0f);
        for (int b = 0; b < 3; ++b) {
            fillBlock(host.input(), static_cast<std::uint64_t>(b) * kMax);
            KEEL_REQUIRE(host.process(kMax, static_cast<base::SamplePosition>(b) * kMax) == ProcessStatus::Continue);
        }
        fillBlock(host.input(), 3 * kMax);
        for (Frames f = 0; f < kMax; ++f) {
            host.input().at(1, f) = 0.0f;
        }
        host.setInputConstantMask(0, markConstant(0, 1));
        KEEL_REQUIRE(host.process(kMax, 3 * kMax) == ProcessStatus::Continue);
        KEEL_CHECK_EQ(host.lastOutputMask(), markConstant(0, 1));
    }
}
