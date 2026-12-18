// Frame cost of widget-like scenes on the platform's hardware backend (docs/UI_DESIGN.md §6):
// display list to instances, submission, and GPU completion. At the end, an editor's computed
// pictures drawn as rectangles and as images, on the software backend.

#include <keel/base/platform.hpp>
#include <keel/bench/bench.hpp>
#include <keel/image/image.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/paint/image_store.hpp>
#include <keel/ui/paint/painter.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <numbers>
#include <vector>

#if KEEL_OS_WINDOWS
#include <windows.h> // timeBeginPeriod, loaded from winmm at run time (FineTimer)
#endif

using namespace keel;
using namespace keel::ui;

namespace {

struct Scene {
    base::NonRealtime nrt;
    std::unique_ptr<gpu::Renderer> renderer;
    std::unique_ptr<gpu::RenderTarget> target;
    DisplayList list;
    std::vector<Path> arcs; ///< two per cell, reused across frames
    std::vector<Path> waves; ///< the wave bands of addWaves()
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t columns = 0;
    std::uint32_t rows = 0;
    float phase = 0.0f;

    bool init(std::uint32_t w, std::uint32_t h, std::uint32_t cols, std::uint32_t rws, gpu::RendererOptions options = {}) {
        width = w;
        height = h;
        columns = cols;
        rows = rws;
        auto created = gpu::Renderer::create(nrt, options);
        if (!created.ok()) {
            return false;
        }
        renderer = std::move(created.value());
        auto t = renderer->createOffscreenTarget(w, h);
        if (!t.ok()) {
            return false;
        }
        target = std::move(t.value());
        arcs.resize(static_cast<std::size_t>(cols) * rws * 2);
        std::printf("  (%s)\n", renderer->adapterName());
        return true;
    }

    /// One "widget cell" per grid slot: panel, gradient face, knob with a value arc, a label bar.
    void record(bool animate) {
        list.clear();
        Painter p(list, {0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height)});
        p.fillRect({0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height)}, Color::hexRgb(0x1e2229));
        const float cw = static_cast<float>(width) / static_cast<float>(columns);
        const float ch = static_cast<float>(height) / static_cast<float>(rows);
        const Paint face = Paint::linear({0.0f, 0.0f}, {0.0f, ch}, {{0.0f, Color::hexRgb(0x4a5568)}, {1.0f, Color::hexRgb(0x2d3748)}});
        StrokeStyle arc;
        arc.width = 4.0f;
        arc.cap = LineCap::Round;
        std::uint32_t index = 0;
        for (std::uint32_t r = 0; r < rows; ++r) {
            for (std::uint32_t c = 0; c < columns; ++c, ++index) {
                p.save();
                p.translate(static_cast<float>(c) * cw, static_cast<float>(r) * ch);
                p.fillRoundedRect({{4.0f, 4.0f, cw - 8.0f, ch - 8.0f}, 8.0f}, face);
                p.strokeRoundedRect({{4.0f, 4.0f, cw - 8.0f, ch - 8.0f}, 8.0f}, StrokeStyle{1.0f}, Color::hexRgb(0x718096));
                const Point center{cw * 0.5f, ch * 0.45f};
                const float radius = std::min(cw, ch) * 0.25f;
                p.fillCircle(center, radius, Color::hexRgb(0x374151));
                const float value = animate ? 0.5f + 0.5f * std::sin(phase + static_cast<float>(index) * 0.3f)
                                            : static_cast<float>(index % 7) / 6.0f;
                Path& track = arcs[static_cast<std::size_t>(index) * 2];
                track.clear();
                track.addArc(center, radius + 6.0f, std::numbers::pi_v<float> * 0.75f, std::numbers::pi_v<float> * 1.5f);
                p.strokePath(track, arc, Color::hexRgb(0x111827));
                Path& val = arcs[static_cast<std::size_t>(index) * 2 + 1];
                val.clear();
                val.addArc(center, radius + 6.0f, std::numbers::pi_v<float> * 0.75f, std::numbers::pi_v<float> * 1.5f * value);
                p.strokePath(val, arc, Color::hexRgb(0xf59e0b));
                p.fillRoundedRect({{cw * 0.2f, ch * 0.8f, cw * 0.6f, ch * 0.12f}, 3.0f}, Color::hexRgb(0x111827));
                p.restore();
            }
        }
        if (animate) {
            phase += 0.05f;
        }
    }

    /// `count` full-width filled wave bands, each a coverage mask of about width x 300 pixels:
    /// what waveform, spectrum and envelope displays cost the atlas at 4K (M23).
    void addWaves(int count) {
        Painter p(list, {0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height)});
        waves.resize(static_cast<std::size_t>(count));
        const float bandHeight = static_cast<float>(height) / static_cast<float>(count);
        for (int k = 0; k < count; ++k) {
            const float top = static_cast<float>(k) * bandHeight + 20.0f;
            const float bottom = top + std::min(300.0f, bandHeight - 40.0f);
            std::vector<Point> pts;
            for (std::uint32_t x = 0; x <= width; x += 2) {
                pts.push_back({static_cast<float>(x), top + (bottom - top) * (0.5f + 0.45f * std::sin(static_cast<float>(x) * 0.013f +
                                                                                                 static_cast<float>(k)))});
            }
            pts.push_back({static_cast<float>(width), bottom});
            pts.push_back({0.0f, bottom});
            Path& wave = waves[static_cast<std::size_t>(k)];
            wave.clear();
            wave.addPolyline(pts, true);
            p.fillPath(wave, Color::hexRgb(0x38bdf8));
        }
    }
};

} // namespace

