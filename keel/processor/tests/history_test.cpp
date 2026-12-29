// Undo and redo: a knob's drag collapses into one step, a broad change is bracketed and kept as
// the state before and after, what the host does is not the person's to undo, undoing goes back
// out through the bridge so the host hears it, and a new step throws away the future that was
// undone.

#include <keel/processor/history.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace keel;
using namespace keel::processor;
using keel::processor::testing::GainModel;
using keel::processor::testing::Host;

namespace {

constexpr double kRate = 48000.0;
constexpr Frames kMax = 64;

struct Rig {
    base::NonRealtime nrt;
    HostLink link;
    Host host;
    std::uint32_t gain = 0;

    Rig() : host(nrt, Instance::create<GainModel>(nrt, link)) {
        static_cast<void>(host.configure(kRate, kMax));
        gain = host.instance().parameters().indexOf(GainModel::kGainId).value_or(0);
    }
    [[nodiscard]] Instance& instance() noexcept { return host.instance(); }
    [[nodiscard]] ControlBridge& bridge() noexcept { return host.instance().bridge(); }
    [[nodiscard]] float value() noexcept { return host.instance().values().get(gain); }
};

[[nodiscard]] bool near(float a, float b) { return std::fabs(a - b) < 1e-6f; }

/// A product holding a recorded take, as A Moment In Time's Record button will: the take is written
/// for a project and a duplicate and never for an undo snapshot, and a load whose tree carries none
/// keeps the take it holds. It counts the times it was asked to write the take.
class TakeModel : public GainModel {
public:
    [[nodiscard]] static const Spec& spec() {
        static const Spec kSpec = [] {
            Spec s = GainModel::spec();
            s.id = "org.keel.testing.take-gain";
            return s;
        }();
        return kSpec;
    }
    void save(state::Tree& tree, StateContext context) const {
        GainModel::save(tree, context);
        if (context == StateContext::Project || context == StateContext::Duplicate) {
            tree.set("take", take);
            ++takeWrites;
        }
    }
    [[nodiscard]] base::Status load(const state::Tree& tree, StateContext context) {
        KEEL_TRY(GainModel::load(tree, context));
        if (tree.has("take")) {
            take = tree.get<std::string>("take", std::string());
        }
        return base::Status::success();
    }

    std::string take;
    mutable int takeWrites = 0;
};

} // namespace

KEEL_TEST(processor_history_collapses_a_gesture_into_one_step) {
    Rig rig;
    History history(rig.instance());
    int notices = 0;
    const processor::History::Observer watching = history.addObserver([&] { ++notices; });
    const float start = rig.value();
    KEEL_CHECK_FALSE(history.canUndo());
    KEEL_CHECK_FALSE(history.canRedo());
    KEEL_CHECK(history.undoLabel().empty());

    // A knob dragged across the screen: one gesture, many values, one step, named after the
    // parameter it moved.
    rig.bridge().beginGesture(rig.gain);
    rig.bridge().set(rig.gain, 0.2f);
    rig.bridge().set(rig.gain, 0.4f);
    rig.bridge().set(rig.gain, 0.6f);
    rig.bridge().endGesture(rig.gain);
    KEEL_CHECK_EQ(history.undoDepth(), std::size_t{1});
    KEEL_CHECK(history.undoLabel() == rig.instance().parameters().at(rig.gain).name);
    KEEL_CHECK(history.undoKind() == History::StepKind::Parameter);
    KEEL_CHECK(notices > 0);

    // Undoing goes back to where the drag started, not to the value before its last step.
    KEEL_CHECK(history.undo());
    KEEL_CHECK(near(rig.value(), start));
    KEEL_CHECK_FALSE(history.canUndo());
    KEEL_CHECK(history.canRedo());
    KEEL_CHECK(history.redoLabel() == rig.instance().parameters().at(rig.gain).name);

    // Redoing puts back where the drag ended.
    KEEL_CHECK(history.redo());
    KEEL_CHECK(near(rig.value(), 0.6f));
    KEEL_CHECK(history.canUndo());
    KEEL_CHECK_FALSE(history.canRedo());

    // A second drag is a second step, even on the same parameter.
    rig.bridge().beginGesture(rig.gain);
    rig.bridge().set(rig.gain, 0.9f);
    rig.bridge().endGesture(rig.gain);
    KEEL_CHECK_EQ(history.undoDepth(), std::size_t{2});
    history.removeObserver(watching); // and a watcher that leaves is not called again
    KEEL_CHECK(history.undo());
    KEEL_CHECK(near(rig.value(), 0.6f));
    KEEL_CHECK(history.undo());
    KEEL_CHECK(near(rig.value(), start));
    KEEL_CHECK_FALSE(history.undo());

    // A change with no gesture around it is a step of its own; two in a row are two steps.
    rig.bridge().set(rig.gain, 0.3f);
    rig.bridge().set(rig.gain, 0.35f);
    KEEL_CHECK_EQ(history.undoDepth(), std::size_t{2});

    // Setting a parameter to what it already holds records nothing.
    const std::size_t depth = history.undoDepth();
    rig.bridge().set(rig.gain, 0.35f);
    KEEL_CHECK_EQ(history.undoDepth(), depth);
}

