// Instance::process overhead: the framework's per-block cost around a trivial model (ROADMAP M2). The
// small-block and table-cap rows carry the snapshot publication Instance does after every block and
// flush since 2026-10-03 (ADR-0007): a 32-frame block is the budget it weighs most against, and a table
// at the 1 024-parameter cap the most it copies.

#include <keel/audio/buffer.hpp>
#include <keel/audio/ops.hpp>
#include <keel/bench/bench.hpp>
#include <keel/events/stream.hpp>
#include <keel/params/spec.hpp>
#include <keel/params/table.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/model.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/rt/scope.hpp>

#include <memory>
#include <string>
#include <vector>

using namespace keel;
using keel::base::NonRealtime;
using keel::processor::testing::GainModel;

namespace {

constexpr uint32_t kFrames = 512;
constexpr uint32_t kSmallFrames = 32;
constexpr double kSampleRate = 48000.0;

/// As many parameters as a table holds once the instance adds its bypass, and a model that does
/// nothing with them: the rows built on it are the framework's overhead at the cap.
class CapModel : public processor::ModelBase {
public:
    static constexpr uint32_t kCount = params::kMaxParams - 1;

    [[nodiscard]] static const params::Table& table() {
        static const std::vector<std::string> kIds = [] {
            std::vector<std::string> ids;
            for (uint32_t i = 0; i < kCount; ++i) {
                ids.push_back("cap." + std::to_string(i));
            }
            return ids;
        }();
        static const params::Table kTable = [] {
            params::Table::Builder builder;
            builder.group("Cap");
            for (uint32_t i = 0; i < kCount; ++i) {
                builder.add(params::Spec{.id = params::Id::fromText(kIds[i].c_str()),
                                         .name = kIds[i].c_str(),
                                         .shortName = "",
                                         .unit = "",
                                         .mapping = params::Mapping::linear(0.0f, 1.0f),
                                         .defaultPlain = 0.5f,
                                         .smoothing = {params::Smoothing::None, 0.0f},
                                         .flags = params::Automatable});
            }
            return builder.build();
        }();
        return kTable;
    }
    [[nodiscard]] static const processor::Spec& spec() {
        static const processor::Spec kSpec = [] {
            processor::Spec spec = GainModel::spec();
            spec.id = "org.keel.bench.cap";
            spec.name = "Keel Cap";
            spec.parameters = &table();
            spec.stateSchema = state::Schema{"cap", 1};
            return spec;
        }();
        return kSpec;
    }
    [[nodiscard]] base::Status configure(const processor::Configure& configure) {
        static_cast<void>(configure);
        return base::Status::success();
    }
    [[nodiscard]] processor::ProcessStatus process(processor::Block& block) noexcept {
        static_cast<void>(block);
        return processor::ProcessStatus::Continue;
    }
};

static_assert(processor::Model<CapModel>);

template <class M>
struct Fixture {
    NonRealtime nrt;
    rt::RealtimeThreadContext context;
    std::unique_ptr<processor::Instance> instance;
    audio::Buffer<float> input;
    audio::Buffer<float> output;
    events::Stream eventsIn;
    events::Stream eventsOut;
    std::vector<processor::InputBus> inputs;
    std::vector<processor::OutputBus> outputs;
    processor::BusConfig buses[2];
    uint32_t frames = kFrames;
    int64_t position = 0;

    explicit Fixture(uint32_t blockFrames = kFrames)
        : context(nrt, rt::RealtimeThreadContext::Config{}),
          instance(processor::Instance::create<M>(nrt, processor::nullHostLink())), input(nrt, 2, blockFrames),
          output(nrt, 2, blockFrames), eventsIn(nrt, 64), eventsOut(nrt, 64), frames(blockFrames) {
        buses[0] = processor::BusConfig{audio::ChannelLayout::stereo(), true};
        buses[1] = processor::BusConfig{audio::ChannelLayout::stereo(), true};
        processor::Configure configure;
        configure.sampleRate = kSampleRate;
        configure.maxFrames = blockFrames;
        configure.buses = std::span<const processor::BusConfig>(buses);
        configure.nrt = &nrt;
        static_cast<void>(instance->configure(configure));
        static_cast<void>(instance->activate());
        audio::fill(input.view(), 0.25f);
        inputs.push_back(processor::InputBus{input.constView(), 0, audio::ChannelLayout::stereo(), true});
        outputs.push_back(processor::OutputBus{output.view(), 0, audio::ChannelLayout::stereo(), true});
    }

    processor::ProcessStatus runBlock() noexcept {
        rt::RealtimeScope scope(context);
        processor::Block block;
        block.inputs = std::span<const processor::InputBus>(inputs);
        block.outputs = std::span<processor::OutputBus>(outputs);
        block.eventsIn = &eventsIn;
        block.eventsOut = &eventsOut;
        block.frames = frames;
        block.position = position;
        block.flags = processor::FlagSteadyTime;
        block.rt = &scope.token();
        position += frames;
        eventsOut.clear();
        return instance->process(block);
    }

    void flush() noexcept {
        rt::RealtimeScope scope(context);
        eventsOut.clear();
        instance->flush(eventsIn, eventsOut);
    }
};

} // namespace

KEEL_BENCH(processor_instance_process_gain_2x512) {
    Fixture<GainModel> f;
    f.runBlock();
    state.setFrames(kFrames).setSampleRate(kSampleRate);
    state.measure([&]() noexcept { bench::doNotOptimize(f.runBlock()); });
}

KEEL_BENCH(processor_instance_process_gain_2x512_bypassed) {
    Fixture<GainModel> f;
    f.instance->values().set(f.instance->bypassParameter(), 1.0f);
    for (int i = 0; i < 4; ++i) {
        f.runBlock(); // settle the crossfade
    }
    state.setFrames(kFrames).setSampleRate(kSampleRate);
    state.measure([&]() noexcept { bench::doNotOptimize(f.runBlock()); });
}

KEEL_BENCH(processor_instance_process_gain_2x32) {
    Fixture<GainModel> f(kSmallFrames);
    f.runBlock();
    state.setFrames(kSmallFrames).setSampleRate(kSampleRate);
    state.measure([&]() noexcept { bench::doNotOptimize(f.runBlock()); });
}

KEEL_BENCH(processor_instance_process_cap_2x32) {
    Fixture<CapModel> f(kSmallFrames);
    f.runBlock();
    state.setFrames(kSmallFrames).setSampleRate(kSampleRate).setItems(params::kMaxParams);
    state.measure([&]() noexcept { bench::doNotOptimize(f.runBlock()); });
}

KEEL_BENCH(processor_instance_process_cap_2x512) {
    Fixture<CapModel> f;
    f.runBlock();
    state.setFrames(kFrames).setSampleRate(kSampleRate).setItems(params::kMaxParams);
    state.measure([&]() noexcept { bench::doNotOptimize(f.runBlock()); });
}

KEEL_BENCH(processor_instance_flush_gain) {
    Fixture<GainModel> f;
    f.runBlock();
    state.setItems(1);
    state.measure([&]() noexcept { f.flush(); });
}

KEEL_BENCH(processor_instance_flush_cap) {
    Fixture<CapModel> f;
    f.runBlock();
    state.setItems(params::kMaxParams);
    state.measure([&]() noexcept { f.flush(); });
}
