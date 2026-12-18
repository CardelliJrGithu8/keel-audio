// The MSEG editor: the graph maps points to the plot and back, drags a point in time (between its
// neighbours) and level with one commit at the gesture's end, drags a segment's bend, adds a point
// with a double click and removes one with Delete, selects with the arrows; the editor's controls
// set and clear the sustain and loop markers and the release mode, and everything commits through
// the surface.

#include <keel/mod/matrix.hpp>
#include <keel/mod/surface.hpp>
#include <keel/params/table.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/bind/mseg_editor.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/text/font.hpp>

#include <cmath>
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
        builder.add(params::Spec{.id = params::Id::of("mseg.cutoff"),
                                 .name = "Cutoff",
                                 .shortName = "Cut",
                                 .unit = "Hz",
                                 .mapping = params::Mapping::linear(20.0f, 20000.0f),
                                 .defaultPlain = 1000.0f,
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
    std::uint32_t lfo = 0;
    std::uint32_t env = 0;
    std::optional<mod::MatrixSurface> surface;

    Rig() {
        auto created = text::FontLibrary::create(nrt);
        if (created.ok()) {
            fonts = std::move(created.value());
            scene.setFonts(fonts.get());
        }
        scene.setSize({700.0f, 420.0f});
        lfo = matrix.addSource(mod::SourceSpec::lfo("LFO", mod::LfoShape::Sine, 1.0f)).value();
        mod::SourceSpec spec = mod::SourceSpec::mseg("Shape", {{0.0f, 0.0f}, {0.1f, 1.0f}, {0.2f, 0.5f}, {0.4f, 0.0f}});
        spec.sustainPoint = 2;
        env = matrix.addSource(spec).value();
        surface.emplace(matrix, table(), [this]() -> base::Status {
            ++commits;
            return base::Status::success();
        });
    }

    [[nodiscard]] const mod::SourceSpec& spec() const { return matrix.sources()[env]; }
};

PointerEvent at(PointerKind kind, Point scene, PointerButton button = PointerButton::Primary) {
    PointerEvent e;
    e.kind = kind;
    e.scenePosition = scene;
    e.button = button;
    return e;
}

KeyEvent key(Key k, bool shift = false) {
    KeyEvent e;
    e.kind = KeyKind::Down;
    e.key = k;
    e.modifiers.shift = shift;
    return e;
}

} // namespace