KEEL_TEST(processor_history_leaves_the_host_and_presets_alone) {
    Rig rig;
    History history(rig.instance());

    // Automation is the host's business: it changes the value and records nothing.
    rig.bridge().setFromHost(rig.gain, 1.25f);
    static_cast<void>(rig.bridge().poll());
    KEEL_CHECK_FALSE(history.canUndo());

    // A value the person set is recorded, and the shadow is right even though the host moved it
    // in between: undoing goes back to what the host had left, not to what the person last saw.
    rig.bridge().set(rig.gain, 0.5f);
    KEEL_CHECK_EQ(history.undoDepth(), std::size_t{1});
    KEEL_CHECK(history.undo());
    KEEL_CHECK(near(rig.value(), 1.25f));

    // Recording can be switched off for something the person did not ask for.
    history.clear();
    history.setRecording(false);
    rig.bridge().set(rig.gain, 0.75f);
    KEEL_CHECK_FALSE(history.canUndo());
    history.setRecording(true);
    rig.bridge().set(rig.gain, 0.8f);
    KEEL_CHECK(history.canUndo());
}

KEEL_TEST(processor_history_brackets_a_broad_change_as_one_step) {
    Rig rig;
    History history(rig.instance());
    rig.bridge().set(rig.gain, 0.5f);
    KEEL_CHECK_EQ(history.undoDepth(), std::size_t{1});

    // Whatever happens inside a bracket is one step, however many parameters it moved.
    {
        History::Edit edit = history.edit("Load preset");
        KEEL_CHECK(edit.active());
        KEEL_CHECK(history.editing());
        rig.bridge().set(rig.gain, 1.5f);
        rig.bridge().set(rig.gain, 1.75f);
        KEEL_CHECK_EQ(history.undoDepth(), std::size_t{1}); // nothing recorded yet
        KEEL_CHECK(edit.commit());
    }
    KEEL_CHECK_FALSE(history.editing());
    KEEL_CHECK_EQ(history.undoDepth(), std::size_t{2});
    KEEL_CHECK(history.undoLabel() == "Load preset");
    KEEL_CHECK(history.undoKind() == History::StepKind::State);

    // Undoing restores the state as it was when the bracket was made.
    KEEL_CHECK(history.undo());
    KEEL_CHECK(near(rig.value(), 0.5f));
    KEEL_CHECK(history.redo());
    KEEL_CHECK(near(rig.value(), 1.75f));

    // A bracket dropped without committing records nothing, so a cancelled dialog costs nothing.
    {
        History::Edit edit = history.edit("Abandoned");
        rig.bridge().set(rig.gain, 0.1f);
    }
    KEEL_CHECK_EQ(history.undoDepth(), std::size_t{2});

    // A bracket that changed nothing records nothing either.
    {
        History::Edit edit = history.edit("Nothing happened");
        KEEL_CHECK_FALSE(edit.commit());
    }
    KEEL_CHECK_EQ(history.undoDepth(), std::size_t{2});
}