KEEL_BENCH(ui_gpu_frame_4k_static) {
    Scene scene;
    if (!scene.init(3840, 2160, 24, 12)) {
        return;
    }
    scene.record(false);
    gpu::RenderParams params;
    state.setItems(scene.list.size());
    state.measure([&]() noexcept {
        static_cast<void>(scene.renderer->render(scene.list, *scene.target, params));
        scene.renderer->finish();
    });
    std::printf("  (4k static: %u instances, %u rasterisations in the last frame)\n",
                scene.renderer->lastFrameStats().instances, scene.renderer->lastFrameStats().rasterizations);
}

/// The static 4K scene plus six full-width wave-band masks (about 6.9 M coverage pixels a frame):
/// the atlas the target asks for (4 096) holds them in its transient half.
KEEL_BENCH(ui_gpu_frame_4k_six_waveforms) {
    Scene scene;
    if (!scene.init(3840, 2160, 24, 12, {})) {
        return;
    }
    scene.record(false);
    scene.addWaves(6);
    gpu::RenderParams params;
    state.setItems(scene.list.size());
    state.measure([&]() noexcept {
        static_cast<void>(scene.renderer->render(scene.list, *scene.target, params));
        scene.renderer->finish();
    });
    const gpu::FrameStats& s = scene.renderer->lastFrameStats();
    std::printf("  (%s: atlas %u, %u rasterisations, %u spills, %u resets, %u rebuilds, %.1f MB of coverage uploaded, %u rectangles and %u tiles, build %.2f ms, submit %.2f ms in the last frame)\n",
                "4k six waveforms", s.coverageAtlasSize, s.rasterizations, s.atlasSpills, s.atlasResets, s.atlasRebuilds,
                static_cast<double>(s.coverageBytesUploaded) / 1048576.0, s.interiorRects, s.coverageTiles, s.buildMillis, s.submitMillis);
}

