// Parameter pipeline benchmarks: the per-block cost of rendering lanes for a 256-parameter table
// at 512 frames, 48 kHz, 32-frame control interval. Inactive parameters must cost nothing per
// tick (ADR-0007); the active cases measure smoothing, host points and modulation. The publication
// rows time Pipeline::publishSnapshot, which processor::Instance calls after every block and flush
// since 2026-10-03, at an empty table (the fixed cost), at 256 parameters and at the 1 024 cap.

#include <keel/base/thread.hpp>
#include <keel/bench/bench.hpp>
#include <keel/params/pipeline.hpp>
#include <keel/rt/denormals.hpp>

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

using namespace keel;
using keel::base::NonRealtime;

namespace {

constexpr uint32_t kFrames = 512;
constexpr double kSampleRate = 48000.0;
constexpr uint32_t kParams = 256;

// Id texts must have static storage: a table of literals, one per parameter.
constexpr const char* kIds[kParams] = {
#define KEEL_ID_ROW(p)                                                                                        \
    "bench." #p "0", "bench." #p "1", "bench." #p "2", "bench." #p "3", "bench." #p "4", "bench." #p "5",       \
        "bench." #p "6", "bench." #p "7", "bench." #p "8", "bench." #p "9", "bench." #p "a", "bench." #p "b", \
        "bench." #p "c", "bench." #p "d", "bench." #p "e", "bench." #p "f"
    KEEL_ID_ROW(0), KEEL_ID_ROW(1), KEEL_ID_ROW(2), KEEL_ID_ROW(3), KEEL_ID_ROW(4), KEEL_ID_ROW(5),
    KEEL_ID_ROW(6), KEEL_ID_ROW(7), KEEL_ID_ROW(8), KEEL_ID_ROW(9), KEEL_ID_ROW(a), KEEL_ID_ROW(b),
    KEEL_ID_ROW(c), KEEL_ID_ROW(d), KEEL_ID_ROW(e), KEEL_ID_ROW(f),
#undef KEEL_ID_ROW
};

params::Table makeTable() {
    params::Table::Builder builder;
    builder.group("Bench");
    for (uint32_t i = 0; i < kParams; ++i) {
        params::Spec spec{};
        spec.id = params::Id::fromText(kIds[i]);
        spec.name = "Bench";
        spec.shortName = "B";
        spec.unit = "";
        spec.mapping = (i % 3 == 0) ? params::Mapping::logarithmic(20.0f, 20000.0f) : params::Mapping::linear(0.0f, 1.0f);
        spec.defaultPlain = (i % 3 == 0) ? 1000.0f : 0.5f;
        spec.smoothing = {params::Smoothing::Exponential, 0.02f};
        spec.flags = params::Automatable | params::Modulatable;
        builder.add(spec);
    }
    return builder.build();
}

struct Fixture {
    rt::DenormalGuard denormals;
    NonRealtime nrt;
    params::Table table;
    params::ValueStore store;
    params::Pipeline pipe;
    std::vector<float> scratch;
    int64_t position = 0;

    Fixture() : table(makeTable()), store(nrt, table), pipe(store), scratch(kFrames, 0.0f) {
        params::PipelineConfig config{};
        config.sampleRate = kSampleRate;
        config.maxFrames = kFrames;
        config.controlInterval = 32;
        static_cast<void>(pipe.prepare(nrt, config));
        pipe.render(0, kFrames); // settle the first-block bookkeeping
        position = kFrames;
    }

    void renderBlock() noexcept {
        pipe.render(position, kFrames);
        position += kFrames;
    }

    /// Keeps `count` parameters moving: a new target each block, alternating between two values.
    void retarget(uint32_t count) {
        const float value = (position / kFrames) % 2 == 0 ? 0.2f : 0.8f;
        store.beginBatch();
        for (uint32_t i = 0; i < count; ++i) {
            store.setNormalized(1 + 3 * (i % 85), value);
        }
        store.endBatch();
    }
};

} // namespace

KEEL_BENCH(params_render_256_inactive) {
    Fixture f;
    f.renderBlock();
    f.renderBlock();
    state.setFrames(kFrames).setSampleRate(kSampleRate).setItems(kParams);
    state.measure([&]() noexcept { f.renderBlock(); });
}

KEEL_BENCH(params_render_256_32_smoothing) {
    Fixture f;
    state.setFrames(kFrames).setSampleRate(kSampleRate).setItems(kParams);
    state.measure([&]() noexcept {
        f.retarget(32);
        f.renderBlock();
    });
}

