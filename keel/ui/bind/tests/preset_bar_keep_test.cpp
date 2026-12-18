// KEEP says "kept already" only while the sound is the one kept, whoever has changed what since
// (docs/PRESETS.md §4). Since 4e246d5a an open editor shows what host automation set, and KEEP's
// contract is to refuse only before the sound has changed; until 2026-10-05 it asked the control
// bridge's dirty flag, which only a person's edits set, so a favourite that automation alone had moved
// answered "kept already" and was never kept (Codex, LODESTONE Alpha 0.4, 2026-10-03). The host's
// values reach the instance here only through testing::Host's audio thread, and the bar hears of them
// through the bridge's poll, as an editor's timer polls it.

#include <keel/base/file.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/params/spec.hpp>
#include <keel/params/table.hpp>
#include <keel/presets/library.hpp>
#include <keel/processor/model.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/rt/scope.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/bind/preset_bar.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/text/font.hpp>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

using namespace keel;
using namespace keel::ui;

namespace {

namespace fs = std::filesystem;

constexpr double kRate = 48000.0;
constexpr base::Frames kMax = 64;

/// A sound whose whole state is what a preset keeps: an automatable level and tone, a hold a player
/// keeps down while stepping through presets (params::NotInPresets), the framework's bypass, and a
/// shape of the model's own that its product's editor sets without a parameter, as High Wired Nerves'
/// cable edits set its patch. It plays engine versions 1 and 2 (ADR-0054). Nothing in its state moves
/// while it plays.
class KeepModel : public processor::ModelBase {
public:
    static constexpr params::Id kLevelId = params::Id::of("keep.level");
    static constexpr params::Id kToneId = params::Id::of("keep.tone");
    static constexpr params::Id kHoldId = params::Id::of("keep.hold");