/// The same frame with the bands as dense masks (tile sides 0, the pre-M33 path): 6.9 M coverage
/// pixels rasterised, uploaded and filled from the atlas every frame.
KEEL_BENCH(ui_gpu_frame_4k_six_waveforms_dense) {
    gpu::RendererOptions dense;
    dense.coverageTileWidth = 0;
    dense.coverageTileHeight = 0;
    Scene scene;
    if (!scene.init(3840, 2160, 24, 12, dense)) {
        return;
    }
    scene.record(false);
    scene.addWaves(6);
    gpu::RenderParams params;
    state.setItems(scene.list.size());
    state.measure([&]() noexcept {
        static_cast<void>(scene.renderer->render(scene.list, *scene.target, params));
        scene.renderer->finish();
    });
    const gpu::FrameStats& s = scene.renderer->lastFrameStats();
    std::printf("  (%s: atlas %u, %u rasterisations, %u spills, %.1f MB of coverage uploaded, build %.2f ms, submit %.2f ms in the last frame)\n",
                "4k six waveforms, dense", s.coverageAtlasSize, s.rasterizations, s.atlasSpills, static_cast<double>(s.coverageBytesUploaded) / 1048576.0,
                s.buildMillis, s.submitMillis);
}

/// The same frame with the atlas pinned at 2 048 (the pre-M23 page): the bands spill the transient
/// half, force resets and rebuild the frame, which is what the growth above avoids.
KEEL_BENCH(ui_gpu_frame_4k_six_waveforms_pinned_2048) {
    gpu::RendererOptions pinned;
    pinned.coverageAtlasMaxSize = 2048;
    Scene scene;
    if (!scene.init(3840, 2160, 24, 12, pinned)) {
        return;
    }
    scene.record(false);
    scene.addWaves(6);
    gpu::RenderParams params;
    state.setItems(scene.list.size());
    state.measure([&]() noexcept {
        static_cast<void>(scene.renderer->render(scene.list, *scene.target, params));
        scene.renderer->finish();
    });
    const gpu::FrameStats& s = scene.renderer->lastFrameStats();
    std::printf("  (%s: atlas %u, %u rasterisations, %u spills, %u resets, %u rebuilds, %.1f MB of coverage uploaded in the last frame)\n",
                "4k six waveforms, atlas pinned at 2048", s.coverageAtlasSize, s.rasterizations, s.atlasSpills, s.atlasResets, s.atlasRebuilds,
                static_cast<double>(s.coverageBytesUploaded) / 1048576.0);
}

KEEL_BENCH(ui_gpu_frame_4k_animated) {
    Scene scene;
    if (!scene.init(3840, 2160, 24, 12)) {
        return;
    }
    gpu::RenderParams params;
    state.setItems(24 * 12);
    state.measure([&]() noexcept {
        scene.record(true);
        static_cast<void>(scene.renderer->render(scene.list, *scene.target, params));
        scene.renderer->finish();
    });
    const gpu::FrameStats& s = scene.renderer->lastFrameStats();
    std::printf("  (4k animated: %u rasterisations, %u atlas resets, %u rebuilds, %u refusals in the last frame)\n",
                s.rasterizations, s.atlasResets, s.atlasRebuilds, s.atlasRefusals);
}

KEEL_BENCH(ui_gpu_frame_1080p_static) {
    Scene scene;
    if (!scene.init(1920, 1080, 12, 6)) {
        return;
    }
    scene.record(false);
    gpu::RenderParams params;
    state.setItems(scene.list.size());
    state.measure([&]() noexcept {
        static_cast<void>(scene.renderer->render(scene.list, *scene.target, params));
        scene.renderer->finish();
    });
}

