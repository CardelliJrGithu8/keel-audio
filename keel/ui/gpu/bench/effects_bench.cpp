// What the visual system's render vocabulary costs a frame on the platform's hardware backend
// (docs/VISUAL_SYSTEM.md §2-§3): an editor of 72 controls at 1280 x 720 dips drawn at 200 %
// (2560 x 1440 pixels) with soft shadows, glow layers, frosted-glass backdrops and procedural
// textures, whole and as the partial frame one animating control costs.

#include <keel/bench/bench.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/paint/painter.hpp>

#include <cmath>
#include <cstdio>
#include <memory>
#include <numbers>
#include <vector>

using namespace keel;
using namespace keel::ui;

namespace {

constexpr float kScale = 2.0f;
constexpr float kWidth = 1280.0f; // dips
constexpr float kHeight = 720.0f;
constexpr int kColumns = 12;
constexpr int kRows = 6;

struct Editor {
    base::NonRealtime nrt;
    std::unique_ptr<gpu::Renderer> renderer;
    std::unique_ptr<gpu::RenderTarget> target;
    DisplayList list;
    std::vector<Path> arcs;
    float phase = 0.0f;

    bool init() {
        auto created = gpu::Renderer::create(nrt, {});
        if (!created.ok()) {
            return false;
        }
        renderer = std::move(created.value());
        auto t = renderer->createOffscreenTarget(static_cast<std::uint32_t>(kWidth * kScale), static_cast<std::uint32_t>(kHeight * kScale));
        if (!t.ok()) {
            return false;
        }
        target = std::move(t.value());
        arcs.resize(static_cast<std::size_t>(kColumns * kRows * 2));
        std::printf("  (%s)\n", renderer->adapterName());
        return true;
    }

    struct Options {
        bool shadows = false;
        bool glows = false;
        bool arcGlows = false;
        bool glass = false;
        bool textures = false;
        bool animateFirst = false;
    };

    void record(const Options& o) {
        list.clear();
        Painter p(list, {0.0f, 0.0f, kWidth, kHeight});
        if (o.textures) {
            Pattern grain;
            grain.kind = PatternKind::Grain;
            grain.other = Color::hexRgb(0x14161a);
            grain.period = 1.0f;
            p.fillRect({0.0f, 0.0f, kWidth, kHeight}, Paint::patterned(Color::hexRgb(0x1b1e24), grain));
        } else {
            p.fillRect({0.0f, 0.0f, kWidth, kHeight}, Color::hexRgb(0x1b1e24));
        }
        const float cw = kWidth / kColumns;
        const float ch = kHeight / kRows;
        StrokeStyle arc;
        arc.width = 3.0f;
        arc.cap = LineCap::Round;
        int index = 0;
        for (int r = 0; r < kRows; ++r) {
            for (int c = 0; c < kColumns; ++c, ++index) {
                p.save();
                p.translate(static_cast<float>(c) * cw, static_cast<float>(r) * ch);
                const RoundedRect cell{{6.0f, 6.0f, cw - 12.0f, ch - 12.0f}, 8.0f};
                if (o.shadows) {
                    SoftShape drop;
                    drop.sigma = 6.0f;
                    drop.offset = {0.0f, 3.0f};
                    p.fillSoftRoundedRect(cell, drop, Color(0.0f, 0.0f, 0.0f, 0.5f));
                }
                if (o.textures) {
                    Pattern brushed;
                    brushed.kind = PatternKind::Brushed;
                    brushed.other = Color::hexRgb(0x2a2e36);
                    brushed.period = 0.5f;
                    brushed.seed = static_cast<std::uint32_t>(index);
                    p.fillRoundedRect(cell, Paint::patterned(Color::hexRgb(0x363b45), brushed));
                } else {
                    p.fillRoundedRect(cell, Color::hexRgb(0x2c313a));
                }
                const Point centre{cw * 0.5f, ch * 0.45f};
                const float radius = std::min(cw, ch) * 0.26f;
                if (o.shadows) {
                    SoftShape cap;
                    cap.sigma = 3.0f;
                    cap.offset = {0.0f, 2.0f};
                    p.fillSoftCircle(centre, radius, cap, Color(0.0f, 0.0f, 0.0f, 0.6f));
                }
                p.fillCircle(centre, radius, Color::hexRgb(0x3a404a));
                const float value = (o.animateFirst && index == 0) ? 0.5f + 0.5f * std::sin(phase)
                                                                   : static_cast<float>(index % 7) / 6.0f;
                Path& track = arcs[static_cast<std::size_t>(index) * 2];
                track.clear();
                track.addArc(centre, radius + 6.0f, std::numbers::pi_v<float> * 0.75f, std::numbers::pi_v<float> * 1.5f);
                p.strokePath(track, arc, Color::hexRgb(0x111317));
                Path& lit = arcs[static_cast<std::size_t>(index) * 2 + 1];
                lit.clear();
                lit.addArc(centre, radius + 6.0f, std::numbers::pi_v<float> * 0.75f, std::numbers::pi_v<float> * 1.5f * std::max(value, 0.02f));
                if (o.arcGlows) {
                    // The same halo in closed form: a soft arc of light under the crisp one.
                    SoftStroke halo;
                    halo.width = arc.width;
                    halo.sigma = 4.0f;
                    p.fillSoftArc(centre, radius + 6.0f, std::numbers::pi_v<float> * 0.75f,
                                  std::numbers::pi_v<float> * 1.5f * std::max(value, 0.02f), halo,
                                  Paint(Color::hexRgb(0x36f1ff)).withEmission(1.0f));
                    p.strokePath(lit, arc, Color::hexRgb(0x36f1ff));
                } else if (o.glows) {
                    const float reach = radius + 6.0f + arc.width;
                    p.saveLayer(Rect::fromCenter(centre, {reach * 2.0f, reach * 2.0f}), 1.0f,
                                LayerEffect::glow(4.0f, Color::transparent(), 1.5f));
                    p.strokePath(lit, arc, Color::hexRgb(0x36f1ff));
                    p.restore();
                } else {
                    p.strokePath(lit, arc, Color::hexRgb(0x36f1ff));
                }
                p.restore();
            }
        }
        if (o.glass) {
            for (int k = 0; k < 4; ++k) {
                const RoundedRect pane{{40.0f + static_cast<float>(k) * 310.0f, 520.0f, 280.0f, 160.0f}, 14.0f};
                p.fillBackdrop(pane, Backdrop{12.0f, 1.2f, 1.05f});
                p.fillRoundedRect(pane, Color(1.0f, 1.0f, 1.0f, 0.08f));
            }
        }
        if (o.animateFirst) {
            phase += 0.05f;
        }
    }
};

void frame(bench::State& state, const Editor::Options& options, const char* what) {
    Editor e;
    if (!e.init()) {
        return;
    }
    e.record(options);
    gpu::RenderParams params;
    params.scale = kScale;
    state.setItems(e.list.size());
    state.measure([&]() noexcept {
        static_cast<void>(e.renderer->render(e.list, *e.target, params));
        e.renderer->finish();
    });
    const gpu::FrameStats& s = e.renderer->lastFrameStats();
    std::printf("  (%s: %u commands, %u instances, %u layers, %u draw calls)\n", what, s.commands, s.instances, s.layers, s.drawCalls);
}

} // namespace

