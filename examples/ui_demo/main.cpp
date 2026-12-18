// keel-ui-demo: the reference chain's editor in a standalone window, or rendered to PNG files.
//
//   keel-ui-demo [--poly]             opens the editor; the chain runs offline so the meter moves
//   keel-ui-demo [--poly] --screenshot out.png [scale]
//                                     renders the editor once at `scale` and writes the image
//   --poly                            the poly synth and its editor (M16) instead of the chain
//   --browser                         (with --poly) opens the preset browser before showing or rendering
//   --mseg                            (with --poly) opens the MSEG editor for the synth's MSEG source
//   --appearance <id>                 (with --poly) the synth's "dark", "light", a visual system's id
//                                     ("toy", "brut", "glass" ...) or "high-contrast"
//
// The window keeps the person's choice of appearance, as a plug-in or the standalone shell does
// (docs/VISUAL_SYSTEM.md §11); a screenshot never reads it, so what it renders is what was asked.
//
// Ring 7 (examples). The audio part is offline here: ROADMAP M7 brings devices and a standalone
// shell; this demo exists to look at and interact with the UI (docs/UI_DESIGN.md §13).

#include <keel/examples/poly_synth.hpp>
#include <keel/examples/poly_synth_editor.hpp>
#include <keel/examples/reference_chain.hpp>
#include <keel/examples/reference_chain_editor.hpp>
#include <keel/events/event.hpp>
#include <keel/image/image.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/platform/window.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string_view>

using namespace keel;

namespace {

struct Link final : public processor::HostLink {};

/// Runs the chain offline on every tick so that the meter shows the signal.
class Driver final : public ui::platform::WindowListener {
public:
    Driver(processor::testing::Host& host, ui::Editor& editor) : host_(&host), editor_(&editor) {}