KEEL_BENCH(ui_gpu_frame_4k_one_cell_region) {
    Scene scene;
    if (!scene.init(3840, 2160, 24, 12)) {
        return;
    }
    scene.record(false);
    gpu::RenderParams params;
    static_cast<void>(scene.renderer->render(scene.list, *scene.target, params));
    scene.renderer->finish();
    // One knob animates: the list is re-recorded whole, as a scene does, but only its cell is
    // cleared, drawn and (in a window) presented.
    const float cw = 3840.0f / 24.0f;
    const float ch = 2160.0f / 12.0f;
    params.region = Rect{cw * 5.0f, ch * 3.0f, cw, ch};
    state.setItems(1);
    state.measure([&]() noexcept {
        scene.record(true);
        static_cast<void>(scene.renderer->render(scene.list, *scene.target, params));
        scene.renderer->finish();
    });
    std::printf("  (one cell: %u instances drawn of %u commands, %u rasterisations)\n",
                scene.renderer->lastFrameStats().instances, scene.renderer->lastFrameStats().commands,
                scene.renderer->lastFrameStats().rasterizations);
}

KEEL_BENCH(ui_gpu_frame_4k_one_row_region) {
    Scene scene;
    if (!scene.init(3840, 2160, 24, 12)) {
        return;
    }
    scene.record(false);
    gpu::RenderParams params;
    static_cast<void>(scene.renderer->render(scene.list, *scene.target, params));
    scene.renderer->finish();
    // A row of 24 cells (a meter strip, say) changes every frame.
    const float ch = 2160.0f / 12.0f;
    params.region = Rect{0.0f, ch * 3.0f, 3840.0f, ch};
    state.setItems(24);
    state.measure([&]() noexcept {
        scene.record(true);
        static_cast<void>(scene.renderer->render(scene.list, *scene.target, params));
        scene.renderer->finish();
    });
    std::printf("  (one row: %u instances drawn, %u rasterisations)\n", scene.renderer->lastFrameStats().instances,
                scene.renderer->lastFrameStats().rasterizations);
}

/// The CPU side of the six-waveform frame: the six band masks rasterised and uploaded, no GPU wait.
KEEL_BENCH(ui_gpu_build_only_4k_six_waveforms) {
    Scene scene;
    if (!scene.init(3840, 2160, 24, 12)) {
        return;
    }
    scene.record(false);
    scene.addWaves(6);
    gpu::RenderParams params;
    state.setItems(scene.list.size());
    state.measure([&]() noexcept { static_cast<void>(scene.renderer->render(scene.list, *scene.target, params)); });
    scene.renderer->finish();
}

/// The CPU side of the dense edition, for the M33 comparison.
KEEL_BENCH(ui_gpu_build_only_4k_six_waveforms_dense) {
    gpu::RendererOptions dense;
    dense.coverageTileWidth = 0;
    dense.coverageTileHeight = 0;
    Scene scene;
    if (!scene.init(3840, 2160, 24, 12, dense)) {
        return;
    }
    scene.record(false);
    scene.addWaves(6);
    gpu::RenderParams params;
    state.setItems(scene.list.size());
    state.measure([&]() noexcept { static_cast<void>(scene.renderer->render(scene.list, *scene.target, params)); });
    scene.renderer->finish();
}

KEEL_BENCH(ui_gpu_build_only_4k_static) {
    Scene scene;
    if (!scene.init(3840, 2160, 24, 12)) {
        return;
    }
    scene.record(false);
    gpu::RenderParams params;
    state.setItems(scene.list.size());
    // Submission and build without waiting for the GPU: the CPU side of a frame.
    state.measure([&]() noexcept { static_cast<void>(scene.renderer->render(scene.list, *scene.target, params)); });
    scene.renderer->finish();
}