KEEL_TEST(ui_mseg_graph_drags_adds_and_removes_points) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    MsegGraph& graph = rig.scene.root().emplace<MsegGraph>(*rig.surface);
    graph.layoutStyle().width = 500.0f;
    graph.layoutStyle().height = 200.0f;
    std::vector<std::string> log;
    graph.setOnCommit([&log](std::string_view what, const base::Status& status) { log.push_back(std::string(what) + (status.ok() ? "" : "!")); });
    rig.scene.layoutIfNeeded();
    // Nothing bound: no spec, no points, a press does nothing.
    KEEL_CHECK(graph.spec() == nullptr);
    KEEL_CHECK(!graph.pointAt({10.0f, 10.0f}).has_value());
    graph.setSource(rig.lfo); // not an Mseg
    KEEL_CHECK(graph.spec() == nullptr);
    graph.setSource(rig.env);
    KEEL_REQUIRE(graph.spec() != nullptr);
    KEEL_CHECK_NEAR(static_cast<float>(graph.timeSpan()), 0.46f, 1e-5f); // the last point plus 15 %
    // Points map to the plot and back.
    const Rect plot = graph.plotRect();
    const Point p1 = graph.pointPosition(1);
    KEEL_CHECK_NEAR(p1.x, plot.x + plot.width * (0.1f / 0.46f), 1e-3f);
    KEEL_CHECK_NEAR(p1.y, plot.y, 1e-3f);
    KEEL_CHECK_NEAR(graph.timeAt(p1.x), 0.1f, 1e-4f);
    KEEL_CHECK_NEAR(graph.levelAt(p1.y), 1.0f, 1e-4f);
    KEEL_CHECK(graph.pointAt(p1 + Point{3.0f, -2.0f}) == std::optional<std::uint32_t>{1});
    KEEL_CHECK(!graph.pointAt(p1 + Point{30.0f, 0.0f}).has_value());
    const Point h2 = graph.handlePosition(2); // the segment from point 1 to point 2, linear: its midpoint
    KEEL_CHECK_NEAR(h2.x, (graph.pointPosition(1).x + graph.pointPosition(2).x) * 0.5f, 1e-3f);
    KEEL_CHECK_NEAR(graph.levelAt(h2.y), 0.75f, 1e-4f);
    KEEL_CHECK(graph.handleAt(h2) == std::optional<std::uint32_t>{2});

    // Drag point 1 right and down: time towards point 2 (clamped there), the level follows; one
    // commit at the gesture's end, the selection reported.
    const Point origin = graph.toScene({0.0f, 0.0f});
    const Point start = origin + p1;
    rig.scene.pointer(at(PointerKind::Down, start));
    KEEL_CHECK(graph.dragging());
    KEEL_CHECK(graph.selectedPoint() == std::optional<std::uint32_t>{1});
    KEEL_CHECK(rig.scene.focused() == &graph);
    rig.scene.pointer(at(PointerKind::Move, {start.x + plot.width * (0.05f / 0.46f), start.y + plot.height * 0.25f}, PointerButton::None));
    KEEL_CHECK_NEAR(rig.spec().points[1].time, 0.15f, 1e-3f);
    KEEL_CHECK_NEAR(rig.spec().points[1].level, 0.75f, 1e-3f);
    KEEL_CHECK(log.empty());
    rig.scene.pointer(at(PointerKind::Move, {start.x + plot.width, start.y + plot.height * 0.25f}, PointerButton::None));
    KEEL_CHECK_NEAR(rig.spec().points[1].time, 0.2f, 1e-5f); // held at point 2
    rig.scene.pointer(at(PointerKind::Up, {start.x + plot.width, start.y + plot.height * 0.25f}));
    KEEL_CHECK(!graph.dragging());
    KEEL_REQUIRE_EQ(log.size(), std::size_t{1});
    KEEL_CHECK(log[0] == "Moved");
    KEEL_CHECK_EQ(rig.commits, 1u);
    // The first point's time is pinned; its level moves.
    const Point p0 = origin + graph.pointPosition(0);
    rig.scene.pointer(at(PointerKind::Down, p0));
    rig.scene.pointer(at(PointerKind::Move, {p0.x + 100.0f, p0.y - plot.height * 0.5f}, PointerButton::None));
    rig.scene.pointer(at(PointerKind::Up, {p0.x + 100.0f, p0.y - plot.height * 0.5f}));
    KEEL_CHECK_NEAR(rig.spec().points[0].time, 0.0f, 1e-6f);
    KEEL_CHECK_NEAR(rig.spec().points[0].level, 0.5f, 1e-3f);
    KEEL_CHECK_EQ(rig.commits, 2u);
    // A drag without movement commits nothing.
    rig.scene.pointer(at(PointerKind::Down, p0));
    rig.scene.pointer(at(PointerKind::Up, p0));
    KEEL_CHECK_EQ(rig.commits, 2u);

    // Drag a bend handle: up on a falling segment (point 2 to 3) bends it to a slow start.
    const Point h3 = origin + graph.handlePosition(3);
    rig.scene.pointer(at(PointerKind::Down, h3));
    KEEL_CHECK(graph.dragging());
    rig.scene.pointer(at(PointerKind::Move, {h3.x, h3.y - MsegGraph::kBendPixels * 0.5f}, PointerButton::None));
    KEEL_CHECK_NEAR(rig.spec().points[3].bend, -0.5f, 1e-3f);
    rig.scene.pointer(at(PointerKind::Up, {h3.x, h3.y - MsegGraph::kBendPixels * 0.5f}));
    KEEL_CHECK_EQ(rig.commits, 3u);
    KEEL_CHECK(log.back() == "Bent");
    // The handle sits on the shaped curve now.
    const float mid = 0.5f + (0.0f - 0.5f) * mod::msegShape(0.5f, -0.5f);
    KEEL_CHECK_NEAR(graph.levelAt(graph.handlePosition(3).y), mid, 1e-3f);

    // A double click on the plot adds a point in time order and selects it; on a point, removes it.
    const Point empty = origin + Point{plot.x + plot.width * (0.3f / 0.46f), plot.y + plot.height * 0.5f};
    PointerEvent dbl = at(PointerKind::Down, empty);
    dbl.clickCount = 2;
    rig.scene.pointer(dbl);
    rig.scene.pointer(at(PointerKind::Up, empty));
    KEEL_REQUIRE_EQ(rig.spec().points.size(), std::size_t{5});
    KEEL_CHECK_NEAR(rig.spec().points[3].time, 0.3f, 1e-3f);
    KEEL_CHECK_NEAR(rig.spec().points[3].level, 0.5f, 1e-3f);
    KEEL_CHECK(graph.selectedPoint() == std::optional<std::uint32_t>{3});
    KEEL_CHECK_EQ(rig.commits, 4u);
    KEEL_CHECK(log.back() == "Added");
    PointerEvent dblPoint = at(PointerKind::Down, origin + graph.pointPosition(3));
    dblPoint.clickCount = 2;
    rig.scene.pointer(dblPoint);
    rig.scene.pointer(at(PointerKind::Up, dblPoint.scenePosition));
    KEEL_CHECK_EQ(rig.spec().points.size(), std::size_t{4});
    KEEL_CHECK_EQ(rig.commits, 5u);
    KEEL_CHECK(log.back() == "Removed");
    // Keys: the arrows select, Up nudges the level and commits, Delete removes (never the first).
    rig.scene.setFocus(&graph);
    graph.selectPoint(0);
    rig.scene.key(key(Key::Right));
    KEEL_CHECK(graph.selectedPoint() == std::optional<std::uint32_t>{1});
    rig.scene.key(key(Key::Up));
    KEEL_CHECK_NEAR(rig.spec().points[1].level, 0.76f, 1e-4f);
    KEEL_CHECK_EQ(rig.commits, 6u);
    rig.scene.key(key(Key::Down, true));
    KEEL_CHECK_NEAR(rig.spec().points[1].level, 0.759f, 1e-4f);
    rig.scene.key(key(Key::Left));
    rig.scene.key(key(Key::Left));
    KEEL_CHECK(graph.selectedPoint() == std::optional<std::uint32_t>{0});
    rig.scene.key(key(Key::Delete));
    KEEL_CHECK_EQ(rig.spec().points.size(), std::size_t{4}); // the first point stays
    rig.scene.key(key(Key::Right));
    rig.scene.key(key(Key::Delete));
    KEEL_CHECK_EQ(rig.spec().points.size(), std::size_t{3});
    KEEL_CHECK(graph.selectedPoint() == std::optional<std::uint32_t>{1});
    KEEL_CHECK_EQ(rig.commits, 8u);
    // The span refits after every commit; a spec change elsewhere is picked up by refresh().
    KEEL_CHECK_NEAR(static_cast<float>(graph.timeSpan()), 0.4f * 1.15f, 1e-5f);
    KEEL_CHECK(rig.surface->setMsegPoint(rig.env, 2, 1.0f, 0.0f, 0.0f));
    graph.refresh();
    KEEL_CHECK_NEAR(static_cast<float>(graph.timeSpan()), 1.15f, 1e-5f);
    // Detached from the surface, the graph is inert.
    graph.detachSurface();
    KEEL_CHECK(graph.spec() == nullptr);
    KEEL_CHECK(!graph.removeSelected());
    KEEL_CHECK(!graph.addPointAt({plot.center()}).ok());
    KEEL_CHECK_EQ(rig.commits, 8u);
}

