// The modulation matrix panel: the lists mirror the surface, connecting the selected source to
// the selected destination adds a committed connection, the selected connection's depth, polarity,
// curve and enabled state edit and commit, removal by button and by key, and the poly synth's
// editor pattern (a surface over a matrix with a commit hook).

#include <keel/mod/matrix.hpp>
#include <keel/mod/surface.hpp>
#include <keel/params/table.hpp>
#include <keel/processor/history.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/bind/matrix_panel.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/text/font.hpp>

#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace keel;
using namespace keel::ui;

namespace {

const params::Table& table() {
    static const params::Table kTable = [] {
        params::Table::Builder builder;
        builder.group("Filter");
        builder.add(params::Spec{.id = params::Id::of("panel.cutoff"),
                                 .name = "Cutoff",
                                 .shortName = "Cut",
                                 .unit = "Hz",
                                 .mapping = params::Mapping::linear(20.0f, 20000.0f),
                                 .defaultPlain = 1000.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable | params::Modulatable});
        builder.add(params::Spec{.id = params::Id::of("panel.resonance"),
                                 .name = "Resonance",
                                 .shortName = "Res",
                                 .unit = "",
                                 .mapping = params::Mapping::linear(0.0f, 1.0f),
                                 .defaultPlain = 0.5f,
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable});
        builder.group("Output");
        builder.add(params::Spec{.id = params::Id::of("panel.gain"),
                                 .name = "Gain",
                                 .shortName = "Gain",
                                 .unit = "dB",
                                 .mapping = params::Mapping::linear(-60.0f, 12.0f),
                                 .defaultPlain = 0.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable | params::Modulatable});
        return builder.build();
    }();
    return kTable;
}

struct Rig {
    base::NonRealtime nrt;
    std::unique_ptr<text::FontLibrary> fonts;
    Scene scene;
    mod::Matrix matrix;
    std::uint32_t commits = 0;
    std::optional<mod::MatrixSurface> surface;

    explicit Rig(bool withMseg = false) {
        auto created = text::FontLibrary::create(nrt);
        if (created.ok()) {
            fonts = std::move(created.value());
            scene.setFonts(fonts.get());
        }
        scene.setSize({700.0f, 400.0f});
        static_cast<void>(matrix.addSource(mod::SourceSpec::lfo("LFO", mod::LfoShape::Sine, 1.0f)));
        static_cast<void>(matrix.addSource(mod::SourceSpec::envelope("Env", 0.01f, 0.1f, 0.5f, 0.2f)));
        if (withMseg) {
            static_cast<void>(matrix.addSource(mod::SourceSpec::mseg("Shape", {{0.0f, 0.0f}, {0.1f, 1.0f}, {0.3f, 0.0f}})));
        }
        surface.emplace(matrix, table(), [this]() -> base::Status {
            ++commits;
            return base::Status::success();
        });
    }
};

KeyEvent key(Key k) {
    KeyEvent e;
    e.kind = KeyKind::Down;
    e.key = k;
    return e;
}

} // namespace