// ---- an editor's computed pictures: rectangles against an image ---------------------------------
//
// Spectral Scrambler's two spectrogram panels (products/spectralscrambler/docs/KEEL_AUDIT.md §2.1),
// as its editor lays them out: 928 x 88 dips each in a 960 x 948 editor, the plot inset by 3, showing
// a 256 x 96 grid of bytes through a 48-step heat map. Drawn two ways: as the product draws them
// until now - the plot filled with the floor colour, then one rectangle per run of equal colour
// along each row - and as one image per panel. The grid is synthetic (a decaying harmonic note over
// a noise floor, deterministic) with its floor set so that the two panels need about the 1 900 and
// 2 527 rectangles the product measured with a piano note; the counts are printed. Everything else
// in the editor is left out, so what differs between the two is the panels alone. Software backend
// (WARP), as the product's editor-shot tool and every test renders; scale 1.
//
// A FRAME ON WARP THAT IS WAITED FOR LASTS A SCHEDULER TICK AT THE DEFAULT TIMER RESOLUTION. The
// wait for WARP's workers sleeps on the system timer, so at Windows' default 15.6 ms every frame
// here measured 15.5 to 15.7 ms, an empty one included, whatever it drew (2026-09-25). The frame
// benchmarks therefore ask for a 1 ms resolution while they run (FineTimer), which is what a player
// or a DAW process usually has, and what they measure is then the drawing: an empty 960 x 948 frame
// is the baseline.

namespace {

/// Asks for a 1 ms system timer while it lives and gives it back after. winmm is loaded at run time
/// so that no benchmark target gains a link dependency for it; without it the frames run at the
/// default resolution and say so. Only Windows has the question.
class FineTimer {
public:
#if KEEL_OS_WINDOWS
    FineTimer() {
        module_ = LoadLibraryW(L"winmm.dll");
        if (module_ != nullptr) {
            begin_ = reinterpret_cast<Period>(reinterpret_cast<void*>(GetProcAddress(module_, "timeBeginPeriod")));
            end_ = reinterpret_cast<Period>(reinterpret_cast<void*>(GetProcAddress(module_, "timeEndPeriod")));
        }
        held_ = begin_ != nullptr && end_ != nullptr && begin_(1) == 0;
        if (!held_) {
            std::printf("  (no 1 ms timer: frames that wait for WARP measure the scheduler's tick)\n");
        }
    }
    ~FineTimer() {
        if (held_) {
            static_cast<void>(end_(1));
        }
        if (module_ != nullptr) {
            FreeLibrary(module_);
        }
    }
#else
    FineTimer() = default;
#endif
    FineTimer(const FineTimer&) = delete;
    FineTimer& operator=(const FineTimer&) = delete;

private:
#if KEEL_OS_WINDOWS
    using Period = unsigned(__stdcall*)(unsigned);
    HMODULE module_ = nullptr;
    Period begin_ = nullptr;
    Period end_ = nullptr;
    bool held_ = false;
#endif
};

constexpr int kGridCols = 256;
constexpr int kGridRows = 96;
constexpr int kHeatSteps = 48;

struct GridRun {
    std::uint16_t column = 0;
    std::uint16_t count = 0;
    std::uint8_t row = 0;
    std::uint8_t step = 0;
};

/// Bytes of a spectrogram, row 0 the lowest band: a C4 with 40 partials decaying over the 256
/// columns (higher ones faster), log-spaced bands from 40 Hz to 20 kHz, -72..0 dB mapped to 0..255,
/// over a noise floor that steps between -58.5 and -54 dB with probability `flip` per column (a
/// linear congruential generator, so every run draws the same grid). The switches are what make
/// the floor rows' runs: 0.05 gives 1 931 rectangles, 0.08 with seed 2 gives 2 505.
std::vector<std::uint8_t> syntheticSpectrogram(double flip, std::uint32_t seed) {
    std::vector<std::uint8_t> grid(static_cast<std::size_t>(kGridCols) * kGridRows);
    std::uint32_t lcg = seed;
    for (int r = 0; r < kGridRows; ++r) {
        const double lo = 40.0 * std::pow(500.0, static_cast<double>(r) / kGridRows);
        const double hi = 40.0 * std::pow(500.0, static_cast<double>(r + 1) / kGridRows);
        bool raised = false;
        for (int c = 0; c < kGridCols; ++c) {
            const double seconds = static_cast<double>(c) / kGridCols * 4.0;
            double db = -80.0;
            for (int k = 1; k <= 40; ++k) {
                const double f = 261.63 * k;
                if (f >= lo && f < hi) {
                    db = std::max(db, -5.0 * std::log2(static_cast<double>(k)) - seconds * (5.0 + 1.5 * k));
                }
            }
            lcg = lcg * 1664525u + 1013904223u;
            if (static_cast<double>(lcg >> 8) / 16777216.0 < flip) {
                raised = !raised;
            }
            db = std::max(db, raised ? -54.0 : -58.5);
            grid[static_cast<std::size_t>(r) * kGridCols + static_cast<std::size_t>(c)] =
                static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround((db + 72.0) / 72.0 * 255.0)), 0, 255));
        }
    }
    return grid;
}

