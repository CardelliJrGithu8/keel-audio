// Frame costs of a realistic editor (docs/UI_DESIGN.md §13, the M6 gate): a grid of knob
// panels with labels, toggles and meters filling a 4K and a 1080p target. Measured are the
// scene side (layout and recording) and whole frames on the platform's hardware backend.

#include <keel/bench/bench.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/label.hpp>
#include <keel/ui/widgets/meter.hpp>
#include <keel/ui/widgets/text_area.hpp>

#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

using namespace keel;
using namespace keel::ui;

namespace {

struct EditorScene {
    base::NonRealtime nrt;
    std::unique_ptr<text::FontLibrary> fonts;
    Scene scene;
    std::vector<Knob*> knobs;
    std::vector<Meter*> meters;
    std::unique_ptr<gpu::Renderer> renderer;
    std::unique_ptr<gpu::RenderTarget> target;
    DisplayList list;
    float phase = 0.0f;

    bool init(std::uint32_t width, std::uint32_t height, std::uint32_t columns, std::uint32_t rows, gpu::Backend backend) {
        auto f = text::FontLibrary::create(nrt);
        if (!f.ok()) {
            return false;
        }
        fonts = std::move(f.value());
        scene.setFonts(fonts.get());
        scene.setSize({static_cast<float>(width), static_cast<float>(height)});
        Element& grid = scene.root().emplace<Element>();
        LayoutStyle gs;
        gs.direction = FlexDirection::Column;
        gs.padding = Edges::uniform(8.0f);
        gs.gap = 8.0f;
        gs.grow = 1.0f;
        gs.alignSelf = Align::Stretch;
        grid.setLayout(gs);
        const char* names[] = {"Attack", "Decay", "Sustain", "Release", "Cutoff", "Reso", "Drive", "Mix"};
        for (std::uint32_t r = 0; r < rows; ++r) {
            Element& row = grid.emplace<Element>();
            row.layoutStyle().gap = 8.0f;
            row.layoutStyle().grow = 1.0f;
            for (std::uint32_t c = 0; c < columns; ++c) {
                Panel& panel = row.emplace<Panel>();
                LayoutStyle ps;
                ps.direction = FlexDirection::Column;
                ps.padding = Edges::uniform(8.0f);
                ps.gap = 4.0f;
                ps.grow = 1.0f;
                ps.alignItems = Align::Center;
                panel.setLayout(ps);
                panel.emplace<Label>("Channel " + std::to_string(r * columns + c + 1), theme::kFontLabel);
                Element& knobRow = panel.emplace<Element>();
                knobRow.layoutStyle().gap = 6.0f;
                for (int k = 0; k < 3; ++k) {
                    Knob& knob = knobRow.emplace<Knob>(names[(c * 3 + k) % 8]);
                    knob.setDiameter(40.0f);
                    knob.setValue(static_cast<float>((c + k) % 5) / 4.0f);
                    knobs.push_back(&knob);
                }
                Element& footer = panel.emplace<Element>();
                footer.layoutStyle().gap = 6.0f;
                footer.layoutStyle().alignItems = Align::Center;
                footer.emplace<Toggle>("On", (c % 2) == 0);
                Meter& meter = footer.emplace<Meter>(2, false);
                meter.layoutStyle().width = 60.0f;
                meter.layoutStyle().height = 14.0f;
                meters.push_back(&meter);
            }
        }
        gpu::RendererOptions options;
        options.backend = backend;
        auto r = gpu::Renderer::create(nrt, options);
        if (!r.ok()) {
            return false;
        }
        renderer = std::move(r.value());
        renderer->setGlyphRasterizer(&fonts->rasterizer());
        auto t = renderer->createOffscreenTarget(width, height);
        if (!t.ok()) {
            return false;
        }
        target = std::move(t.value());
        scene.layoutIfNeeded();
        static_cast<void>(scene.paint(list));
        std::printf("  (%s: %zu knobs, %zu commands)\n", renderer->adapterName(), knobs.size(), list.size());
        return true;
    }

    void animate() {
        phase += 0.07f;
        for (std::size_t i = 0; i < knobs.size(); ++i) {
            knobs[i]->setValue(0.5f + 0.5f * std::sin(phase + static_cast<float>(i) * 0.37f));
        }
        const float levels[2] = {0.5f + 0.5f * std::sin(phase), 0.5f + 0.5f * std::cos(phase * 1.3f)};
        for (Meter* m : meters) {
            m->setLevels(levels);
        }
    }

    /// A frame; with `partial` the renderer gets the scene's damage as its region, as a window does.
    void frame(bool partial = false) {
        static_cast<void>(scene.frame(static_cast<double>(phase)));
        const Rect damage = scene.paint(list);
        gpu::RenderParams params;
        params.clearColor = scene.theme().color(theme::kColorBackground);
        if (partial) {
            params.region = damage;
        }
        static_cast<void>(renderer->render(list, *target, params));
        renderer->finish();
    }
};

} // namespace

KEEL_BENCH(ui_widgets_editor_4k_static_frame) {
    EditorScene e;
    if (!e.init(3840, 2160, 8, 6, gpu::Backend::Default)) {
        return;
    }
    e.frame();
    state.setItems(e.knobs.size());
    state.measure([&]() noexcept {
        e.scene.root().requestPaint();
        e.frame();
    });
}