// The depth slider fills from its middle, because depth runs -1..+1: zero depth shows no fill, a
// negative depth fills left of the middle and a positive one right of it. Before 2026-09-24 it
// filled from the left end, so zero depth painted a half-full accent bar that looked like a positive
// depth, and -100 % painted nothing, which looked like no modulation at all.
KEEL_TEST(ui_matrix_panel_depth_fills_from_zero_depth) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    MatrixPanel& panel = rig.scene.root().emplace<MatrixPanel>(*rig.surface);
    rig.scene.layoutIfNeeded();
    Slider& depth = panel.depthSlider();
    const Color accent = rig.scene.theme().color(theme::kColorAccent);
    const Color muted = rig.scene.theme().color(theme::kColorTextMuted);
    // The track in scene coordinates: the slider's bounds inset by the thumb's radius at each end.
    const Rect box = depth.sceneBounds();
    const float trackLeft = box.x + Slider::kThumbRadius;
    const float trackWidth = box.width - 2.0f * Slider::kThumbRadius;
    struct Fill {
        bool found = false;
        float from = 0.0f; ///< fractions of the track
        float to = 0.0f;
    };
    // The one rounded rectangle filled in `colour` inside the slider, as fractions of the track.
    const auto fillIn = [&](Color colour) {
        DisplayList list;
        static_cast<void>(rig.scene.paint(list));
        Fill fill;
        for (const Command& c : list.commands()) {
            if (c.kind != CommandKind::FillRoundedRect || !(list.paints()[c.paint].color == colour)) {
                continue;
            }
            const Rect r = list.roundedRects()[c.geometry].rect;
            const Transform& t = list.transforms()[c.transform];
            const Point a = t.apply({r.x, r.y});
            const Point b = t.apply({r.right(), r.bottom()});
            if (!box.contains({(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f})) {
                continue;
            }
            KEEL_CHECK(!fill.found); // one fill, never two
            fill.found = true;
            fill.from = (a.x - trackLeft) / trackWidth;
            fill.to = (b.x - trackLeft) / trackWidth;
        }
        return fill;
    };

    // A connection, selected, so the slider is enabled and fills in the accent colour.
    panel.sourceList().selectFromUser(0);
    panel.destinationList().selectFromUser(1);
    panel.connectButton().activate();
    KEEL_REQUIRE(panel.selectedConnection().has_value());
    KEEL_REQUIRE(depth.enabled());
    struct Case {
        float depth;
        bool filled;
        float from;
        float to;
    };
    for (const Case c : {Case{0.5f, true, 0.5f, 0.75f}, Case{0.0f, false, 0.0f, 0.0f}, Case{-0.5f, true, 0.25f, 0.5f},
                         Case{-1.0f, true, 0.0f, 0.5f}, Case{1.0f, true, 0.5f, 1.0f}}) {
        depth.setValueFromUser((c.depth + 1.0f) * 0.5f);
        KEEL_CHECK_NEAR(rig.matrix.connections()[0].depth, c.depth, 1e-6f);
        const Fill fill = fillIn(accent);
        std::printf("depth %+.2f: %s %.3f..%.3f of the track\n", static_cast<double>(c.depth), fill.found ? "fill" : "no fill",
                    static_cast<double>(fill.from), static_cast<double>(fill.to));
        KEEL_CHECK_EQ(fill.found, c.filled);
        if (fill.found && c.filled) {
            KEEL_CHECK_NEAR(fill.from, c.from, 1e-3f);
            KEEL_CHECK_NEAR(fill.to, c.to, 1e-3f);
        }
    }
    // What the origin does not change: the double-click default is still +50 %.
    KEEL_CHECK_NEAR(depth.defaultValue(), 0.75f, 1e-6f);
    KEEL_CHECK_NEAR(depth.origin(), 0.5f, 1e-6f);

    // Nothing selected: the slider is disabled, shows +50 % and fills that in the muted colour, from
    // the middle.
    panel.removeButton().activate();
    KEEL_REQUIRE(!depth.enabled());
    KEEL_CHECK(!fillIn(accent).found);
    const Fill disabled = fillIn(muted);
    std::printf("disabled: %s %.3f..%.3f of the track\n", disabled.found ? "fill" : "no fill", static_cast<double>(disabled.from),
                static_cast<double>(disabled.to));
    KEEL_CHECK(disabled.found);
    KEEL_CHECK_NEAR(disabled.from, 0.5f, 1e-3f);
    KEEL_CHECK_NEAR(disabled.to, 0.75f, 1e-3f);
}