KEEL_BENCH(ui_gpu_effects_1440p_plain) { frame(state, {}, "plain: the same editor without effects"); }

KEEL_BENCH(ui_gpu_effects_1440p_soft_shadows) {
    Editor::Options o;
    o.shadows = true;
    frame(state, o, "144 analytic soft shadows");
}

KEEL_BENCH(ui_gpu_effects_1440p_glow_layers) {
    Editor::Options o;
    o.glows = true;
    frame(state, o, "72 glow layers, every value arc lit");
}

KEEL_BENCH(ui_gpu_effects_1440p_arc_glows) {
    Editor::Options o;
    o.arcGlows = true;
    frame(state, o, "72 analytic arc glows, every value arc lit");
}

KEEL_BENCH(ui_gpu_effects_1440p_everything_analytic) {
    Editor::Options o;
    o.shadows = true;
    o.arcGlows = true;
    o.glass = true;
    o.textures = true;
    frame(state, o, "everything at once, the glows analytic");
}

KEEL_BENCH(ui_gpu_effects_1440p_glass) {
    Editor::Options o;
    o.glass = true;
    frame(state, o, "4 frosted-glass backdrops");
}

KEEL_BENCH(ui_gpu_effects_1440p_textures) {
    Editor::Options o;
    o.textures = true;
    frame(state, o, "full-frame grain and 72 brushed panels");
}

KEEL_BENCH(ui_gpu_effects_1440p_everything) {
    Editor::Options o;
    o.shadows = true;
    o.glows = true;
    o.glass = true;
    o.textures = true;
    frame(state, o, "everything at once");
}

/// The frame a live editor actually pays: one glowing knob moves, the list is re-recorded whole as a
/// scene does, and only its cell, grown to take the glow whole, is drawn.
KEEL_BENCH(ui_gpu_effects_1440p_one_glowing_knob_region) {
    Editor e;
    if (!e.init()) {
        return;
    }
    Editor::Options o;
    o.shadows = true;
    o.glows = true;
    o.glass = true;
    o.textures = true;
    o.animateFirst = true;
    e.record(o);
    gpu::RenderParams params;
    params.scale = kScale;
    static_cast<void>(e.renderer->render(e.list, *e.target, params));
    e.renderer->finish();
    params.region = Rect{0.0f, 0.0f, kWidth / kColumns, kHeight / kRows};
    state.setItems(1);
    state.measure([&]() noexcept {
        e.record(o);
        static_cast<void>(e.renderer->render(e.list, *e.target, params));
        e.renderer->finish();
    });
    const gpu::FrameStats& s = e.renderer->lastFrameStats();
    std::printf("  (one knob: region %dx%d px drawn, %u instances, %u layers)\n", s.region.width, s.region.height, s.instances, s.layers);
}