KEEL_TEST(processor_history_forgets_the_future_and_keeps_to_its_limit) {
    Rig rig;
    History history(rig.instance(), 3);
    KEEL_CHECK_EQ(history.limit(), std::size_t{3});

    for (int i = 1; i <= 5; ++i) {
        rig.bridge().set(rig.gain, static_cast<float>(i) * 0.1f);
    }
    // Only the newest three survive; the oldest fall off the bottom.
    KEEL_CHECK_EQ(history.undoDepth(), std::size_t{3});
    KEEL_CHECK(history.undo());
    KEEL_CHECK(history.undo());
    KEEL_CHECK(history.undo());
    KEEL_CHECK_FALSE(history.undo());
    KEEL_CHECK(near(rig.value(), 0.2f)); // as far back as three steps reach
    KEEL_CHECK_EQ(history.redoDepth(), std::size_t{3});

    // A new step throws away the future that had been undone.
    KEEL_CHECK(history.redo());
    KEEL_CHECK_EQ(history.redoDepth(), std::size_t{2});
    rig.bridge().set(rig.gain, 0.9f);
    KEEL_CHECK_EQ(history.redoDepth(), std::size_t{0});
    KEEL_CHECK_FALSE(history.canRedo());

    // Clearing forgets both directions, which is what a host loading a session asks for.
    history.clear();
    KEEL_CHECK_FALSE(history.canUndo());
    KEEL_CHECK_FALSE(history.canRedo());
    KEEL_CHECK(history.undoLabel().empty());
    KEEL_CHECK(history.redoLabel().empty());
}

// A state step is kept in StateContext::Undo, so what a person cannot undo stays out of it: a take
// recorded after a preset load survives undoing the load, the stack never holds a copy of it, and
// the window keeps the size it has now (A Moment In Time, 2026-09-23).
KEEL_TEST(processor_history_snapshots_leave_out_what_the_person_cannot_undo) {
    base::NonRealtime nrt;
    HostLink link;
    Host host(nrt, Instance::create<TakeModel>(nrt, link));
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    Instance& instance = host.instance();
    TakeModel* model = instance.modelAs<TakeModel>();
    KEEL_REQUIRE(model != nullptr);
    const std::uint32_t gain = instance.parameters().indexOf(GainModel::kGainId).value_or(0);
    History history(instance);
    model->take = "the first take";
    instance.setEditorState({840.0f, 520.0f, 1.0f});

    {
        History::Edit edit = history.edit("Load preset");
        instance.bridge().set(gain, 1.5f);
        KEEL_REQUIRE(edit.commit());
    }
    model->take = "a take recorded after the load"; // recording is not an edit
    instance.setEditorState({1200.0f, 700.0f, 1.25f});
    KEEL_REQUIRE(history.undo());

    std::printf("  after the undo: gain %.2f, take \"%s\", window %.0f x %.0f, take written %d times, model loaded as %s\n",
                static_cast<double>(instance.values().get(gain)), model->take.c_str(),
                static_cast<double>(instance.editorState().width), static_cast<double>(instance.editorState().height),
                model->takeWrites, toString(model->loadedContext()));
    KEEL_CHECK(!near(instance.values().get(gain), 1.5f)); // the sound went back
    KEEL_CHECK(model->take == "a take recorded after the load");
    KEEL_CHECK_EQ(model->takeWrites, 0);
    KEEL_CHECK(model->loadedContext() == StateContext::Undo);
    KEEL_CHECK_EQ(instance.editorState().width, 1200.0f);
    KEEL_CHECK_EQ(instance.editorState().height, 700.0f);

    // Redo is the same load the other way.
    KEEL_REQUIRE(history.redo());
    KEEL_CHECK(near(instance.values().get(gain), 1.5f));
    KEEL_CHECK(model->take == "a take recorded after the load");
    KEEL_CHECK_EQ(model->takeWrites, 0);

    // A project still carries the take.
    state::Tree project;
    instance.save(project, StateContext::Project);
    KEEL_REQUIRE(project.findChild("gain") != nullptr);
    KEEL_CHECK(project.findChild("gain")->get<std::string>("take", std::string()) == "a take recorded after the load");
}

