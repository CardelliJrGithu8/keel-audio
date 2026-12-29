// The poly synth's editor against its history: a modulation edit is one step that really goes back,
// which is the case the surface's own shape makes easy to get wrong, because the surface writes the
// live matrix at once and only publishes the plan when it is committed.

#include <keel/examples/poly_synth.hpp>
#include <keel/examples/poly_synth_editor.hpp>
#include <keel/processor/history.hpp>
#include <keel/processor/instance.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/text/font.hpp>

#include <cstdio>
#include <memory>
#include <set>
#include <string>

using namespace keel;
using namespace keel::ui;

namespace {

struct Rig {
    base::NonRealtime nrt;
    processor::HostLink link;
    std::unique_ptr<text::FontLibrary> fonts;
    std::unique_ptr<processor::Instance> instance;
    std::unique_ptr<Editor> editor;

    Rig() {
        auto f = text::FontLibrary::create(nrt);
        if (f.ok()) {
            fonts = std::move(f.value());
        }
        instance = processor::Instance::create<examples::PolySynth>(nrt, link);
        processor::Configure configure;
        configure.sampleRate = 48000.0;
        configure.maxFrames = 256;
        configure.nrt = &nrt;
        static_cast<void>(instance->configure(configure));
        static_cast<void>(instance->activate()); // the matrix has no commit hook until it runs
        if (fonts != nullptr) {
            editor = makeEditor<examples::PolySynthEditor>(nrt, *instance, *fonts);
        }
    }
    [[nodiscard]] examples::PolySynthEditor& synthEditor() { return static_cast<examples::PolySynthEditor&>(*editor); }
    [[nodiscard]] std::size_t connections() const {
        return instance->modelAs<examples::PolySynth>()->matrix().connections().size();
    }
};

} // namespace

KEEL_TEST(poly_synth_editor_undoes_a_modulation_edit) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    KEEL_REQUIRE(rig.editor != nullptr);
    MatrixPanel* panel = rig.synthEditor().matrixPanel();
    KEEL_REQUIRE(panel != nullptr);
    processor::History& history = rig.editor->history();
    KEEL_REQUIRE(rig.synthEditor().historyBar() != nullptr);

    const std::size_t before = rig.connections();
    KEEL_REQUIRE(before > 0); // the synth ships with a matrix of its own

    // Remove a connection through the panel, the way the button does.
    panel->connectionList().selectFromUser(0);
    panel->removeSelected();
    KEEL_CHECK_EQ(rig.connections(), before - 1);

    // That is one step, and it really goes back: the bracket has to be opened before the surface
    // is written, because the surface writes the live matrix at once.
    KEEL_REQUIRE(history.canUndo());
    KEEL_CHECK(history.undoKind() == processor::History::StepKind::State);
    KEEL_CHECK(history.undoLabel() == "Removed");
    KEEL_CHECK(history.undo());
    KEEL_CHECK_EQ(rig.connections(), before);

    KEEL_CHECK(history.redo());
    KEEL_CHECK_EQ(rig.connections(), before - 1);

    // The bar follows without anyone asking it to.
    KEEL_CHECK(rig.synthEditor().historyBar()->undoButton().enabled());
    KEEL_CHECK(rig.synthEditor().historyBar()->undoButton().tooltip() == "Undo Removed");
}