/// The product's SpectrogramView::setSpectrogram: runs of equal colour along each row, the floor
/// step left to the plot's fill.
void runsOf(const std::vector<std::uint8_t>& grid, std::vector<GridRun>& runs) {
    runs.clear();
    for (int r = 0; r < kGridRows; ++r) {
        const std::uint8_t* row = grid.data() + static_cast<std::size_t>(r) * kGridCols;
        int c = 0;
        while (c < kGridCols) {
            const int step = row[c] * kHeatSteps / 256;
            int end = c + 1;
            while (end < kGridCols && row[end] * kHeatSteps / 256 == step) {
                ++end;
            }
            if (step > 0) {
                runs.push_back(GridRun{static_cast<std::uint16_t>(c), static_cast<std::uint16_t>(end - c),
                                       static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(step)});
            }
            c = end;
        }
    }
}

struct SpectrogramPanels {
    base::NonRealtime nrt;
    std::unique_ptr<gpu::Renderer> renderer;
    std::unique_ptr<gpu::RenderTarget> target;
    std::shared_ptr<ImageStore> store = std::make_shared<ImageStore>();
    DisplayList list;
    std::array<Color, kHeatSteps> heat{};
    std::array<std::vector<std::uint8_t>, 2> grids;
    std::array<std::vector<GridRun>, 2> runs;
    std::array<image::Image, 2> pictures;
    std::array<ImageId, 2> ids{};
    static constexpr float kEditorWidth = 960.0f;
    static constexpr float kEditorHeight = 948.0f;

    bool init() {
        gpu::RendererOptions options;
        options.backend = gpu::Backend::Software;
        auto created = gpu::Renderer::create(nrt, options);
        if (!created.ok()) {
            return false;
        }
        renderer = std::move(created.value());
        auto t = renderer->createOffscreenTarget(static_cast<std::uint32_t>(kEditorWidth), static_cast<std::uint32_t>(kEditorHeight));
        if (!t.ok()) {
            return false;
        }
        target = std::move(t.value());
        // Dark, through violet and amber, to near white: the shape of the product's map.
        const Color floor = Color::hexRgb(0x14161a);
        const Color middle = Color::hexRgb(0x6d28d9);
        const Color amber = Color::hexRgb(0xf59e0b);
        const Color top = Color::hexRgb(0xfff7e0);
        for (int s = 0; s < kHeatSteps; ++s) {
            const float v = (static_cast<float>(s) + 0.5f) / static_cast<float>(kHeatSteps);
            heat[static_cast<std::size_t>(s)] = v < 0.45f  ? Color::lerp(floor, middle, v / 0.45f)
                                                : v < 0.8f ? Color::lerp(middle, amber, (v - 0.45f) / 0.35f)
                                                           : Color::lerp(amber, top, (v - 0.8f) / 0.2f);
        }
        heat[0] = floor;
        grids[0] = syntheticSpectrogram(0.05, 1u);
        grids[1] = syntheticSpectrogram(0.08, 2u);
        for (std::size_t p = 0; p < 2; ++p) {
            runsOf(grids[p], runs[p]);
            pictures[p].reset(kGridCols, kGridRows, image::PixelFormat::Rgba8);
            fillPicture(p);
            auto id = store->create(pictures[p]);
            if (!id.ok()) {
                return false;
            }
            ids[p] = id.value();
        }
        list.setImageStore(store);
        std::printf("  (software: %s; panels of %zu and %zu rectangles, or two 256 x 96 images)\n", renderer->adapterName(),
                    runs[0].size(), runs[1].size());
        return true;
    }