// Shift is fine control on a point drag too (a quarter of the travel), and pressing or letting go of
// it mid-drag must not move the point. Before 2026-09-24 the factor applied to the whole travel
// since the press, as it did on the knob: a point dragged down to 25 % leapt back to about 44 % on a
// 1 px move with Shift down.
KEEL_TEST(ui_mseg_graph_changing_shift_mid_drag_re_anchors_instead_of_jumping) {
    Rig rig;
    MsegGraph& graph = rig.scene.root().emplace<MsegGraph>(*rig.surface);
    graph.layoutStyle().width = 500.0f;
    graph.layoutStyle().height = 200.0f;
    rig.scene.layoutIfNeeded();
    graph.setSource(rig.env);
    KEEL_REQUIRE(graph.spec() != nullptr);
    const float h = graph.plotRect().height;
    const Point start = graph.toScene(graph.pointPosition(2)); // point 2: 0.2 s, 50 %
    const auto move = [&](float down, bool shift) {
        PointerEvent e = at(PointerKind::Move, {start.x, start.y + down}, PointerButton::None);
        e.modifiers.shift = shift;
        rig.scene.pointer(e);
        return rig.spec().points[2].level;
    };
    rig.scene.pointer(at(PointerKind::Down, start));
    KEEL_REQUIRE(graph.dragging());
    const float coarse = move(h * 0.25f, false);
    const float fine = move(h * 0.25f + 1.0f, true);
    const float coarseAgain = move(h * 0.25f + 11.0f, false);
    rig.scene.pointer(at(PointerKind::Up, {start.x, start.y + h * 0.25f + 11.0f}));
    std::printf("mseg shift mid-drag: %.6f, %.6f, %.6f (plot %.1f px high)\n", static_cast<double>(coarse), static_cast<double>(fine),
                static_cast<double>(coarseAgain), static_cast<double>(h));
    KEEL_CHECK_NEAR(coarse, 0.25f, 1e-4f);
    KEEL_CHECK_NEAR(fine, 0.25f - 0.25f / h, 1e-4f);
    KEEL_CHECK_NEAR(coarseAgain, 0.25f - 0.25f / h - 10.0f / h, 1e-4f);
    KEEL_CHECK_NEAR(rig.spec().points[2].time, 0.2f, 1e-5f); // no sideways travel, no time change

    // Past the floor: the fine travel back up starts from 0, not from a stored-up overshoot.
    const Point again = graph.toScene(graph.pointPosition(2));
    rig.scene.pointer(at(PointerKind::Down, again));
    PointerEvent deep = at(PointerKind::Move, {again.x, again.y + h}, PointerButton::None);
    rig.scene.pointer(deep);
    const float floor = rig.spec().points[2].level;
    PointerEvent up = at(PointerKind::Move, {again.x, again.y + h - 4.0f}, PointerButton::None);
    up.modifiers.shift = true;
    rig.scene.pointer(up);
    const float back = rig.spec().points[2].level;
    rig.scene.pointer(at(PointerKind::Up, up.scenePosition));
    std::printf("mseg shift after overshoot: %.6f, %.6f\n", static_cast<double>(floor), static_cast<double>(back));
    KEEL_CHECK_NEAR(floor, 0.0f, 1e-6f);
    KEEL_CHECK_NEAR(back, 1.0f / h, 1e-4f); // 4 px * 0.25
}

