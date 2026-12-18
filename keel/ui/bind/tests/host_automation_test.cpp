// Host automation that reaches a plug-in only through its audio thread - points the parameter
// pipeline applies inside Instance::process or Instance::flush - reaches the controls bound to it in
// an open editor, with nothing but the instance publishing on its behalf. Chaos Engine's Dropdown
// kept showing family 0 after a host had automated family 2 into the store (Codex's review of
// 2026-10-02): Instance rendered the pipeline and never published its snapshot, so Editor::poll had
// nothing to read. NOTHING HERE PUBLISHES BY HAND: a test that published after host.process is what
// hid the gap for as long as it existed (processor_control_bridge_polls_host_automation_to_listeners).

#include <keel/params/spec.hpp>
#include <keel/params/table.hpp>
#include <keel/processor/model.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/bind/binding.hpp>
#include <keel/ui/core/scene.hpp>

#include <cstdio>
#include <memory>
#include <vector>

using namespace keel;
using namespace keel::ui;

namespace {

constexpr double kRate = 48000.0;
constexpr base::Frames kMax = 64;

/// A four-way choice, as Chaos Engine's family is, and a smoothed level, whose finals trail its
/// target while it glides.
class ChoiceModel : public processor::ModelBase {
public:
    static constexpr params::Id kFamilyId = params::Id::of("choice.family");
    static constexpr params::Id kLevelId = params::Id::of("choice.level");

    [[nodiscard]] static const params::Table& table() {
        static const char* const kFamilies[] = {"Saw", "Square", "Noise", "Grain"};
        static const params::Table kTable = [] {
            params::Table::Builder builder;
            builder.group("Choice");
            builder.add(params::Spec{.id = kFamilyId,
                                     .name = "Family",
                                     .shortName = "Family",
                                     .unit = "",
                                     .mapping = params::Mapping::enumerated(4),
                                     .defaultPlain = 0.0f,
                                     .smoothing = {params::Smoothing::None, 0.0f},
                                     .flags = params::Automatable,
                                     .enumLabels = kFamilies});
            builder.add(params::Spec{.id = kLevelId,
                                     .name = "Level",
                                     .shortName = "Level",
                                     .unit = "",
                                     .mapping = params::Mapping::linear(0.0f, 1.0f),
                                     .defaultPlain = 0.5f,
                                     .smoothing = {params::Smoothing::Linear, 0.02f},
                                     .flags = params::Automatable});
            return builder.build();
        }();
        return kTable;
    }