    /// What an image-drawing panel does with a new grid: the heat map applied once per cell, the top
    /// band in the first row.
    void fillPicture(std::size_t p) {
        for (int r = 0; r < kGridRows; ++r) {
            const std::uint8_t* row = grids[p].data() + static_cast<std::size_t>(r) * kGridCols;
            std::uint8_t* out = pictures[p].row(static_cast<std::uint32_t>(kGridRows - 1 - r));
            for (int c = 0; c < kGridCols; ++c) {
                const Color& h = heat[static_cast<std::size_t>(row[c] * kHeatSteps / 256)];
                out[c * 4 + 0] = static_cast<std::uint8_t>(h.r * 255.0f + 0.5f);
                out[c * 4 + 1] = static_cast<std::uint8_t>(h.g * 255.0f + 0.5f);
                out[c * 4 + 2] = static_cast<std::uint8_t>(h.b * 255.0f + 0.5f);
                out[c * 4 + 3] = 255;
            }
        }
    }

    [[nodiscard]] static Rect box(std::size_t p) noexcept { return {16.0f, 180.0f + 104.0f * static_cast<float>(p), 928.0f, 88.0f}; }

    /// Both panels as the product paints them now, into the reused list.
    void recordRectangles() {
        list.clear();
        Painter painter(list, {0.0f, 0.0f, kEditorWidth, kEditorHeight});
        for (std::size_t p = 0; p < 2; ++p) {
            const Rect panel = box(p);
            painter.fillRoundedRect(panel, 6.0f, Color::hexRgb(0x1f232a));
            const Rect plot = panel.inset(3.0f, 3.0f);
            painter.fillRect(plot, heat[0]);
            const float cw = plot.width / static_cast<float>(kGridCols);
            const float rh = plot.height / static_cast<float>(kGridRows);
            const float overlapX = std::min(0.5f, cw * 0.5f);
            const float overlapY = std::min(0.5f, rh * 0.5f);
            painter.save();
            painter.clipRect(plot);
            for (const GridRun& run : runs[p]) {
                const float x = plot.x + cw * static_cast<float>(run.column);
                const float y = plot.y + rh * static_cast<float>(kGridRows - 1 - static_cast<int>(run.row));
                painter.fillRect(Rect(x, y, cw * static_cast<float>(run.count) + overlapX, rh + overlapY), heat[run.step]);
            }
            painter.restore();
            painter.strokeRoundedRect({panel, 6.0f}, StrokeStyle{1.0f}, Color::hexRgb(0x3a3f48));
        }
    }

    /// Both panels as images.
    void recordImages() {
        list.clear();
        Painter painter(list, {0.0f, 0.0f, kEditorWidth, kEditorHeight});
        for (std::size_t p = 0; p < 2; ++p) {
            const Rect panel = box(p);
            painter.fillRoundedRect(panel, 6.0f, Color::hexRgb(0x1f232a));
            painter.drawImage(ids[p], panel.inset(3.0f, 3.0f), {0.0f, 0.0f, static_cast<float>(kGridCols), static_cast<float>(kGridRows)});
            painter.strokeRoundedRect({panel, 6.0f}, StrokeStyle{1.0f}, Color::hexRgb(0x3a3f48));
        }
    }

    void render(bool wait) {
        gpu::RenderParams params;
        params.clearColor = Color::hexRgb(0x14161a);
        static_cast<void>(renderer->render(list, *target, params));
        if (wait) {
            renderer->finish();
        }
    }
};

} // namespace