KEEL_TEST(ui_matrix_panel_connects_edits_and_removes) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    MatrixPanel& panel = rig.scene.root().emplace<MatrixPanel>(*rig.surface);
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(panel.bounds().width > 400.0f);
    KEEL_CHECK(panel.sourceList().bounds().width > 100.0f);
    // The lists mirror the surface: two sources, the two Modulatable parameters, no connection.
    KEEL_REQUIRE_EQ(panel.sourceList().rowCount(), std::size_t{2});
    KEEL_CHECK(panel.sourceList().rows()[0].text == "LFO");
    KEEL_CHECK(panel.sourceList().rows()[0].detail == "+/-");   // a global bipolar source
    KEEL_CHECK(panel.sourceList().rows()[1].detail == "voice"); // a per-voice unipolar one
    KEEL_REQUIRE_EQ(panel.destinationList().rowCount(), std::size_t{2});
    KEEL_CHECK(panel.destinationList().rows()[0].text == "Cutoff");
    KEEL_CHECK(panel.destinationList().rows()[0].detail == "Filter");
    KEEL_CHECK(panel.destinationList().rows()[1].text == "Gain");
    KEEL_CHECK_EQ(panel.connectionList().rowCount(), std::size_t{0});
    KEEL_CHECK_FALSE(panel.connectButton().enabled());
    KEEL_CHECK_FALSE(panel.removeButton().enabled());
    KEEL_CHECK_FALSE(panel.depthSlider().enabled());
    // Nothing selected: the button is disabled and the action explains itself, committing nothing.
    panel.connectSelected();
    KEEL_CHECK_EQ(rig.commits, 0u);
    KEEL_CHECK(panel.statusLabel().text() == "Select a source and a destination");

    // Select the LFO and Gain, connect: a committed connection at +50 %, selected and editable.
    panel.sourceList().selectFromUser(0);
    panel.destinationList().selectFromUser(1);
    KEEL_CHECK(panel.connectButton().enabled());
    panel.connectButton().activate();
    KEEL_REQUIRE_EQ(panel.connectionList().rowCount(), std::size_t{1});
    KEEL_CHECK(panel.connectionList().rows()[0].text == "LFO -> Gain");
    KEEL_CHECK(panel.connectionList().rows()[0].detail == "+50 %");
    KEEL_CHECK(panel.selectedConnection() == std::optional<std::uint32_t>{0});
    KEEL_CHECK_EQ(rig.commits, 1u);
    KEEL_CHECK(panel.statusLabel().text() == "Connected");
    KEEL_REQUIRE_EQ(rig.matrix.connections().size(), std::size_t{1});
    KEEL_CHECK_EQ(rig.matrix.connections()[0].source, 0u);
    KEEL_CHECK_EQ(rig.matrix.connections()[0].destination, 2u);
    KEEL_CHECK(panel.depthSlider().enabled());
    KEEL_CHECK_NEAR(panel.depthSlider().value(), 0.75f, 1e-6f);
    KEEL_CHECK(panel.depthSlider().formattedValue() == "+50 %");

    // Depth from the slider (outside a gesture: committed at once), polarity, curve, enabled.
    panel.depthSlider().setValueFromUser(0.25f);
    KEEL_CHECK_NEAR(rig.matrix.connections()[0].depth, -0.5f, 1e-6f);
    KEEL_CHECK_EQ(rig.commits, 2u);
    KEEL_CHECK(panel.connectionList().rows()[0].detail == "-50 %");
    panel.bipolarToggle().activate();
    KEEL_CHECK(rig.matrix.connections()[0].polarity == mod::Polarity::Bipolar);
    KEEL_CHECK_EQ(rig.commits, 3u);
    panel.curveButton().activate();
    KEEL_CHECK(rig.matrix.connections()[0].curve == mod::Curve::Squared);
    KEEL_CHECK(panel.curveButton().text() == "squared");
    KEEL_CHECK(panel.connectionList().rows()[0].text == "LFO -> Gain (bipolar, squared)");
    KEEL_CHECK(panel.connectionList().rows()[0].detail == "-50 %");
    panel.enabledToggle().activate();
    KEEL_CHECK_FALSE(rig.matrix.connections()[0].enabled);
    KEEL_CHECK_EQ(rig.commits, 5u);
    KEEL_CHECK(panel.connectionList().rows()[0].text == "LFO -> Gain (bipolar, squared, off)");

    // A second connection from the Env to Cutoff, activated from the destination list.
    panel.sourceList().selectFromUser(1);
    panel.destinationList().selectFromUser(0);
    panel.destinationList().activate();
    KEEL_REQUIRE_EQ(panel.connectionList().rowCount(), std::size_t{2});
    KEEL_CHECK(panel.connectionList().rows()[1].text == "Env -> Cutoff");
    KEEL_CHECK(panel.selectedConnection() == std::optional<std::uint32_t>{1});
    KEEL_CHECK(panel.curveButton().text() == "linear"); // the controls reflect the new selection
    KEEL_CHECK_FALSE(panel.bipolarToggle().checked());
    KEEL_CHECK(panel.enabledToggle().checked());

    // Remove by key (Delete with the list focused), then by the button.
    rig.scene.setFocus(&panel.connectionList());
    rig.scene.key(key(Key::Delete));
    KEEL_REQUIRE_EQ(panel.connectionList().rowCount(), std::size_t{1});
    KEEL_CHECK(panel.connectionList().rows()[0].text == "LFO -> Gain (bipolar, squared, off)");
    KEEL_CHECK_EQ(rig.matrix.connections().size(), std::size_t{1});
    panel.connectionList().selectFromUser(0);
    panel.removeButton().activate();
    KEEL_CHECK_EQ(panel.connectionList().rowCount(), std::size_t{0});
    KEEL_CHECK(rig.matrix.connections().empty());
    KEEL_CHECK_FALSE(panel.removeButton().enabled());
    KEEL_CHECK(panel.statusLabel().text() == "Removed");
    KEEL_CHECK_EQ(rig.commits, 8u);

    // The panel reports a failing commit and keeps the edit in the matrix.
    MatrixPanel& other = rig.scene.root().emplace<MatrixPanel>(*rig.surface);
    static_cast<void>(other);
    SemanticTree tree;
    rig.scene.semantics(tree);
    bool named = false;
    for (const SemanticNode& node : tree.nodes) {
        named = named || node.name == "Modulation matrix";
    }
    KEEL_CHECK(named);
}