KEEL_TEST(poly_synth_editor_says_something_about_everything_it_shows) {
    // What a screen reader gets from the one editor Keel ships. It is a product test rather than a
    // framework one on purpose: the framework can only offer a way to name things, and whether a
    // product used it is exactly what goes wrong quietly.
    Rig rig;
    KEEL_REQUIRE(rig.editor != nullptr);
    rig.editor->scene().setSize({980.0f, 620.0f});
    rig.editor->scene().layoutIfNeeded();
    SemanticTree tree;
    rig.editor->scene().semantics(tree);
    KEEL_REQUIRE(tree.nodes.size() > 40);

    std::set<std::string> names;
    int groups = 0;
    int ranges = 0;
    for (const SemanticNode& node : tree.nodes) {
        // Everything a reader can land on says what it is. A control's own text is exempt: it is
        // marked presentational precisely so the reader does not stop on it twice.
        if (!node.presentational) {
            KEEL_CHECK_FALSE(node.name.empty());
        }
        // And nothing is named after a developer's lookup key. These are the ids this editor and
        // the panels it builds actually use; reading one aloud is the defect this guards.
        KEEL_CHECK(node.name != "editor");
        KEEL_CHECK(node.name != "output");
        KEEL_CHECK(node.name != "matrix-panel");
        KEEL_CHECK(node.name != "matrix-sources");
        KEEL_CHECK(node.name != "matrix-destinations");
        KEEL_CHECK(node.name != "matrix-connections");
        if (node.role == SemanticRole::Panel) {
            ++groups;
            // Two groups with the same name is how a reader loses somebody.
            KEEL_CHECK(names.insert(node.name).second);
        }
        if (node.role == SemanticRole::Slider || node.role == SemanticRole::Knob) {
            ++ranges;
            // The number a platform reports is the number the person is shown: a filter at three
            // kilohertz reads 3000 out of 20 to 20000, not 0.5 out of 0 to 1.
            KEEL_CHECK(node.hasRange);
            KEEL_CHECK(node.maximum > node.minimum);
            KEEL_CHECK(node.current >= node.minimum && node.current <= node.maximum);
            KEEL_CHECK_FALSE(node.value.empty());
        }
    }
    // The parameter groups the table declares, plus the metering panel beside them.
    KEEL_CHECK(groups >= 4);
    KEEL_CHECK(ranges >= 8);

    // The one that would have read "0.5": the filter's cutoff, in hertz.
    bool sawCutoff = false;
    for (const SemanticNode& node : tree.nodes) {
        // The control, not the label beside it that repeats its title.
        if (node.name == "Cutoff" && (node.role == SemanticRole::Knob || node.role == SemanticRole::Slider)) {
            sawCutoff = true;
            KEEL_CHECK(node.maximum > 1000.0f);
            KEEL_CHECK(node.current > 1.0f);
            KEEL_CHECK(node.value.find("Hz") != std::string::npos);
        }
    }
    KEEL_CHECK(sawCutoff);
}

// A host asks an editor how big it wants to be ONCE, and then has to honour it or refuse it. This
// editor asked Live for 1592x1606 device pixels on 2026-09-18 - taller than the screen it was asked
// on, and taller than a 1440p screen at 200 % - which a host can only refuse, clip or scroll. That
// was recorded in docs/hosts/README.md as an open item and then sat on the owner's page as a
// question for THEM, when the number was already measured and in the repository.
//
// So the size is a gate now, in the units the editor works in. The budget is a screen this has to
// fit: 1280x800 logical is the smallest in use here, and a host's own chrome - title bar, frame,
// the plug-in header some hosts add - takes a slice of it before the editor gets any. 1180x700
// leaves that slice. A REFLOW editor's preferred size is its minimum, so failing here means the
// window cannot be shown whole on that screen at any size.
KEEL_TEST(poly_synth_editor_fits_a_screen_it_will_be_opened_on) {
    Rig rig;
    KEEL_REQUIRE(rig.editor != nullptr);
    const Size preferred = rig.editor->preferredSize();
    // Printed, not just asserted: the next person to change the layout wants the number, and a
    // verdict alone would make them re-derive it. The breakdown too, because "it is 100 px too tall"
    // without saying which row owns the height is a measurement that still needs the measuring done.
    std::printf("    poly synth editor preferred size: %.0f x %.0f logical px\n", preferred.width, preferred.height);
    Scene& sized = rig.editor->scene();
    sized.setSize(preferred);
    sized.layoutIfNeeded();
    const Element& panel = sized.root().child(0);
    for (std::size_t i = 0; i < panel.childCount(); ++i) {
        const Element& c = panel.child(i);
        std::printf("      row %zu '%s': %.0f x %.0f\n", i, c.id().empty() ? "-" : std::string(c.id()).c_str(),
                    c.bounds().width, c.bounds().height);
    }
    KEEL_CHECK(preferred.width <= 1180.0f);
    KEEL_CHECK(preferred.height <= 700.0f);

    // AND THE FLOOR MUST BE BELOW THE PREFERRED SIZE, which is the check that actually protects a
    // small screen. A SizePolicy axis left at zero takes the preferred size as its minimum, so an
    // editor with no declared floor gives a host exactly one legal size: fine until the layout grows
    // past the screen, at which point the host can only refuse, clip or scroll. Lowering the
    // preferred size - what this editor needed today - moves that day further off rather than
    // removing it. High Wired Nerves' correction, and their test has this as a separate assertion for
    // the same reason (2026-09-21).
    const SizePolicy& policy = rig.editor->sizePolicy();
    std::printf("      floor: %.0f x %.0f logical px\n", policy.minimum.width, policy.minimum.height);
    KEEL_CHECK(policy.minimum.width > 0.0f && policy.minimum.width < preferred.width);
    KEEL_CHECK(policy.minimum.height > 0.0f && policy.minimum.height < preferred.height);
}