KEEL_BENCH(params_render_256_32_host_points) {
    Fixture f;
    state.setFrames(kFrames).setSampleRate(kSampleRate).setItems(kParams);
    state.measure([&]() noexcept {
        for (uint32_t i = 0; i < 32; ++i) {
            const float value = (f.position / kFrames) % 2 == 0 ? 0.3f : 0.7f;
            static_cast<void>(f.pipe.inbox().push(params::AutomationPoint{
                static_cast<params::Frames>(i * 16), 2 + 3 * i, value, params::PointKind::Value, params::NoteScope{}}));
        }
        f.renderBlock();
    });
}

KEEL_BENCH(params_render_256_all_modulated) {
    Fixture f;
    state.setFrames(kFrames).setSampleRate(kSampleRate).setItems(kParams);
    state.measure([&]() noexcept {
        f.pipe.render(f.position, kFrames, params::Pipeline::TickCallback([&](const params::Tick& tick) noexcept {
                          const float amount = 0.1f * static_cast<float>(tick.index % 7) / 7.0f;
                          for (uint32_t i = 0; i < kParams; ++i) {
                              f.pipe.modulation().add(i, amount);
                          }
                      }));
        f.position += kFrames;
    });
}

KEEL_BENCH(params_lane_render_512) {
    Fixture f;
    f.retarget(1);
    f.renderBlock();
    state.setFrames(kFrames).setSampleRate(kSampleRate);
    state.measure([&]() noexcept {
        f.pipe.lane(1).render(f.scratch);
        bench::doNotOptimize(f.scratch[kFrames - 1]);
    });
}

namespace {

/// A table of `count` plain parameters, its id texts kept alive beside it.
struct Wide {
    std::vector<std::string> ids;
    params::Table table;
    explicit Wide(uint32_t count) : ids(count), table(build(ids)) {}
    static params::Table build(std::vector<std::string>& ids) {
        params::Table::Builder builder;
        builder.group("Wide");
        for (uint32_t i = 0; i < ids.size(); ++i) {
            ids[i] = "wide." + std::to_string(i);
            builder.add(params::Spec{.id = params::Id::fromText(ids[i].c_str()),
                                     .name = ids[i].c_str(),
                                     .shortName = "",
                                     .unit = "",
                                     .mapping = params::Mapping::linear(0.0f, 1.0f),
                                     .defaultPlain = 0.5f,
                                     .smoothing = {params::Smoothing::None, 0.0f},
                                     .flags = params::Automatable});
        }
        return builder.build();
    }
};

/// The pipeline of a `count`-parameter table, prepared and one block in, as Instance holds it when it
/// publishes.
struct PublishFixture {
    NonRealtime nrt;
    Wide wide;
    params::ValueStore store;
    params::Pipeline pipe;
    explicit PublishFixture(uint32_t count) : wide(count), store(nrt, wide.table), pipe(store) {
        params::PipelineConfig config{};
        config.sampleRate = kSampleRate;
        config.maxFrames = kFrames;
        config.controlInterval = 32;
        static_cast<void>(pipe.prepare(nrt, config));
        pipe.render(0, kFrames);
    }
};

/// Control's side of the mailbox at its worst: a thread that takes every snapshot the moment it lands,
/// so a publication meets the reader's exchange as often as it can. An editor reads at about 30 Hz.
struct EagerReader {
    params::ValueStore* store = nullptr;
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> taken{0};
    static void run(void* context) noexcept {
        auto* self = static_cast<EagerReader*>(context);
        while (!self->stop.load(std::memory_order_relaxed)) {
            if (self->store->hasNewSnapshot()) {
                bench::doNotOptimize(self->store->latestSnapshot().block);
                self->taken.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
};

} // namespace

KEEL_BENCH(params_publish_snapshot_0) {
    PublishFixture f(0);
    state.setItems(1);
    state.measure([&]() noexcept { f.pipe.publishSnapshot(); });
}

KEEL_BENCH(params_publish_snapshot_256) {
    PublishFixture f(256);
    state.setItems(256);
    state.measure([&]() noexcept { f.pipe.publishSnapshot(); });
}

KEEL_BENCH(params_publish_snapshot_1024) {
    PublishFixture f(params::kMaxParams);
    state.setItems(params::kMaxParams);
    state.measure([&]() noexcept { f.pipe.publishSnapshot(); });
}

KEEL_BENCH(params_publish_snapshot_1024_read_eagerly) {
    PublishFixture f(params::kMaxParams);
    EagerReader reader;
    reader.store = &f.store;
    base::Thread thread;
    if (!thread.start(f.nrt, "keel-bench-reader", &EagerReader::run, &reader).ok()) {
        return;
    }
    state.setItems(params::kMaxParams);
    state.measure([&]() noexcept { f.pipe.publishSnapshot(); });
    reader.stop.store(true, std::memory_order_relaxed);
    thread.join(f.nrt);
    bench::doNotOptimize(reader.taken.load(std::memory_order_relaxed));
}