// A state step takes back what it changed and nothing else. A host that bypassed the plug-in after a
// preset load, or automated a value the load did not touch, keeps what it set when the load is undone:
// before 2026-09-23 the undo put every value of the snapshot back and un-bypassed the plug-in, the
// fault a preset load had had that morning, reached another way (found by review).
KEEL_TEST(processor_history_takes_back_only_what_a_step_changed) {
    Rig rig;
    History history(rig.instance());
    const std::uint32_t bypass = rig.instance().bypassParameter();
    const std::uint32_t mute = rig.instance().parameters().indexOf(GainModel::kMuteId).value_or(0);
    KEEL_REQUIRE(mute != rig.gain && mute != bypass);
    const float gainBefore = rig.value();
    {
        History::Edit edit = history.edit("Load preset");
        rig.bridge().set(rig.gain, 1.5f);
        KEEL_REQUIRE(edit.commit());
    }
    rig.bridge().setFromHost(bypass, 1.0f);
    rig.bridge().setFromHost(mute, 1.0f);
    static_cast<void>(rig.bridge().poll());
    KEEL_REQUIRE(history.undo());
    const auto print = [&](const char* when) {
        std::printf("  %s: gain %.2f, bypass %.0f, mute %.0f\n", when, static_cast<double>(rig.value()),
                    static_cast<double>(rig.instance().values().get(bypass)), static_cast<double>(rig.instance().values().get(mute)));
    };
    print("after the undo");
    KEEL_CHECK(near(rig.value(), gainBefore));                     // the step's change went back
    KEEL_CHECK_EQ(rig.instance().values().get(bypass), 1.0f);      // the host's bypass stayed
    KEEL_CHECK_EQ(rig.instance().values().get(mute), 1.0f);        // and so did its automation
    KEEL_REQUIRE(history.redo());
    print("after the redo");
    KEEL_CHECK(near(rig.value(), 1.5f));
    KEEL_CHECK_EQ(rig.instance().values().get(bypass), 1.0f);
    KEEL_CHECK_EQ(rig.instance().values().get(mute), 1.0f);

    // A step that does change the bypass takes it back like anything else it changed.
    {
        History::Edit edit = history.edit("Reset");
        rig.bridge().set(bypass, 0.0f);
        KEEL_REQUIRE(edit.commit());
    }
    KEEL_REQUIRE(history.undo());
    KEEL_CHECK_EQ(rig.instance().values().get(bypass), 1.0f);
}

KEEL_TEST(processor_history_tells_the_host_what_it_undid) {
    Rig rig;
    History history(rig.instance());
    rig.bridge().beginGesture(rig.gain);
    rig.bridge().set(rig.gain, 0.6f);
    rig.bridge().endGesture(rig.gain);

    // Drain what the person's own edit queued, so what follows is the undo's alone.
    std::vector<params::EditEvent> events;
    static_cast<void>(rig.bridge().drainEdits([&](const params::EditEvent& e) { events.push_back(e); }));
    KEEL_CHECK(!events.empty());
    events.clear();

    KEEL_CHECK(history.undo());
    static_cast<void>(rig.bridge().drainEdits([&](const params::EditEvent& e) { events.push_back(e); }));
    KEEL_REQUIRE(!events.empty());
    bool sawValue = false;
    for (const params::EditEvent& e : events) {
        sawValue = sawValue || (e.kind == params::EditEvent::Kind::Value && e.param == rig.gain);
    }
    KEEL_CHECK(sawValue); // the host is told, exactly as it is told about a knob

    // And the state is dirty afterwards, because it no longer matches what was saved.
    KEEL_CHECK(rig.bridge().dirty());
}