// AN EDITOR THAT NEVER STOPS ANIMATING REPAINTS A HOST'S WINDOW FOR EVER.
//
// `win32_window.cpp` re-invalidates the window at the end of every paint while `Scene::animating()`
// is true, which is what makes a tween or a decaying meter move. The cost of that is invisible until
// something animates PERMANENTLY: then a full repaint happens every frame, for as long as the editor
// is open, whether or not a pixel changed. A Moment In Time shipped exactly that to the owner - two
// zero-sized elements left animating to get a periodic callback, because `Editor::poll()` is not
// virtual and they had not found `onPoll()`, which is - and it burned CPU in the owner's DAW with
// nothing to show for it.
//
// The distinction the check has to make is theirs, and it is the reason this is not simply
// "nothing animates": transient animation is correct. The scene must SETTLE. So it is driven until
// it stops and fails on a budget, and the fault injection below proves the budget can be reached.
KEEL_TEST(poly_synth_editor_scene_settles_and_stops_repainting) {
    Rig rig;
    KEEL_REQUIRE(rig.editor != nullptr);
    Scene& scene = rig.editor->scene();
    scene.setSize(rig.editor->preferredSize());
    scene.layoutIfNeeded();
    rig.editor->poll();

    constexpr int kBudget = 600; // 10 s at 60 Hz: far longer than any settling this editor does
    const auto driveUntilSettled = [&](double from) {
        double clock = from;
        for (int frame = 0; frame < kBudget; ++frame) {
            clock += 1.0 / 60.0;
            static_cast<void>(scene.frame(clock));
            if (!scene.animating()) {
                return frame + 1;
            }
        }
        return kBudget + 1;
    };
    const int frames = driveUntilSettled(0.0);
    std::printf("    the scene settled after %d frames\n", frames);
    KEEL_CHECK(frames <= kBudget);

    // Injected: one element that animates and never stops - the shape of the defect. Without this
    // the check above would pass on an editor that had never animated at all, which proves nothing.
    class ForeverAnimating final : public Element {
    public:
        void tick(double, double) override {} // stays in the scene's animating set for ever
    };
    ForeverAnimating& stuck = scene.root().emplace<ForeverAnimating>();
    stuck.setAnimating(true);
    KEEL_CHECK(driveUntilSettled(100.0) > kBudget);
}

KEEL_TEST(poly_synth_editor_reflows_when_its_window_grows) {
    // The synth's editor declares Reflow: a larger window is room its layout uses, not a margin.
    Rig rig;
    KEEL_REQUIRE(rig.editor != nullptr);
    KEEL_CHECK(rig.editor->sizePolicy().resizing == Resizing::Reflow);
    const Size preferred = rig.editor->preferredSize();
    MatrixPanel* matrix = rig.synthEditor().matrixPanel();
    KEEL_REQUIRE(matrix != nullptr);
    Scene& scene = rig.editor->scene();
    scene.setSize(preferred);
    scene.layoutIfNeeded();
    const float narrow = matrix->bounds().width;
    scene.setSize({preferred.width * 1.5f, preferred.height * 1.25f});
    scene.layoutIfNeeded();
    // The editor's panel fills the window, and the matrix spans the extra width.
    const Element& panel = scene.root().child(0);
    KEEL_CHECK_NEAR(panel.bounds().width, preferred.width * 1.5f, 1.0f);
    KEEL_CHECK_NEAR(panel.bounds().height, preferred.height * 1.25f, 1.0f);
    KEEL_CHECK(matrix->bounds().width > narrow + preferred.width * 0.45f);
}