KEEL_TEST(ui_matrix_panel_a_refused_action_leaves_no_undo_bracket_open) {
    // The panel opened its undo bracket before it knew the action would happen, and returned without
    // closing it when the action was refused. An open bracket keeps every parameter change in the
    // editor from being recorded: one Backspace on an empty connection list stopped undo for the whole
    // editor (found by reading, 2026-11-12; no test here had given the panel a history).
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    processor::HostLink link;
    const std::unique_ptr<processor::Instance> instance = processor::Instance::create<processor::testing::GainModel>(rig.nrt, link);
    KEEL_REQUIRE(instance != nullptr);
    processor::History history(*instance);
    MatrixPanel& panel = rig.scene.root().emplace<MatrixPanel>(*rig.surface);
    panel.setHistory(&history);
    rig.scene.layoutIfNeeded();
    // Nothing is selected and there is no connection: every one of these is refused.
    panel.removeSelected();
    KEEL_CHECK(!history.editing());
    panel.depthSlider().setValueFromUser(0.9f);
    KEEL_CHECK(!history.editing());
    panel.bipolarToggle().activate();
    KEEL_CHECK(!history.editing());
    panel.enabledToggle().activate();
    KEEL_CHECK(!history.editing());
    panel.cycleCurve();
    KEEL_CHECK(!history.editing());
    panel.connectSelected();
    KEEL_CHECK(!history.editing());
    KEEL_CHECK_EQ(history.undoDepth(), std::size_t{0});
    KEEL_CHECK_EQ(rig.commits, 0u);
    // An action that does happen is one step, under its own name, and closes its bracket.
    panel.sourceList().selectFromUser(0);
    panel.destinationList().selectFromUser(1);
    panel.connectButton().activate();
    KEEL_CHECK_EQ(rig.commits, 1u);
    KEEL_CHECK(!history.editing());
    std::printf("    after six refused actions and one that happened: %zu step(s), the newest \"%s\"\n", history.undoDepth(),
                std::string(history.undoLabel()).c_str());
    // A second refusal after it, the same.
    panel.connectionList().selectFromUser(0);
    panel.removeSelected();
    KEEL_CHECK(!history.editing());
    panel.removeSelected(); // nothing left to remove
    KEEL_CHECK(!history.editing());
}

KEEL_TEST(ui_matrix_panel_opens_the_mseg_editor_in_a_sheet) {
    // Edit is enabled for an MSEG source alone; it opens the editor in a sheet under the root, bound
    // to that source, with the focus on the graph; an edit there commits through the same surface;
    // Escape closes the sheet and returns the focus to the button; the panel leaving the scene
    // makes the editor inert.
    Rig rig(true);
    KEEL_REQUIRE(rig.fonts != nullptr);
    MatrixPanel& panel = rig.scene.root().emplace<MatrixPanel>(*rig.surface);
    rig.scene.layoutIfNeeded();
    KEEL_REQUIRE_EQ(panel.sourceList().rowCount(), std::size_t{3});
    KEEL_CHECK_FALSE(panel.editButton().enabled());
    panel.editSelectedSource();
    KEEL_CHECK(panel.statusLabel().text() == "Select an MSEG source");
    KEEL_CHECK(panel.msegEditor() == nullptr);
    panel.sourceList().selectFromUser(0);
    KEEL_CHECK_FALSE(panel.editButton().enabled()); // an LFO
    panel.sourceList().selectFromUser(2);
    KEEL_CHECK(panel.editButton().enabled());
    panel.editButton().activate();
    rig.scene.layoutIfNeeded();
    KEEL_REQUIRE(panel.msegEditor() != nullptr);
    KEEL_CHECK(panel.msegEditorOpen());
    KEEL_CHECK(panel.msegEditor()->source() == std::optional<std::uint32_t>{2});
    KEEL_CHECK(panel.msegEditor()->titleLabel().text() == "MSEG: Shape");
    KEEL_CHECK(rig.scene.focused() == &panel.msegEditor()->graph());
    KEEL_CHECK(panel.msegSheet()->parent() == &rig.scene.root());
    // An edit in the editor commits through the surface.
    panel.msegEditor()->graph().selectPoint(1);
    panel.msegEditor()->sustainToggle().activate();
    KEEL_CHECK_EQ(rig.matrix.sources()[2].sustainPoint, 1);
    KEEL_CHECK_EQ(rig.commits, 1u);
    // Escape closes the sheet; the focus returns to the button; a second Edit reuses the sheet.
    rig.scene.key(key(Key::Escape));
    KEEL_CHECK_FALSE(panel.msegEditorOpen());
    KEEL_CHECK(rig.scene.focused() == &panel.editButton());
    Sheet* sheet = panel.msegSheet();
    panel.editSelectedSource();
    KEEL_CHECK(panel.msegEditorOpen());
    KEEL_CHECK(panel.msegSheet() == sheet);
    panel.closeMsegEditor();
    KEEL_CHECK_FALSE(panel.msegEditorOpen());
    // The panel leaves the scene: the sheet stays under the root, inert.
    MsegEditor* editor = panel.msegEditor();
    std::unique_ptr<Element> removed = rig.scene.root().remove(panel);
    KEEL_REQUIRE(removed != nullptr);
    KEEL_CHECK(sheet->parent() == &rig.scene.root());
    KEEL_CHECK(editor->source() == std::nullopt);
    editor->toggleSustain();
    KEEL_CHECK_EQ(rig.commits, 1u);
}