    [[nodiscard]] static const params::Table& table() {
        static const char* const kTones[] = {"Dark", "Warm", "Bright", "Glass"};
        static const params::Table kTable = [] {
            params::Table::Builder builder;
            builder.group("Keep");
            builder.add(params::Spec{.id = kLevelId,
                                     .name = "Level",
                                     .shortName = "Level",
                                     .unit = "",
                                     .mapping = params::Mapping::linear(0.0f, 1.0f),
                                     .defaultPlain = 0.5f,
                                     .smoothing = {params::Smoothing::Linear, 0.02f},
                                     .flags = params::Automatable});
            builder.add(params::Spec{.id = kToneId,
                                     .name = "Tone",
                                     .shortName = "Tone",
                                     .unit = "",
                                     .mapping = params::Mapping::enumerated(4),
                                     .defaultPlain = 0.0f,
                                     .smoothing = {params::Smoothing::None, 0.0f},
                                     .flags = params::Automatable,
                                     .enumLabels = kTones});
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

    [[nodiscard]] static const processor::Spec& spec() {
        static constexpr audio::ChannelLayout kLayouts[] = {audio::ChannelLayout::stereo()};
        static constexpr processor::BusSpec kBuses[] = {
            processor::BusSpec{"in", processor::BusDirection::Input, processor::BusKind::Main,
                               std::span<const audio::ChannelLayout>(kLayouts), false,
                               processor::BusSpec::kNoPair},
            processor::BusSpec{"out", processor::BusDirection::Output, processor::BusKind::Main,
                               std::span<const audio::ChannelLayout>(kLayouts), false, 0},
        };
        static const processor::Spec kSpec = [] {
            processor::Spec spec;
            spec.id = "org.keel.testing.keep";
            spec.name = "Keel Keep";
            spec.vendor = "Keel";
            spec.version = processor::Version{1, 0, 0};
            spec.categories = processor::CategoryAudioEffect;
            spec.buses = std::span<const processor::BusSpec>(kBuses);
            spec.parameters = &table();
            spec.stateSchema = state::Schema{"keep", 1};
            spec.engine = processor::EngineVersions{2, 1};
            spec.controlInterval = 32;
            return spec;
        }();
        return kSpec;
    }

    [[nodiscard]] base::Status configure(const processor::Configure& configure) {
        static_cast<void>(configure);
        levelIndex_ = table().indexOf(kLevelId).value_or(0);
        return base::Status::success();
    }

    [[nodiscard]] processor::ProcessStatus process(processor::Block& block) noexcept {
        const params::Lane level = block.lane(levelIndex_);
        const audio::View<const float> in = block.inputs[0].audio;
        audio::View<float> out = block.outputs[0].audio;
        for (std::uint32_t c = 0; c < out.numChannels() && c < in.numChannels(); ++c) {
            for (base::Frames f = 0; f < block.frames; ++f) {
                out.data(c)[f] = in.data(c)[f] * level.at(f);
            }
        }
        return processor::ProcessStatus::Continue;
    }

    void save(state::Tree& tree, processor::StateContext context) const {
        static_cast<void>(context);
        tree.set("shape", shape_);
    }

    [[nodiscard]] base::Status load(const state::Tree& tree, processor::StateContext context,
                                    std::uint32_t engine) {
        static_cast<void>(context);
        static_cast<void>(engine);
        shape_ = tree.get<std::int64_t>("shape", 0);
        return base::Status::success();
    }

    /// What the product's editor does to the model's own state: Control role, no parameter moves,
    /// and nothing tells the bridge.
    void setShape(std::int64_t shape) noexcept { shape_ = shape; }

private:
    std::uint32_t levelIndex_ = 0;
    std::int64_t shape_ = 0;
};

static_assert(processor::Model<KeepModel>);
static_assert(processor::EngineVersionedModel<KeepModel>);

struct TempDir {
    fs::path path;
    TempDir() {
        std::error_code ec;
        static int made = 0; // two in one test would otherwise share a tick of the clock
        path = fs::temp_directory_path(ec) /
               ("keel-preset-bar-keep-test-" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
                std::to_string(++made));
        fs::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

/// Counts what the host is told: a host that hears stateDirty marks its project changed.
struct Link final : processor::HostLink {
    int dirty = 0;
    void stateDirty() noexcept override { ++dirty; }
};

/// What a kept preset file holds, read back through the decoder; -1 where it holds nothing.
struct KeptFile {
    double level = -1.0;
    double tone = -1.0;
    std::int64_t shape = -1;
    std::int64_t engine = -1; ///< 1 when the file names none (ADR-0054 writes it only above 1)
};

[[nodiscard]] KeptFile readKept(const base::NonRealtime& nrt, const fs::path& file) {
    KeptFile kept;
    const base::Result<std::vector<std::byte>> bytes = base::readFile(nrt, file.string().c_str());
    if (!bytes.ok()) {
        return kept;
    }
    const base::Result<presets::Decoded> decoded = presets::decode(bytes.value());
    if (!decoded.ok()) {
        return kept;
    }
    const state::Tree& modules = decoded.value().modules;
    if (const state::Tree* parameters = modules.findChild("parameters")) {
        kept.level = parameters->get<double>("keep.level", -1.0);
        kept.tone = parameters->get<double>("keep.tone", -1.0);
    }
    if (const state::Tree* model = modules.findChild("keep")) {
        kept.shape = model->get<std::int64_t>("shape", -1);
    }
    kept.engine = modules.get<std::int64_t>("engineVersion", 1);
    return kept;
}

[[nodiscard]] std::size_t filesIn(const fs::path& dir) {
    std::error_code ec;
    std::size_t count = 0;
    for (fs::directory_iterator it(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        ++count;
    }
    return count;
}

/// An instance on testing::Host with an editor's preset bar over a user directory of its own. The
/// bar's messages go to `said`, as a product's status line would take them.
struct Rig {
    base::NonRealtime nrt;
    Link link;
    std::unique_ptr<text::FontLibrary> fonts;
    std::unique_ptr<processor::testing::Host> host;
    Scene scene;
    TempDir dir;
    PresetBar* bar = nullptr;
    std::vector<std::string> said;
    std::uint32_t level = 99;
    std::uint32_t tone = 99;
    std::uint32_t hold = 99;
    base::SamplePosition at = 0;

    Rig() {
        auto created = text::FontLibrary::create(nrt);
        if (created.ok()) {
            fonts = std::move(created.value());
            scene.setFonts(fonts.get());
        }
        scene.setSize({1400.0f, 300.0f});
        host = std::make_unique<processor::testing::Host>(nrt,
                                                          processor::Instance::create<KeepModel>(nrt, link));
        const params::Table& table = host->instance().parameters();
        level = table.indexOf(KeepModel::kLevelId).value_or(99);
        tone = table.indexOf(KeepModel::kToneId).value_or(99);
        hold = table.indexOf(KeepModel::kHoldId).value_or(99);
    }
    [[nodiscard]] bool ready() {
        if (fonts == nullptr || level == 99u || tone == 99u || hold == 99u ||
            !host->configure(kRate, kMax).ok()) {
            return false;
        }
        bar = &scene.root().emplace<PresetBar>(host->instance(),
                                               presets::Library::Config{{}, dir.path.string(), true});
        bar->setOnReport([this](std::string_view text) { said.emplace_back(text); });
        scene.layoutIfNeeded();
        return true;
    }
    [[nodiscard]] processor::ControlBridge& bridge() { return host->instance().bridge(); }
    [[nodiscard]] KeepModel& model() { return *host->instance().modelAs<KeepModel>(); }
    [[nodiscard]] float value(std::uint32_t param) { return bridge().get(param); }
    [[nodiscard]] std::string label() { return bar->nameLabel().text(); }
    [[nodiscard]] KeptFile kept(std::string_view name) {
        return readKept(nrt, dir.path / (std::string(name) + std::string(presets::kFileExtension)));
    }
    /// One block with nothing from the host, then the editor's timer: the instance has published after
    /// the block, and the bridge's poll tells the bar what the host changed.
    [[nodiscard]] bool block() {
        const bool ran = host->process(kMax, at) == processor::ProcessStatus::Continue;
        at += kMax;
        static_cast<void>(bridge().poll());
        return ran;
    }
    /// One block in which the host automates `param` to `plain` at its first frame, then the poll.
    [[nodiscard]] bool automate(std::uint32_t param, float plain) {
        host->pushAutomation(0, param, plain);
        return block();
    }
    /// KEEP as a person presses it, with what came of it printed.
    bool press(const char* when) {
        const std::size_t before = said.size();
        const bool wrote = bar->keep();
        std::printf("    %s: KEEP %s - \"%s\"; %zu file(s); the label reads \"%s\"\n", when,
                    wrote ? "wrote" : "refused", said.size() > before ? said.back().c_str() : "",
                    filesIn(dir.path), label().c_str());
        return wrote;
    }
};

} // namespace

KEEL_TEST(ui_preset_bar_keeps_a_favourite_that_only_the_hosts_automation_has_changed) {
    Rig rig;
    KEEL_REQUIRE(rig.ready());
    KEEL_REQUIRE(rig.press("a fresh instance at level 0.5"));
    KEEL_REQUIRE(rig.label() == "Kept sound");

    // The host moves the level inside an ordinary block, and the editor's timer polls. Nothing else
    // happens: no Control call, no edit.
    KEEL_REQUIRE(rig.automate(rig.level, 0.8f));
    std::printf(
        "    one block of automation to 0.8: the store holds %.3f, \"Kept sound\" %.3f; dirty %d, the host "
        "told %d time(s)\n",
        static_cast<double>(rig.value(rig.level)), rig.kept("Kept sound").level, rig.bridge().dirty() ? 1 : 0,
        rig.link.dirty);
    const bool kept = rig.press("after it");
    const KeptFile first = rig.kept("Kept sound");
    const KeptFile second = rig.kept("Kept sound 2");
    std::printf("    \"Kept sound\" holds level %.3f, \"Kept sound 2\" %.3f\n", first.level, second.level);
    KEEL_CHECK(kept);
    KEEL_CHECK(!rig.said.empty() && rig.said.back() == "Kept \"Kept sound 2\" in Favourites.");
    KEEL_CHECK(rig.label() == "Kept sound 2");
    KEEL_CHECK_EQ(filesIn(rig.dir.path), std::size_t{2});
    KEEL_CHECK_NEAR(second.level, 0.8, 1e-6); // the sound the host made
    KEEL_CHECK_NEAR(first.level, 0.5, 1e-6);  // and the first as it was kept
    // The host's automation is still not a person's edit: the host was never told it changed its project.
    KEEL_CHECK_FALSE(rig.bridge().dirty());
    KEEL_CHECK_EQ(rig.link.dirty, 0);

    // Kept, it is kept already; and a choice the host makes is a new sound like any other.
    KEEL_CHECK_FALSE(rig.press("pressed again"));
    KEEL_CHECK(rig.said.back() == "\"Kept sound 2\" is kept already.");
    KEEL_REQUIRE(rig.automate(rig.tone, 2.0f));
    KEEL_CHECK(rig.press("after the host chose tone 2"));
    KEEL_CHECK_NEAR(rig.kept("Kept sound 3").tone, 2.0, 1e-6);
    KEEL_CHECK_EQ(filesIn(rig.dir.path), std::size_t{3});
}

KEEL_TEST(ui_preset_bar_says_kept_already_while_the_sound_is_the_one_kept) {
    Rig rig;
    KEEL_REQUIRE(rig.ready());
    KEEL_REQUIRE(rig.press("a fresh instance"));
    const std::string already = "\"Kept sound\" is kept already.";
    std::size_t refused = 0;
    const auto refuse = [&](const char* when) {
        const bool kept = rig.press(when);
        refused += !kept && !rig.said.empty() && rig.said.back() == already ? 1u : 0u;
        return kept;
    };

    KEEL_CHECK_FALSE(refuse("pressed again at once, as a double click does"));
    for (int b = 0; b < 4; ++b) {
        KEEL_REQUIRE(rig.block());
    }
    KEEL_CHECK_FALSE(refuse("after four blocks with nothing from the host"));
    KEEL_REQUIRE(rig.automate(rig.level, 0.5f));
    KEEL_REQUIRE(rig.automate(rig.tone, 0.0f));
    KEEL_CHECK_FALSE(refuse("after the host sent the kept values again"));
    KEEL_REQUIRE(rig.automate(rig.level, 0.9f));
    KEEL_REQUIRE(rig.automate(rig.level, 0.5f));
    KEEL_CHECK_FALSE(refuse("after the host moved the level away and back"));
    // Neither the bypass nor a session parameter is in a preset, which is a sound (docs/PRESETS.md §1).
    const std::uint32_t bypass = rig.host->instance().bypassParameter();
    KEEL_REQUIRE(rig.automate(bypass, 1.0f));
    KEEL_REQUIRE(rig.automate(rig.hold, 1.0f));
    std::printf("    the host has bypassed the plug-in (%.0f) and held the hold (%.0f)\n",
                static_cast<double>(rig.value(bypass)), static_cast<double>(rig.value(rig.hold)));
    KEEL_CHECK_EQ(rig.value(bypass), 1.0f); // the premise: both moved
    KEEL_CHECK_EQ(rig.value(rig.hold), 1.0f);
    KEEL_CHECK_FALSE(refuse("after that"));
    KEEL_CHECK_EQ(refused, std::size_t{5});
    KEEL_CHECK_EQ(filesIn(rig.dir.path), std::size_t{1});
}

KEEL_TEST(ui_preset_bar_marks_and_keeps_a_persons_edit_as_before) {
    Rig rig;
    KEEL_REQUIRE(rig.ready());
    KEEL_REQUIRE(rig.press("a fresh instance"));

    // The * is a person's unsaved edits (docs/PRESETS.md §4): the host's automation leaves it off, and a
    // person's turn of a control puts it on and tells the host its project changed, as before.
    KEEL_REQUIRE(rig.automate(rig.level, 0.8f));
    const std::string automated = rig.label();
    rig.bridge().set(rig.tone, 2.0f); // what a control does
    const std::string edited = rig.label();
    std::printf(
        "    after the host's automation the label reads \"%s\"; after a person's edit \"%s\", dirty %d, the "
        "host told %d time(s)\n",
        automated.c_str(), edited.c_str(), rig.bridge().dirty() ? 1 : 0, rig.link.dirty);
    KEEL_CHECK(automated == "Kept sound");
    KEEL_CHECK(edited == "Kept sound *");
    KEEL_CHECK(rig.bridge().dirty());
    KEEL_CHECK_EQ(rig.link.dirty, 1);

    // KEEP keeps what is heard, the person's tone with the host's level, and the * goes with the save.
    KEEL_CHECK(rig.press("after the edit"));
    KEEL_CHECK(rig.label() == "Kept sound 2");
    KEEL_CHECK_FALSE(rig.bridge().dirty());
    const KeptFile kept = rig.kept("Kept sound 2");
    KEEL_CHECK_NEAR(kept.level, 0.8, 1e-6);
    KEEL_CHECK_NEAR(kept.tone, 2.0, 1e-6);

    // Turned and turned back, the sound is the one kept: KEEP makes no copy of it, and the * stays until a
    // save or a load, as it always has after an edit.
    rig.bridge().set(rig.tone, 3.0f);
    rig.bridge().set(rig.tone, 2.0f);
    KEEL_CHECK(rig.label() == "Kept sound 2 *");
    KEEL_CHECK_FALSE(rig.press("after a turn of the tone and back"));
    KEEL_CHECK(rig.said.back() == "\"Kept sound 2\" is kept already.");
    KEEL_CHECK_EQ(filesIn(rig.dir.path), std::size_t{2});
}

KEEL_TEST(ui_preset_bar_keeps_a_sound_its_model_or_engine_changed_without_a_parameter) {
    Rig rig;
    KEEL_REQUIRE(rig.ready());
    KEEL_REQUIRE(rig.press("a fresh instance at shape 0 on engine 2"));

    // The product's editor changes the model's own state, a cable or a routing, and tells the bridge
    // nothing, as High Wired Nerves' patch edits do in main's copy of it on 2026-10-05 (its own branch
    // marks them dirty since its D-107): no parameter moves, nothing is dirty.
    rig.model().setShape(7);
    KEEL_CHECK_FALSE(rig.bridge().dirty());
    KEEL_CHECK(rig.press("after the model's shape went to 7"));
    // A person moves the sound to engine version 1 (ADR-0054), which moves no parameter either.
    KEEL_REQUIRE(rig.host->instance().changeEngine(1).ok());
    KEEL_CHECK_FALSE(rig.bridge().dirty());
    KEEL_CHECK(rig.press("after the engine went to version 1"));
    KEEL_CHECK_FALSE(rig.press("pressed again"));
    const KeptFile first = rig.kept("Kept sound");
    const KeptFile second = rig.kept("Kept sound 2");
    const KeptFile third = rig.kept("Kept sound 3");
    std::printf("    shape and engine: \"Kept sound\" %lld and %lld, \"Kept sound 2\" %lld and %lld, "
                "\"Kept sound 3\" %lld and %lld\n",
                static_cast<long long>(first.shape), static_cast<long long>(first.engine),
                static_cast<long long>(second.shape), static_cast<long long>(second.engine),
                static_cast<long long>(third.shape), static_cast<long long>(third.engine));
    KEEL_CHECK_EQ(first.shape, std::int64_t{0});
    KEEL_CHECK_EQ(first.engine, std::int64_t{2});
    KEEL_CHECK_EQ(second.shape, std::int64_t{7});
    KEEL_CHECK_EQ(second.engine, std::int64_t{2});
    KEEL_CHECK_EQ(third.shape, std::int64_t{7});
    KEEL_CHECK_EQ(third.engine, std::int64_t{1});
    KEEL_CHECK_EQ(filesIn(rig.dir.path), std::size_t{3});
}

KEEL_TEST(ui_preset_bar_keeping_adds_nothing_to_the_audio_thread) {
    if (!base::guard::isCompiledIn()) {
        KEEL_SKIP("allocation guard is compiled into Guarded test executables only");
    }
    Rig rig;
    KEEL_REQUIRE(rig.ready());
    KEEL_REQUIRE(rig.press("a fresh instance"));
    // Blocks and flushes carrying the host's automation under the RT guard, with the bar, its library
    // and a kept favourite alive; the bar hears of them afterwards, on Control.
    const std::uint64_t allocationsBefore = base::guard::allocationCount();
    std::uint32_t violations = 0;
    {
        keel::testing::RealtimeProbe probe;
        keel::testing::RealtimeProbe::reset();
        for (std::uint32_t b = 0; b < 8; ++b) {
            rig.host->pushAutomation(0, rig.level, 0.1f * static_cast<float>(b));
            rig.host->pushAutomation(0, rig.tone, static_cast<float>(b % 4));
            static_cast<void>(rig.host->process(b % 2 == 0 ? kMax : 0, rig.at));
            rig.at += kMax;
            {
                rt::RealtimeScope scope(rig.host->threadContext());
                rig.host->instance().flush(rig.host->eventsIn(), rig.host->eventsOut());
            }
        }
        violations = keel::testing::RealtimeProbe::violations();
    }
    const std::uint64_t allocations = base::guard::allocationCount() - allocationsBefore;
    static_cast<void>(rig.bridge().poll());
    std::printf(
        "    8 blocks (half of them empty) and 8 flushes of automation: %llu allocations, %u guard reports\n",
        static_cast<unsigned long long>(allocations), violations);
    KEEL_CHECK_EQ(allocations, std::uint64_t{0});
    KEEL_CHECK_EQ(violations, 0u);
    KEEL_CHECK(rig.press("after them")); // what they carried reached the store, and KEEP keeps it
}

// High Wired Nerves' GENERATE replaces the sound with a new patch, which is no preset's, and detaches the
// library (presets::Library::detach). Without the detach, Save after a KEEP and a GENERATE wrote the new
// patch over the favourite (its IMPROVEMENT_PLAN item 12: "KEEP -> GENERATE -> Save leaves the favourite's
// file bytes unchanged").
KEEL_TEST(ui_preset_bar_save_after_a_detach_leaves_the_kept_favourite_as_it_was) {
    Rig rig;
    KEEL_REQUIRE(rig.ready());
    KEEL_REQUIRE(rig.press("a fresh instance at level 0.5"));
    const fs::path favourite = rig.dir.path / ("Kept sound" + std::string(presets::kFileExtension));
    const base::Result<std::vector<std::byte>> before = base::readFile(rig.nrt, favourite.string().c_str());
    KEEL_REQUIRE(before.ok());

    // GENERATE: the product's editor sets a new level and a new shape of the model's own, then detaches.
    rig.bridge().set(rig.level, 0.9f);
    rig.model().setShape(3);
    const std::string generated = rig.label();
    rig.bar->library().detach();
    const std::string detached = rig.label();
    rig.bar->saveButton().activate();
    const std::string saved = rig.label();
    const base::Result<std::vector<std::byte>> after = base::readFile(rig.nrt, favourite.string().c_str());
    KEEL_REQUIRE(after.ok());
    const bool unchanged = after.value() == before.value();
    const KeptFile written = rig.kept("Preset");
    std::printf("    the label reads \"%s\" after GENERATE, \"%s\" after the detach and \"%s\" after Save; the "
                "favourite is %s; \"Preset\" holds level %.3f and shape %lld; %zu file(s)\n",
                generated.c_str(), detached.c_str(), saved.c_str(), unchanged ? "byte for byte as kept" : "CHANGED",
                written.level, static_cast<long long>(written.shape), filesIn(rig.dir.path));
    KEEL_CHECK(generated == "Kept sound *");
    KEEL_CHECK(detached == "(no preset) *");
    KEEL_CHECK(saved == "Preset");
    KEEL_CHECK(unchanged);
    KEEL_CHECK_NEAR(written.level, 0.9, 1e-6);
    KEEL_CHECK_EQ(written.shape, std::int64_t{3});
    KEEL_CHECK_EQ(filesIn(rig.dir.path), std::size_t{2});
    KEEL_CHECK_FALSE(rig.bridge().dirty());
}