/// Recording both panels as rectangles: the product's paint() today.
KEEL_BENCH(ui_gpu_spectrogram_panels_rects_record) {
    SpectrogramPanels panels;
    if (!panels.init()) {
        return;
    }
    state.setItems(panels.runs[0].size() + panels.runs[1].size());
    state.measure([&]() noexcept { panels.recordRectangles(); });
    std::printf("  (%zu commands)\n", panels.list.size());
}

/// Recording both panels as images.
KEEL_BENCH(ui_gpu_spectrogram_panels_image_record) {
    SpectrogramPanels panels;
    if (!panels.init()) {
        return;
    }
    state.setItems(2);
    state.measure([&]() noexcept { panels.recordImages(); });
    std::printf("  (%zu commands)\n", panels.list.size());
}

/// The frame with nothing in it: the 960 x 948 target cleared, submitted and finished. The baseline
/// the two frames below are read against.
KEEL_BENCH(ui_gpu_spectrogram_panels_empty_frame) {
    const FineTimer timer;
    SpectrogramPanels panels;
    if (!panels.init()) {
        return;
    }
    panels.list.clear();
    state.setItems(1);
    state.measure([&]() noexcept { panels.render(true); });
}

/// The whole frame of the rectangles, recorded, built, submitted and finished: WARP rasterises on the
/// CPU, so this is what the frame costs the machine.
KEEL_BENCH(ui_gpu_spectrogram_panels_rects_frame) {
    const FineTimer timer;
    SpectrogramPanels panels;
    if (!panels.init()) {
        return;
    }
    state.setItems(1);
    state.measure([&]() noexcept {
        panels.recordRectangles();
        panels.render(true);
    });
    std::printf("  (%u instances; the last frame's build %.3f ms, submit %.3f ms)\n", panels.renderer->lastFrameStats().instances,
                panels.renderer->lastFrameStats().buildMillis, panels.renderer->lastFrameStats().submitMillis);
}

/// The whole frame of the images.
KEEL_BENCH(ui_gpu_spectrogram_panels_image_frame) {
    const FineTimer timer;
    SpectrogramPanels panels;
    if (!panels.init()) {
        return;
    }
    state.setItems(1);
    state.measure([&]() noexcept {
        panels.recordImages();
        panels.render(true);
    });
    std::printf("  (%u instances; the last frame's build %.3f ms, submit %.3f ms)\n", panels.renderer->lastFrameStats().instances,
                panels.renderer->lastFrameStats().buildMillis, panels.renderer->lastFrameStats().submitMillis);
}

/// A new render arrives, a few times a minute: both grids become pictures again - the product's
/// runs rebuilt, then the frame.
KEEL_BENCH(ui_gpu_spectrogram_panels_rects_new_grids) {
    const FineTimer timer;
    SpectrogramPanels panels;
    if (!panels.init()) {
        return;
    }
    state.setItems(1);
    state.measure([&]() noexcept {
        runsOf(panels.grids[0], panels.runs[0]);
        runsOf(panels.grids[1], panels.runs[1]);
        panels.recordRectangles();
        panels.render(true);
    });
}

/// The same for images: the heat map applied to both bitmaps, both updated in the store, and the
/// frame, which writes both into the atlas and uploads them.
KEEL_BENCH(ui_gpu_spectrogram_panels_image_new_grids) {
    const FineTimer timer;
    SpectrogramPanels panels;
    if (!panels.init()) {
        return;
    }
    state.setItems(1);
    state.measure([&]() noexcept {
        for (std::size_t p = 0; p < 2; ++p) {
            panels.fillPicture(p);
            static_cast<void>(panels.store->update(panels.ids[p], panels.pictures[p]));
        }
        panels.recordImages();
        panels.render(true);
    });
    std::printf("  (%u images uploaded in the last frame)\n", panels.renderer->lastFrameStats().imagesUploaded);
}
