#include <keel/bench/bench.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/core/visual_design.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <cstdlib>
using namespace keel;
using namespace keel::ui;
namespace {
void measureVisual(bench::State& state, visual::StylePreset preset, bool raster) {
    base::NonRealtime nrt;
    auto fonts = text::FontLibrary::create(nrt);
    if (!fonts.ok())
        std::abort();
    Scene scene(fonts.value().get());
    scene.setSize({320, 180});
    scene.setTheme(visual::compose(visual::recipe(preset)));
    auto& panel = scene.root().emplace<Panel>();
    panel.layoutStyle().width = 320.0f;
    panel.layoutStyle().height = 180.0f;
    panel.layoutStyle().gap = 8;
    panel.layoutStyle().padding = Edges::uniform(12);
    for (int i = 0; i < 3; ++i) {
        auto& k = panel.emplace<Knob>("TONE");
        k.setDiameter(64);
        k.setValue(0.4f);
    }
    scene.layoutIfNeeded();
    DisplayList list;
    static_cast<void>(scene.paint(list));
    gpu::RendererOptions opts;
    opts.backend = gpu::Backend::Software;
    auto renderer = gpu::Renderer::create(nrt, opts);
    if (!renderer.ok())
        std::abort();
    renderer.value()->setGlyphRasterizer(&fonts.value()->rasterizer());
    auto target = renderer.value()->createOffscreenTarget(640, 360);
    if (!target.ok())
        std::abort();
    gpu::RenderParams params;
    params.scale = 2;
    params.clearColor = scene.theme().color(theme::kColorBackground);
    if (!renderer.value()->render(list, *target.value(), params).ok())
        std::abort();
    std::printf("  visual workload: 3 knobs, 320x180 DIP, scale 2, %zu commands, software raster\n",
                list.size());
    state.setItems(1);
    if (raster)
        state.measure([&]() noexcept {
            const auto status = renderer.value()->render(list, *target.value(), params);
            if (!status.ok())
                std::abort();
            // Readback waits for completion. This row includes transfer/allocation, not just submission.
            const auto pixels = renderer.value()->readback(*target.value());
            if (!pixels.ok())
                std::abort();
            bench::doNotOptimize(pixels.ok());
        });
    else
        state.measure([&]() noexcept {
            static_cast<void>(scene.paint(list));
            bench::doNotOptimize(list.size());
        });
}
} // namespace
KEEL_BENCH(ui_visual_record_classic) {
    measureVisual(state, visual::StylePreset::Classic, false);
}
KEEL_BENCH(ui_visual_record_neon) {
    measureVisual(state, visual::StylePreset::Neon, false);
}
KEEL_BENCH(ui_visual_record_art_brut) {
    measureVisual(state, visual::StylePreset::ArtBrut, false);
}
KEEL_BENCH(ui_visual_raster_classic) {
    measureVisual(state, visual::StylePreset::Classic, true);
}
KEEL_BENCH(ui_visual_raster_neon) {
    measureVisual(state, visual::StylePreset::Neon, true);
}
KEEL_BENCH(ui_visual_raster_art_brut) {
    measureVisual(state, visual::StylePreset::ArtBrut, true);
}
KEEL_BENCH(ui_visual_record_empty) {
    DisplayList list;
    state.setItems(1);
    state.measure([&]() noexcept {
        list.clear();
        bench::doNotOptimize(list.size());
    });
}