    [[nodiscard]] static const processor::Spec& spec() {
        static constexpr audio::ChannelLayout kLayouts[] = {audio::ChannelLayout::stereo()};
        static constexpr processor::BusSpec kBuses[] = {
            processor::BusSpec{"in", processor::BusDirection::Input, processor::BusKind::Main,
                               std::span<const audio::ChannelLayout>(kLayouts), false, processor::BusSpec::kNoPair},
            processor::BusSpec{"out", processor::BusDirection::Output, processor::BusKind::Main,
                               std::span<const audio::ChannelLayout>(kLayouts), false, 0},
        };
        static const processor::Spec kSpec = [] {
            processor::Spec spec;
            spec.id = "org.keel.testing.choice";
            spec.name = "Keel Choice";
            spec.vendor = "Keel";
            spec.version = processor::Version{1, 0, 0};
            spec.categories = processor::CategoryAudioEffect;
            spec.buses = std::span<const processor::BusSpec>(kBuses);
            spec.parameters = &table();
            spec.stateSchema = state::Schema{"choice", 1};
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
        // The model reads the lanes the instance rendered and owns no publication of its own.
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

private:
    std::uint32_t levelIndex_ = 0;
};

static_assert(processor::Model<ChoiceModel>);

class ChoiceEditor final : public Editor {
public:
    using Editor::Editor;
    void build() override {
        Element& row = scene().root().emplace<Element>();
        family = &row.emplace<Dropdown>();
        level = &row.emplace<Knob>();
        KEEL_VERIFY(parameters().bind(*family, ChoiceModel::kFamilyId));
        KEEL_VERIFY(parameters().bind(*level, ChoiceModel::kLevelId));
    }
    Dropdown* family = nullptr;
    Knob* level = nullptr;
};

/// Every notification a listener received, by parameter and source.
struct Recorder final : params::Listener {
    struct Entry {
        std::uint32_t param;
        float plain;
        params::EditSource source;
    };
    std::vector<Entry> entries;
    void parameterChanged(std::uint32_t param, float plain, params::EditSource source) override {
        entries.push_back(Entry{param, plain, source});
    }
    [[nodiscard]] std::size_t count(std::uint32_t param, params::EditSource source) const {
        std::size_t n = 0;
        for (const Entry& e : entries) {
            n += e.param == param && e.source == source ? 1u : 0u;
        }
        return n;
    }
};

struct Link final : processor::HostLink {
    int dirty = 0;
    void stateDirty() noexcept override { ++dirty; }
};

struct Rig {
    base::NonRealtime nrt;
    Link link;
    std::unique_ptr<text::FontLibrary> fonts;
    std::unique_ptr<processor::testing::Host> host;
    std::uint32_t family = 0;
    std::uint32_t level = 0;

    Rig() {
        auto f = text::FontLibrary::create(nrt);
        if (f.ok()) {
            fonts = std::move(f.value());
        }
        host = std::make_unique<processor::testing::Host>(nrt, processor::Instance::create<ChoiceModel>(nrt, link));
        family = host->instance().parameters().indexOf(ChoiceModel::kFamilyId).value_or(99);
        level = host->instance().parameters().indexOf(ChoiceModel::kLevelId).value_or(99);
    }
    [[nodiscard]] bool ready() { return fonts != nullptr && family != 99u && level != 99u && host->configure(kRate, kMax).ok(); }
    [[nodiscard]] processor::ControlBridge& bridge() { return host->instance().bridge(); }
    [[nodiscard]] std::unique_ptr<Editor> open() { return makeEditor<ChoiceEditor>(nrt, host->instance(), *fonts); }
    [[nodiscard]] float normalized(std::uint32_t param, float plain) const {
        return host->instance().parameters().at(param).mapping.toNormalized(plain);
    }
};

} // namespace

KEEL_TEST(ui_bind_host_automation_through_the_audio_thread_reaches_an_open_editor) {
    Rig rig;
    KEEL_REQUIRE(rig.ready());
    std::unique_ptr<Editor> owned = rig.open();
    auto& editor = static_cast<ChoiceEditor&>(*owned);
    Recorder recorder;
    rig.bridge().addListener(&recorder);
    KEEL_REQUIRE_EQ(editor.family->selected(), std::size_t{0});

    // The host automates family 2 and level 0.8 inside an ordinary block, and the window's timer
    // polls the editor. Nothing else happens: no Control call, no publication by hand.
    rig.host->pushAutomation(0, rig.family, 2.0f);
    rig.host->pushAutomation(0, rig.level, 0.8f);
    KEEL_REQUIRE(rig.host->process(kMax, 0) == processor::ProcessStatus::Continue);
    editor.poll();
    std::printf("    one block of automation to family 2 and level 0.8: the store holds %.0f and %.3f; the dropdown "
                "shows %zu and the knob %.3f; Host notifications %zu and %zu, %zu in all\n",
                static_cast<double>(rig.bridge().get(rig.family)), static_cast<double>(rig.bridge().get(rig.level)),
                editor.family->selected(), static_cast<double>(editor.level->value()),
                recorder.count(rig.family, params::EditSource::Host), recorder.count(rig.level, params::EditSource::Host),
                recorder.entries.size());
    KEEL_CHECK_EQ(rig.bridge().get(rig.family), 2.0f);
    KEEL_CHECK_EQ(editor.family->selected(), std::size_t{2});
    KEEL_CHECK(editor.family->selectedText() == "Noise");
    KEEL_CHECK_NEAR(editor.level->value(), rig.normalized(rig.level, 0.8f), 1e-6f);
    KEEL_CHECK_EQ(recorder.count(rig.family, params::EditSource::Host), std::size_t{1});
    KEEL_CHECK_EQ(recorder.count(rig.level, params::EditSource::Host), std::size_t{1});
    KEEL_CHECK_EQ(recorder.entries.size(), std::size_t{2}); // nothing as Control or Preset

    // A value the host set is not the person's edit: nothing goes back to the host, nothing is
    // dirty, and there is nothing to undo.
    KEEL_CHECK_EQ(rig.bridge().pendingEdits(), 0u);
    KEEL_CHECK_FALSE(rig.bridge().dirty());
    KEEL_CHECK_EQ(rig.link.dirty, 0);
    KEEL_CHECK_FALSE(editor.history().canUndo());

    // The knob shows the value the host set, not where the 20 ms glide toward it has got to: the
    // snapshot's finals carry the glide, its values the authority.
    const params::Snapshot& snapshot = rig.bridge().latestSnapshot();
    KEEL_REQUIRE_EQ(snapshot.values.size(), rig.host->instance().parameters().size()); // one was published
    std::printf("    the snapshot after that block: level value %.3f, final %.4f, block %llu\n",
                static_cast<double>(snapshot.values[rig.level]), static_cast<double>(snapshot.finals[rig.level]),
                static_cast<unsigned long long>(snapshot.block));
    KEEL_CHECK_EQ(snapshot.values[rig.level], 0.8f);
    KEEL_CHECK(snapshot.finals[rig.level] > 0.5f && snapshot.finals[rig.level] < 0.8f);
    KEEL_CHECK_EQ(snapshot.block, std::uint64_t{1});

    // Blocks that bring nothing new, and a host that sends the same values again, tell nobody twice.
    for (int b = 1; b <= 4; ++b) {
        if (b == 2) {
            rig.host->pushAutomation(5, rig.family, 2.0f);
            rig.host->pushAutomation(5, rig.level, 0.8f);
        }
        KEEL_REQUIRE(rig.host->process(kMax, b * kMax) == processor::ProcessStatus::Continue);
        editor.poll();
    }
    std::printf("    four more blocks, one repeating both values: %zu notifications in all, block %llu\n",
                recorder.entries.size(), static_cast<unsigned long long>(rig.bridge().latestSnapshot().block));
    KEEL_CHECK_EQ(recorder.entries.size(), std::size_t{2});
    KEEL_CHECK_EQ(editor.family->selected(), std::size_t{2});
    KEEL_CHECK_EQ(rig.bridge().latestSnapshot().block, std::uint64_t{5});
    rig.bridge().removeListener(&recorder);
}

KEEL_TEST(ui_bind_an_editor_opened_after_automation_shows_what_the_host_set) {
    Rig rig;
    KEEL_REQUIRE(rig.ready());
    // No window is open while the host automates: the blocks publish to nobody.
    rig.host->pushAutomation(0, rig.family, 3.0f);
    rig.host->pushAutomation(0, rig.level, 0.25f);
    for (int b = 0; b < 3; ++b) {
        KEEL_REQUIRE(rig.host->process(kMax, b * kMax) == processor::ProcessStatus::Continue);
    }
    // The window opens now. Its controls take the values as they bind, and its first poll changes
    // nothing and sends nothing back to the host.
    std::unique_ptr<Editor> owned = rig.open();
    auto& editor = static_cast<ChoiceEditor&>(*owned);
    const std::size_t boundFamily = editor.family->selected();
    const float boundLevel = editor.level->value();
    editor.poll();
    std::printf("    opened after three blocks of automation to family 3 and level 0.25: bound at %zu and %.3f, "
                "%zu and %.3f after its first poll\n",
                boundFamily, static_cast<double>(boundLevel), editor.family->selected(),
                static_cast<double>(editor.level->value()));
    KEEL_CHECK_EQ(boundFamily, std::size_t{3});
    KEEL_CHECK_NEAR(boundLevel, 0.25f, 1e-6f);
    KEEL_CHECK_EQ(editor.family->selected(), std::size_t{3});
    KEEL_CHECK_NEAR(editor.level->value(), 0.25f, 1e-6f);
    KEEL_CHECK_EQ(rig.bridge().pendingEdits(), 0u);
    KEEL_CHECK_FALSE(rig.bridge().dirty());
    KEEL_CHECK_FALSE(editor.history().canUndo());

    // And the host's next change reaches it like any other.
    rig.host->pushAutomation(0, rig.family, 1.0f);
    KEEL_REQUIRE(rig.host->process(kMax, 3 * kMax) == processor::ProcessStatus::Continue);
    editor.poll();
    KEEL_CHECK_EQ(editor.family->selected(), std::size_t{1});
}

KEEL_TEST(ui_bind_a_control_in_a_persons_hands_keeps_their_value_while_the_host_automates_it) {
    Rig rig;
    KEEL_REQUIRE(rig.ready());
    std::unique_ptr<Editor> owned = rig.open();
    auto& editor = static_cast<ChoiceEditor&>(*owned);
    editor.scene().setSize(editor.preferredSize());
    editor.scene().layoutIfNeeded();

    // The person takes hold of the knob and turns it.
    const Point start = editor.level->sceneBounds().center();
    PointerEvent down;
    down.kind = PointerKind::Down;
    down.scenePosition = start;
    down.button = PointerButton::Primary;
    editor.scene().pointer(down);
    PointerEvent move = down;
    move.kind = PointerKind::Move;
    move.scenePosition = {start.x, start.y - 30.0f};
    editor.scene().pointer(move);
    KEEL_REQUIRE(rig.bridge().gestureActive(rig.level));
    const float held = editor.level->value();

    // The host automates that parameter, and the family beside it, in the next block.
    rig.host->pushAutomation(0, rig.level, 0.9f);
    rig.host->pushAutomation(0, rig.family, 2.0f);
    KEEL_REQUIRE(rig.host->process(kMax, 0) == processor::ProcessStatus::Continue);
    editor.poll();
    std::printf("    held at %.3f while the host sent 0.9: the store holds %.3f and the knob shows %.3f; the family "
                "beside it shows %zu\n",
                static_cast<double>(held), static_cast<double>(rig.bridge().getNormalized(rig.level)),
                static_cast<double>(editor.level->value()), editor.family->selected());
    KEEL_CHECK(held != rig.normalized(rig.level, 0.5f)); // the premise: the turn moved it
    KEEL_CHECK_NEAR(rig.bridge().getNormalized(rig.level), held, 1e-6f);
    KEEL_CHECK_NEAR(editor.level->value(), held, 1e-6f);
    KEEL_CHECK_EQ(editor.family->selected(), std::size_t{2}); // nobody holds it

    // Let go, and the host's next value reaches the knob.
    PointerEvent up = move;
    up.kind = PointerKind::Up;
    editor.scene().pointer(up);
    KEEL_REQUIRE(!rig.bridge().gestureActive(rig.level));
    rig.host->pushAutomation(0, rig.level, 0.1f);
    KEEL_REQUIRE(rig.host->process(kMax, kMax) == processor::ProcessStatus::Continue);
    editor.poll();
    KEEL_CHECK_NEAR(editor.level->value(), rig.normalized(rig.level, 0.1f), 1e-6f);
}

KEEL_TEST(ui_bind_a_choice_made_after_a_block_is_not_taken_back_by_that_blocks_snapshot) {
    Rig rig;
    KEEL_REQUIRE(rig.ready());
    std::unique_ptr<Editor> owned = rig.open();
    auto& editor = static_cast<ChoiceEditor&>(*owned);
    Recorder recorder;
    rig.bridge().addListener(&recorder);

    // A block carries the host's family 2; before the window polls, the person chooses family 3.
    rig.host->pushAutomation(0, rig.family, 2.0f);
    KEEL_REQUIRE(rig.host->process(kMax, 0) == processor::ProcessStatus::Continue);
    editor.family->selectFromUser(3);
    editor.poll();
    std::printf("    the block published family 2, then the person chose 3: the dropdown shows %zu, the store "
                "holds %.0f, Host notifications %zu\n",
                editor.family->selected(), static_cast<double>(rig.bridge().get(rig.family)),
                recorder.count(rig.family, params::EditSource::Host));
    KEEL_CHECK_EQ(editor.family->selected(), std::size_t{3});
    KEEL_CHECK_EQ(rig.bridge().get(rig.family), 3.0f);
    KEEL_CHECK_EQ(recorder.count(rig.family, params::EditSource::Host), std::size_t{0});

    // The next block hears the person's choice and its snapshot agrees with it: nobody is told.
    KEEL_REQUIRE(rig.host->process(kMax, kMax) == processor::ProcessStatus::Continue);
    editor.poll();
    KEEL_CHECK_EQ(editor.family->selected(), std::size_t{3});
    KEEL_CHECK_EQ(recorder.count(rig.family, params::EditSource::Host), std::size_t{0});

    // And the host's next value reaches the dropdown.
    rig.host->pushAutomation(0, rig.family, 1.0f);
    KEEL_REQUIRE(rig.host->process(kMax, 2 * kMax) == processor::ProcessStatus::Continue);
    editor.poll();
    KEEL_CHECK_EQ(editor.family->selected(), std::size_t{1});
    KEEL_CHECK_EQ(recorder.count(rig.family, params::EditSource::Host), std::size_t{1});
    rig.bridge().removeListener(&recorder);
}
