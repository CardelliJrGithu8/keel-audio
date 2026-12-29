// Feeds: latest-wins channels from the audio thread to Control, reachable from a model through
// Block::feeds and from the editor through Instance::feeds(), realtime-safe to publish.

#include <keel/processor/feeds.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <cmath>

using namespace keel;
using namespace keel::processor;
using keel::processor::testing::Host;

namespace {

constexpr double kRate = 48000.0;
constexpr Frames kMax = 64;

/// Stereo pass-through that publishes its output peak into the block's meter feed.
class MeteringModel : public ModelBase {
public:
    [[nodiscard]] static const params::Table& table() {
        static const params::Table kTable = params::Table::Builder().build();
        return kTable;
    }
    [[nodiscard]] static const Spec& spec() {
        static constexpr audio::ChannelLayout kLayouts[] = {audio::ChannelLayout::stereo()};
        static constexpr BusSpec kBuses[] = {
            BusSpec{"in", BusDirection::Input, BusKind::Main, std::span<const audio::ChannelLayout>(kLayouts), false, BusSpec::kNoPair},
            BusSpec{"out", BusDirection::Output, BusKind::Main, std::span<const audio::ChannelLayout>(kLayouts), false, 0},
        };
        static const Spec kSpec = [] {
            Spec spec;
            spec.id = "org.keel.test.metering";
            spec.name = "Metering";
            spec.buses = std::span<const BusSpec>(kBuses);
            spec.parameters = &table();
            spec.stateSchema = state::Schema{"metering", 1};
            return spec;
        }();
        return kSpec;
    }
    [[nodiscard]] base::Status configure(const Configure&) { return base::Status::success(); }
    [[nodiscard]] ProcessStatus process(Block& block) noexcept {
        const audio::View<const float> in = block.inputs[0].audio;
        audio::View<float> out = block.outputs[0].audio;
        MeterSample sample;
        sample.channels = out.numChannels();
        sample.position = block.position;
        for (std::uint32_t c = 0; c < out.numChannels(); ++c) {
            float peak = 0.0f;
            double energy = 0.0;
            for (Frames f = 0; f < block.frames; ++f) {
                const float v = in.data(c)[f];
                out.data(c)[f] = v;
                peak = std::fmax(peak, std::fabs(v));
                energy += static_cast<double>(v) * static_cast<double>(v);
            }
            sample.peak[c] = peak;
            sample.rms[c] = block.frames > 0 ? static_cast<float>(std::sqrt(energy / block.frames)) : 0.0f;
        }
        if (block.feeds != nullptr) {
            block.feeds->meters.publish(sample);
            // What no typed feed describes: here, how many frames this call saw and how many in all.
            ProductSample state;
            state.gauge[0] = static_cast<float>(block.frames);
            state.counter[0] = ++blocksSeen_;
            state.value = static_cast<double>(block.position);
            state.position = block.position;
            block.feeds->product.publish(state);
        }
        return ProcessStatus::Continue;
    }

private:
    std::uint64_t blocksSeen_ = 0;
};

static_assert(Model<MeteringModel>);

} // namespace

KEEL_TEST(processor_feeds_carry_latest_values_and_are_realtime_safe) {
    Feeds feeds;
    MeterSample out;
    KEEL_CHECK_FALSE(feeds.meters.read(out)); // nothing published yet
    MeterSample sample;
    sample.channels = 2;
    sample.peak[0] = 0.5f;
    sample.peak[1] = 0.25f;
    sample.position = 512;
    VoiceInfo voiceSample;
    voiceSample.active = 3;
    voiceSample.capacity = 16;
    voiceSample.stolen = 1;
    DeadlineSample deadlineSample;
    deadlineSample.lastNs = 1200.0;
    ProductSample productSample;
    productSample.gauge[1] = 0.75f;
    productSample.counter[2] = 42;
    productSample.value = 1.5;
    KEEL_CHECK_REALTIME_SAFE("feed publish", [&]() noexcept {
        feeds.meters.publish(sample);
        feeds.voices.publish(voiceSample);
        feeds.deadlines.publish(deadlineSample);
        feeds.product.publish(productSample);
    });
    ProductSample product;
    KEEL_CHECK(feeds.product.read(product));
    KEEL_CHECK_EQ(product.gauge[1], 0.75f);
    KEEL_CHECK_EQ(product.counter[2], std::uint64_t{42});
    KEEL_CHECK_EQ(product.value, 1.5);
    KEEL_CHECK_FALSE(feeds.product.read(product)); // consumed
    KEEL_CHECK(feeds.meters.read(out));
    KEEL_CHECK_EQ(out.channels, 2u);
    KEEL_CHECK_EQ(out.peak[0], 0.5f);
    KEEL_CHECK_EQ(out.position, 512);
    KEEL_CHECK_FALSE(feeds.meters.read(out)); // consumed: nothing newer
    VoiceInfo voices;
    KEEL_CHECK(feeds.voices.read(voices));
    KEEL_CHECK_EQ(voices.active, 3u);
    KEEL_CHECK_EQ(feeds.deadlines.latest().lastNs, 1200.0);
    // Latest wins: two publishes, one read.
    sample.peak[0] = 0.7f;
    feeds.meters.publish(sample);
    sample.peak[0] = 0.9f;
    feeds.meters.publish(sample);
    KEEL_CHECK(feeds.meters.read(out));
    KEEL_CHECK_EQ(out.peak[0], 0.9f);
}

KEEL_TEST(processor_feeds_reach_the_model_through_the_block_and_the_editor_through_the_instance) {
    base::NonRealtime nrt;
    HostLink link;
    Host host(nrt, Instance::create<MeteringModel>(nrt, link));
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    audio::View<float> in = host.input();
    for (Frames f = 0; f < kMax; ++f) {
        in.data(0)[f] = 0.5f;
        in.data(1)[f] = f == 10 ? -0.8f : 0.0f;
    }
    KEEL_CHECK(host.process(kMax, 4096) == ProcessStatus::Continue);
    MeterSample sample;
    KEEL_CHECK(host.instance().feeds().meters.read(sample));
    KEEL_CHECK_EQ(sample.channels, 2u);
    KEEL_CHECK_EQ(sample.peak[0], 0.5f);
    KEEL_CHECK_EQ(sample.peak[1], 0.8f);
    KEEL_CHECK_NEAR(sample.rms[0], 0.5f, 1e-6f);
    KEEL_CHECK_EQ(sample.position, 4096);
    ProductSample state;
    KEEL_CHECK(host.instance().feeds().product.read(state));
    KEEL_CHECK_EQ(state.gauge[0], static_cast<float>(kMax));
    KEEL_CHECK_EQ(state.counter[0], std::uint64_t{1});
    KEEL_CHECK_EQ(state.value, 4096.0);
    KEEL_CHECK_EQ(state.position, 4096);
}