KEEL_BENCH(ui_widgets_editor_4k_animated_frame) {
    EditorScene e;
    if (!e.init(3840, 2160, 8, 6, gpu::Backend::Default)) {
        return;
    }
    e.frame();
    state.setItems(e.knobs.size());
    state.measure([&]() noexcept {
        e.animate();
        e.frame();
    });
}

KEEL_BENCH(ui_widgets_editor_4k_one_knob_frame) {
    EditorScene e;
    if (!e.init(3840, 2160, 8, 6, gpu::Backend::Default)) {
        return;
    }
    e.frame();
    state.setItems(1);
    // One knob moves per frame: the scene's damage is that knob, and only it is drawn.
    state.measure([&]() noexcept {
        e.phase += 0.07f;
        e.knobs[e.knobs.size() / 2]->setValue(0.5f + 0.5f * std::sin(e.phase));
        e.frame(true);
    });
    const gpu::FrameStats& s = e.renderer->lastFrameStats();
    std::printf("  (one knob: region %d x %d px, %u instances)\n", s.region.width, s.region.height, s.instances);
}

KEEL_BENCH(ui_widgets_editor_1080p_animated_frame) {
    EditorScene e;
    if (!e.init(1920, 1080, 4, 3, gpu::Backend::Default)) {
        return;
    }
    e.frame();
    state.setItems(e.knobs.size());
    state.measure([&]() noexcept {
        e.animate();
        e.frame();
    });
}

KEEL_BENCH(ui_widgets_editor_4k_scene_only) {
    EditorScene e;
    if (!e.init(3840, 2160, 8, 6, gpu::Backend::Software)) {
        return;
    }
    state.setItems(e.knobs.size());
    // Layout and recording without the renderer: the cost of the element tree itself.
    state.measure([&]() noexcept {
        e.animate();
        static_cast<void>(e.scene.frame(static_cast<double>(e.phase)));
        static_cast<void>(e.scene.paint(e.list));
        bench::doNotOptimize(e.list.commands().data());
    });
}

// What an assistive technology costs the editor. Scene::semantics rebuilds the whole vector on every
// call, so a bridge that polls it once per frame pays this every frame; the number decides whether a
// bridge may diff snapshots or must be told what changed. Reported per call, with the node count and
// the allocations the guard counted.
KEEL_BENCH(ui_widgets_editor_4k_semantics) {
    EditorScene e;
    if (!e.init(3840, 2160, 8, 6, gpu::Backend::Software)) {
        return;
    }
    static_cast<void>(e.scene.frame(0.0)); // lay out once: describe() reports live bounds
    SemanticTree tree;
    e.scene.semantics(tree);
    const std::size_t nodes = tree.nodes.size();
    state.setItems(nodes);
    state.measure([&]() noexcept {
        e.scene.semantics(tree);
        bench::doNotOptimize(tree.nodes.data());
    });
    std::printf("  (semantics: %zu nodes over %zu knobs and %zu meters)\n", nodes, e.knobs.size(), e.meters.size());
}

namespace {

struct TextRig {
    base::NonRealtime nrt;
    std::unique_ptr<text::FontLibrary> fonts;
    Scene scene;
    TextArea* area = nullptr;

    bool init() {
        auto f = text::FontLibrary::create(nrt);
        if (!f.ok()) {
            return false;
        }
        fonts = std::move(f.value());
        scene.setFonts(fonts.get());
        scene.setSize({400.0f, 300.0f});
        area = &scene.root().emplace<TextArea>();
        area->setPreferredSize({400.0f, 300.0f});
        scene.layoutIfNeeded();
        return true;
    }
};

std::string paragraphs(int count) {
    std::string text;
    for (int i = 0; i < count; ++i) {
        text += "Line " + std::to_string(i + 1) +
                ": the quick brown fox jumps over the lazy dog and keeps running until the line wraps twice.\n";
    }
    return text;
}

} // namespace

KEEL_BENCH(ui_widgets_text_area_layout_200_lines) {
    TextRig r;
    if (!r.init()) {
        return;
    }
    const std::string text = paragraphs(200);
    state.setItems(200);
    // Every paragraph shaped and wrapped at 384 px: the cost of setting a long text.
    state.measure([&]() noexcept {
        r.area->setText({});
        r.area->setText(text);
        bench::doNotOptimize(r.area->lineCount());
    });
    std::printf("  (%zu visual lines)\n", r.area->lineCount());
}

KEEL_BENCH(ui_widgets_text_area_keystroke_200_lines) {
    TextRig r;
    if (!r.init()) {
        return;
    }
    const std::string text = paragraphs(200);
    r.area->setText(text);
    r.area->setCaret(text.size() / 2);
    bench::doNotOptimize(r.area->lineCount());
    state.setItems(1);
    // A typed character and its deletion, each shaping and wrapping the whole text again.
    state.measure([&]() noexcept {
        r.area->insertText("x");
        bench::doNotOptimize(r.area->lineCount());
        r.area->deleteBackward();
        bench::doNotOptimize(r.area->lineCount());
    });
}