KEEL_TEST(poly_synth_editor_turns_to_high_contrast_while_windows_asks) {
    // The synth marks its high-contrast dark (docs/VISUAL_SYSTEM.md §15): while the system asks for
    // high contrast it is on, and when it stops asking, Dark is on again.
    Rig rig;
    KEEL_REQUIRE(rig.editor != nullptr);
    Appearance& appearance = rig.editor->appearance();
    // Dark, Light, the seventeen designed visual systems and high contrast (§16).
    KEEL_REQUIRE_EQ(appearance.choices().size(), std::size_t{20});
    const std::size_t contrast = appearance.choices().size() - 1;
    KEEL_CHECK(appearance.choices()[contrast].id == "high-contrast");
    KEEL_CHECK(appearance.choices()[contrast].highContrast);
    for (std::size_t i = 0; i < contrast; ++i) {
        KEEL_CHECK(!appearance.choices()[i].highContrast);
    }
    KEEL_CHECK(appearance.choices()[1].id == "light");
    KEEL_CHECK(appearance.choices()[2].id == "studio" && appearance.choices()[contrast - 1].id == "surreal");
    SystemPreferences asked;
    asked.highContrast = true;
    rig.editor->scene().setSystemPreferences(asked);
    KEEL_CHECK_EQ(appearance.current(), contrast);
    rig.editor->scene().setSystemPreferences(SystemPreferences{});
    KEEL_CHECK_EQ(appearance.current(), std::size_t{0});
}

KEEL_TEST(poly_synth_editor_keeps_its_preset_bar_whole_in_every_appearance) {
    // The visual systems set wider type than Keel's dark: Spectral Scrambler's bar folded to Hidden in all
    // seventeen at its fixed width, losing KEEP and the banks with no "..." to find them (2026-10-07). This
    // editor reflows, so at its preferred size - measured in each appearance, as a window opened in it
    // would be - the bar keeps every action in reach: never Hidden. At the floor, 640 x 420, it folds to
    // Hidden in every appearance, Keel's dark included, as it was built to when a header has no more
    // room (PresetBar::Fold); that is printed, not held.
    Rig rig;
    KEEL_REQUIRE(rig.editor != nullptr);
    Appearance& appearance = rig.editor->appearance();
    PresetBar* bar = rig.synthEditor().presetBar();
    KEEL_REQUIRE(bar != nullptr);
    KEEL_REQUIRE_EQ(appearance.choices().size(), std::size_t{20});
    Scene& scene = rig.editor->scene();
    const Size floor = rig.editor->sizePolicy().minimum;
    int whole = 0;
    for (std::size_t i = 0; i < appearance.choices().size(); ++i) {
        KEEL_REQUIRE(appearance.choose(i));
        const Size preferred = rig.editor->preferredSize();
        scene.setSize(preferred);
        scene.layoutIfNeeded();
        const PresetBar::Fold opened = bar->fold();
        scene.setSize(floor);
        scene.layoutIfNeeded();
        const PresetBar::Fold smallest = bar->fold();
        const auto named = [](PresetBar::Fold f) { return f == PresetBar::Fold::None ? "every button" : f == PresetBar::Fold::Menu ? "\"...\"" : "HIDDEN"; };
        std::printf("    %-18s %4.0f x %-4.0f %-13s  at the floor: %s\n", appearance.choices()[i].name.c_str(), static_cast<double>(preferred.width),
                    static_cast<double>(preferred.height), named(opened), named(smallest));
        KEEL_CHECK(opened != PresetBar::Fold::Hidden);
        whole += opened != PresetBar::Fold::Hidden ? 1 : 0;
    }
    KEEL_CHECK_EQ(whole, 20);
}