// The same for a segment's bend: Shift mid-drag carries on from the bend the previous move left.
// Before 2026-09-24 a handle dragged up half a bend's travel (to -0.5 on the falling segment from
// point 2 to point 3) leapt back to about -0.13 on a 1 px move with Shift down.
KEEL_TEST(ui_mseg_graph_changing_shift_mid_bend_re_anchors_instead_of_jumping) {
    Rig rig;
    MsegGraph& graph = rig.scene.root().emplace<MsegGraph>(*rig.surface);
    graph.layoutStyle().width = 500.0f;
    graph.layoutStyle().height = 200.0f;
    rig.scene.layoutIfNeeded();
    graph.setSource(rig.env);
    KEEL_REQUIRE(graph.spec() != nullptr);
    const Point handle = graph.toScene(graph.handlePosition(3));
    const auto move = [&](float up, bool shift) {
        PointerEvent e = at(PointerKind::Move, {handle.x, handle.y - up}, PointerButton::None);
        e.modifiers.shift = shift;
        rig.scene.pointer(e);
        return rig.spec().points[3].bend;
    };
    constexpr float kFull = MsegGraph::kBendPixels;
    rig.scene.pointer(at(PointerKind::Down, handle));
    KEEL_REQUIRE(graph.dragging());
    const float coarse = move(kFull * 0.5f, false);
    const float fine = move(kFull * 0.5f + 1.0f, true);
    const float coarseAgain = move(kFull * 0.5f + 11.0f, false);
    rig.scene.pointer(at(PointerKind::Up, {handle.x, handle.y - kFull * 0.5f - 11.0f}));
    std::printf("mseg bend shift mid-drag: %.6f, %.6f, %.6f\n", static_cast<double>(coarse), static_cast<double>(fine),
                static_cast<double>(coarseAgain));
    // Up on a falling segment bends it negative (a slow start), one full bend per kBendPixels.
    KEEL_CHECK_NEAR(coarse, -0.5f, 1e-4f);
    KEEL_CHECK_NEAR(fine, -0.5f - 0.25f / kFull, 1e-5f);
    KEEL_CHECK_NEAR(coarseAgain, -0.5f - 0.25f / kFull - 10.0f / kFull, 1e-4f);

    // Past the limit: the fine travel back starts from -1, not from a stored-up overshoot.
    const Point again = graph.toScene(graph.handlePosition(3));
    rig.scene.pointer(at(PointerKind::Down, again));
    KEEL_REQUIRE(graph.dragging());
    rig.scene.pointer(at(PointerKind::Move, {again.x, again.y - kFull * 2.0f}, PointerButton::None));
    const float limit = rig.spec().points[3].bend;
    PointerEvent back = at(PointerKind::Move, {again.x, again.y - kFull * 2.0f + 4.0f}, PointerButton::None);
    back.modifiers.shift = true;
    rig.scene.pointer(back);
    const float backBend = rig.spec().points[3].bend;
    rig.scene.pointer(at(PointerKind::Up, back.scenePosition));
    std::printf("mseg bend shift after overshoot: %.6f, %.6f\n", static_cast<double>(limit), static_cast<double>(backBend));
    KEEL_CHECK_NEAR(limit, -1.0f, 1e-6f);
    KEEL_CHECK_NEAR(backBend, -1.0f + 1.0f / kFull, 1e-5f); // 4 px * 0.25
}