    void onTick(ui::platform::Window& window) override {
        static_cast<void>(window);
        for (int i = 0; i < 4; ++i) {
            static_cast<void>(host_->process(512, position_));
            position_ += 512;
        }
        editor_->poll();
    }

private:
    processor::testing::Host* host_;
    ui::Editor* editor_;
    base::SamplePosition position_ = 0;
};

int screenshot(const base::NonRealtime& nrt, ui::Editor& editor, ui::text::FontLibrary& fonts, const char* path, float scale) {
    ui::gpu::RendererOptions options;
    options.backend = ui::gpu::Backend::Software;
    auto renderer = ui::gpu::Renderer::create(nrt, options);
    if (!renderer.ok()) {
        std::fprintf(stderr, "keel-ui-demo: no renderer: %s\n", renderer.error().message);
        return 3;
    }
    renderer.value()->setGlyphRasterizer(&fonts.rasterizer());
    const ui::Size size = editor.preferredSize();
    editor.scene().setSize(size);
    static_cast<void>(editor.scene().frame(0.0));
    editor.poll();
    static_cast<void>(editor.scene().frame(0.1));
    ui::DisplayList list;
    static_cast<void>(editor.scene().paint(list));
    const auto width = static_cast<std::uint32_t>(std::ceil(size.width * scale));
    const auto height = static_cast<std::uint32_t>(std::ceil(size.height * scale));
    auto target = renderer.value()->createOffscreenTarget(width, height);
    if (!target.ok()) {
        return 3;
    }
    ui::gpu::RenderParams params;
    params.scale = scale;
    params.clearColor = editor.scene().theme().color(ui::theme::kColorBackground);
    if (!renderer.value()->render(list, *target.value(), params).ok()) {
        return 3;
    }
    auto pixels = renderer.value()->readback(*target.value());
    if (!pixels.ok() || !image::savePng(nrt, path, pixels.value()).ok()) {
        std::fprintf(stderr, "keel-ui-demo: could not write %s\n", path);
        return 3;
    }
    const ui::gpu::FrameStats& stats = renderer.value()->lastFrameStats();
    std::printf("wrote %s (%u x %u at %.2fx): %u commands, %u instances, %u draw calls, build %.2f ms\n", path, width, height,
                static_cast<double>(scale), stats.commands, stats.instances, stats.drawCalls, stats.buildMillis);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    base::NonRealtime nrt;
    Link link;
    auto fonts = ui::text::FontLibrary::create(nrt);
    if (!fonts.ok()) {
        std::fprintf(stderr, "keel-ui-demo: fonts: %s\n", fonts.error().message);
        return 2;
    }
    const bool poly = argc >= 2 && std::strcmp(argv[1], "--poly") == 0;
    if (poly) {
        --argc;
        ++argv;
    }
    const bool browser = argc >= 2 && std::strcmp(argv[1], "--browser") == 0;
    if (browser) {
        --argc;
        ++argv;
    }
    const bool mseg = argc >= 2 && std::strcmp(argv[1], "--mseg") == 0;
    if (mseg) {
        --argc;
        ++argv;
    }
    const char* appearance = nullptr;
    if (argc >= 3 && std::strcmp(argv[1], "--appearance") == 0) {
        appearance = argv[2];
        argc -= 2;
        argv += 2;
    }
    processor::testing::Host host(nrt, poly ? processor::Instance::create<examples::PolySynth>(nrt, link)
                                            : processor::Instance::create<examples::ReferenceChain>(nrt, link));
    if (!host.configure(48000.0, 512).ok()) {
        std::fprintf(stderr, "keel-ui-demo: configure failed\n");
        return 2;
    }
    std::unique_ptr<ui::Editor> editor = poly ? ui::makeEditor<examples::PolySynthEditor>(nrt, host.instance(), *fonts.value())
                                              : ui::makeEditor<examples::ReferenceChainEditor>(nrt, host.instance(), *fonts.value());
    if (poly && browser) {
        static_cast<examples::PolySynthEditor&>(*editor).presetBar()->openBrowser();
    }
    if (poly && mseg) {
        if (ui::MatrixPanel* panel = static_cast<examples::PolySynthEditor&>(*editor).matrixPanel()) {
            panel->sourceList().selectFromUser(examples::PolySynth::kMseg);
            panel->editSelectedSource();
        }
    }
    if (poly) {
        // A held chord so the synth's meter shows a level.
        events::NoteId note;
        note.port = 0;
        note.channel = 0;
        for (const int key : {48, 55, 64}) {
            note.key = static_cast<std::int16_t>(key);
            static_cast<void>(host.eventsIn().push(events::Event::makeNoteOn(0, note, 0.8f)));
        }
    }

    const bool shot = argc >= 3 && std::strcmp(argv[1], "--screenshot") == 0;
    if (!shot) {
        // A window for a person: what their system asks and the appearance they chose, before the
        // size. A screenshot reads neither, so it draws the same on every machine.
        editor->scene().setSystemPreferences(ui::platform::systemPreferences());
        editor->rememberAppearance(nrt);
    }
    if (appearance != nullptr && !editor->appearance().choose(std::string_view(appearance))) {
        std::fprintf(stderr, "keel-ui-demo: no appearance called %s\n", appearance);
        return 2;
    }
    if (shot) {
        const float scale = argc >= 4 ? static_cast<float>(std::atof(argv[3])) : 1.0f;
        for (int i = 0; i < 8; ++i) {
            static_cast<void>(host.process(512, static_cast<base::SamplePosition>(i) * 512)); // so the meter has a level
        }
        return screenshot(nrt, *editor, *fonts.value(), argv[2], scale > 0.0f ? scale : 1.0f);
    }

    auto renderer = ui::gpu::Renderer::create(nrt, {});
    if (!renderer.ok()) {
        std::fprintf(stderr, "keel-ui-demo: no renderer: %s\n", renderer.error().message);
        return 3;
    }
    renderer.value()->setGlyphRasterizer(&fonts.value()->rasterizer());
    ui::platform::WindowOptions options;
    options.title = poly ? "Keel Poly Synth" : "Keel Reference Chain";
    options.size = editor->preferredSize();
    options.resizable = false;
    options.tickIntervalMs = 33;
    auto window = ui::platform::Window::create(nrt, options, editor->scene(), *renderer.value());
    if (!window.ok()) {
        std::fprintf(stderr, "keel-ui-demo: no window: %s\n", window.error().message);
        return 3;
    }
    Driver driver(host, *editor);
    window.value()->setListener(&driver);
    std::printf("keel-ui-demo: %s, %.0f x %.0f at %.2fx\n", renderer.value()->adapterName(),
                static_cast<double>(options.size.width), static_cast<double>(options.size.height),
                static_cast<double>(window.value()->scale()));
    std::printf("keel-ui-demo: file drops %s, file dialogs %s\n",
                window.value()->acceptsFileDrops() ? "on" : "off",
                editor->scene().fileDialogsAvailable() ? "on" : "off");
    ui::platform::runUntilClosed(*window.value());
    return 0;
}