KEEL_TEST(ui_matrix_panel_learns_a_controller_without_the_product_polling) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    MatrixPanel& panel = rig.scene.root().emplace<MatrixPanel>(*rig.surface);
    rig.scene.layoutIfNeeded();

    // The product's own watch: what a moved controller is, is a thing only the product knows.
    std::uint32_t moved = 0;
    bool pending = false;
    rig.surface->setControllerWatch([&moved, &pending](std::uint32_t& number) {
        if (!pending) {
            return false;
        }
        pending = false;
        number = moved;
        return true;
    });

    // Nothing selected: the panel says so rather than starting to listen.
    panel.learnButton().activate();
    KEEL_CHECK_FALSE(rig.surface->learning());
    KEEL_CHECK(panel.statusLabel().text() == "Select a destination");

    panel.destinationList().setSelected(0);
    panel.learnButton().activate();
    KEEL_CHECK(rig.surface->learning());
    KEEL_CHECK(panel.learnButton().text() == "Listening");
    KEEL_CHECK(panel.statusLabel().text() == "Move a controller");

    // The panel listens by animating, so the scene brings it the frames; a product overrides
    // nothing and remembers nothing.
    const std::uint32_t before = rig.commits;
    static_cast<void>(rig.scene.frame(0.1));
    KEEL_CHECK(rig.surface->learning()); // nothing has moved
    KEEL_CHECK_EQ(rig.commits, before);

    moved = 74;
    pending = true;
    static_cast<void>(rig.scene.frame(0.2));
    KEEL_CHECK_FALSE(rig.surface->learning());
    KEEL_CHECK(panel.learnButton().text() == "Learn");
    KEEL_CHECK(panel.statusLabel().text() == "Learnt");
    KEEL_CHECK_EQ(rig.commits, before + 1);

    // The matrix gained a controller source named for what it is, connected to the destination the
    // person had selected, and the panel's list is showing it.
    KEEL_REQUIRE_EQ(rig.matrix.connections().size(), std::size_t{1});
    const std::uint32_t source = rig.matrix.connections()[0].source;
    KEEL_CHECK(rig.matrix.sources()[source].kind == mod::SourceKind::Controller);
    KEEL_CHECK(rig.matrix.sources()[source].name == "CC 74");
    KEEL_REQUIRE(panel.selectedConnection().has_value());
    KEEL_CHECK_EQ(*panel.selectedConnection(), std::uint32_t{0});

    // A second press while listening is the way out for somebody who started by mistake.
    panel.learnButton().activate();
    KEEL_REQUIRE(rig.surface->learning());
    panel.learnButton().activate();
    KEEL_CHECK_FALSE(rig.surface->learning());
    KEEL_CHECK(panel.learnButton().text() == "Learn");
    KEEL_CHECK(panel.statusLabel().text() == "Stopped listening");
    // ...and a controller moved after that binds nothing.
    moved = 20;
    pending = true;
    static_cast<void>(rig.scene.frame(0.3));
    KEEL_CHECK_EQ(rig.matrix.connections().size(), std::size_t{1});
}