KEEL_TEST(ui_mseg_editor_sets_markers_and_commits) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    MsegEditor& editor = rig.scene.root().emplace<MsegEditor>(*rig.surface);
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(editor.readoutLabel().text() == "No MSEG source");
    KEEL_CHECK_FALSE(editor.sustainToggle().enabled());
    editor.setSource(rig.env);
    KEEL_CHECK(editor.titleLabel().text() == "MSEG: Shape");
    KEEL_CHECK(editor.readoutLabel().text() == "4 points, 0.400 s");
    KEEL_CHECK(editor.fromLevelToggle().checked());
    KEEL_CHECK_FALSE(editor.removeButton().enabled());
    // Selecting a point enables the markers and shows the readout; the sustain toggle reflects.
    editor.graph().selectPoint(2);
    KEEL_CHECK(editor.readoutLabel().text() == "Point 3: 0.200 s, 50 %, bend +0.00");
    KEEL_CHECK(editor.sustainToggle().checked());
    KEEL_CHECK(editor.removeButton().enabled());
    editor.graph().selectPoint(1);
    KEEL_CHECK_FALSE(editor.sustainToggle().checked());
    KEEL_CHECK_EQ(rig.commits, 0u); // reflecting commits nothing
    // Sustain moves to point 1, then clears.
    editor.sustainToggle().activate();
    KEEL_CHECK_EQ(rig.spec().sustainPoint, 1);
    KEEL_CHECK_EQ(rig.commits, 1u);
    KEEL_CHECK(editor.statusLabel().text() == "Sustain");
    editor.sustainToggle().activate();
    KEEL_CHECK_EQ(rig.spec().sustainPoint, -1);
    KEEL_CHECK_EQ(rig.commits, 2u);
    // Loop start at point 1 ends at the next point; loop end moved to point 3; clearing from the start.
    editor.loopStartToggle().activate();
    KEEL_CHECK_EQ(rig.spec().loopStart, 1);
    KEEL_CHECK_EQ(rig.spec().loopEnd, 2);
    KEEL_CHECK(editor.loopStartToggle().checked());
    editor.graph().selectPoint(3);
    KEEL_CHECK_FALSE(editor.loopEndToggle().checked());
    editor.loopEndToggle().activate();
    KEEL_CHECK_EQ(rig.spec().loopStart, 1);
    KEEL_CHECK_EQ(rig.spec().loopEnd, 3);
    KEEL_CHECK(editor.loopEndToggle().checked());
    editor.graph().selectPoint(1);
    editor.loopStartToggle().activate();
    KEEL_CHECK_EQ(rig.spec().loopStart, -1);
    KEEL_CHECK_EQ(rig.spec().loopEnd, -1);
    KEEL_CHECK_EQ(rig.commits, 5u);
    // A loop end on the first point has nothing before it: refused, nothing committed.
    editor.graph().selectPoint(0);
    editor.loopEndToggle().activate();
    KEEL_CHECK_EQ(rig.spec().loopEnd, -1);
    KEEL_CHECK_FALSE(editor.loopEndToggle().checked());
    KEEL_CHECK_EQ(rig.commits, 5u);
    // A loop end on the last point starts at the point before it.
    editor.graph().selectPoint(3);
    editor.loopEndToggle().activate();
    KEEL_CHECK_EQ(rig.spec().loopStart, 2);
    KEEL_CHECK_EQ(rig.spec().loopEnd, 3);
    KEEL_CHECK_EQ(rig.commits, 6u);
    // The release mode, then Remove.
    editor.fromLevelToggle().activate();
    KEEL_CHECK_FALSE(rig.spec().releaseFromLevel);
    KEEL_CHECK_EQ(rig.commits, 7u);
    KEEL_CHECK(editor.statusLabel().text() == "Release from point");
    editor.graph().selectPoint(2);
    editor.removeButton().activate();
    KEEL_CHECK_EQ(rig.spec().points.size(), std::size_t{3});
    KEEL_CHECK_EQ(rig.spec().loopStart, -1); // the loop lost its start
    KEEL_CHECK_EQ(rig.commits, 8u);
    KEEL_CHECK(editor.statusLabel().text() == "Removed");
    KEEL_CHECK(editor.readoutLabel().text() == "Point 3: 0.400 s, 0 %, bend +0.00");
    SemanticTree tree;
    rig.scene.semantics(tree);
    bool named = false;
    bool graphNamed = false;
    for (const SemanticNode& node : tree.nodes) {
        named = named || node.name == "MSEG editor";
        graphNamed = graphNamed || (node.name == "MSEG" && node.value == "3 points");
    }
    KEEL_CHECK(named);
    KEEL_CHECK(graphNamed);
    // Detached: the controls do nothing.
    editor.detachSurface();
    editor.toggleSustain();
    editor.setReleaseFromLevel(true);
    KEEL_CHECK_EQ(rig.commits, 8u);
}
