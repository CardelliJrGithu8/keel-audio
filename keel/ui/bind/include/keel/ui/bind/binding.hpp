#pragma once

#include <keel/params/id.hpp>
#include <keel/params/value_store.hpp>
#include <keel/processor/control_bridge.hpp>
#include <keel/processor/feeds.hpp>
#include <keel/processor/history.hpp>
#include <keel/processor/instance.hpp>
#include <keel/ui/bind/appearance.hpp>
#include <keel/ui/bind/editor_sizing.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/text/font.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/dropdown.hpp>
#include <keel/ui/widgets/meter.hpp>

#include <cstdint>
#include <memory>
#include <vector>

// Binding widgets to a processor instance (docs/UI_DESIGN.md §12, R-UI-06): edits travel
// through `processor::ControlBridge` with gesture brackets, host and preset changes come back
// through the bridge's snapshot polling, and meters read `processor::Feeds` mailboxes. The UI
// never touches the instance's audio side. Threads: Control (UI thread).

namespace keel::ui {

class ParameterBinder final : public params::Listener {
public:
    explicit ParameterBinder(processor::ControlBridge& bridge);
    ~ParameterBinder() override;
    ParameterBinder(const ParameterBinder&) = delete;
    ParameterBinder& operator=(const ParameterBinder&) = delete;

    /// Binds a range control to a parameter: the control takes the parameter's name, current
    /// value, default, step count and text formatting; its edits go to the bridge.
    bool bind(RangeControl& control, std::uint32_t param);
    bool bind(RangeControl& control, params::Id id);
    /// Binds a toggle to a boolean or two-step parameter.
    bool bind(Toggle& toggle, std::uint32_t param);
    bool bind(Toggle& toggle, params::Id id);
    /// Binds a dropdown to a stepped parameter (discrete, enumerated or boolean): the options are
    /// the table's text for every step, the title the parameter's name.
    bool bind(Dropdown& dropdown, std::uint32_t param);
    bool bind(Dropdown& dropdown, params::Id id);
    void unbind(Element& element);
    /// The scene the bound controls live in. With it, a control removed from the tree and destroyed
    /// without unbind() is noticed rather than written through: each binding keeps the identity M42
    /// mints for every element, and a binding whose identity no longer names anything is dropped.
    /// Without it the binder behaves as it always did, which is what a test binding controls that
    /// belong to no scene relies on.
    void setSurface(std::shared_ptr<SemanticSurface> surface);

    /// Consumes the newest audio-side snapshot and reflects host changes into the controls.
    /// Returns true when a bound control changed.
    bool poll();
    [[nodiscard]] std::size_t bindingCount() const noexcept { return bindings_.size(); }
    [[nodiscard]] processor::ControlBridge& bridge() noexcept { return *bridge_; }

    void parameterChanged(std::uint32_t param, float plain, params::EditSource source) override;

private:
    struct Binding {
        std::uint32_t param = 0;
        RangeControl* range = nullptr;
        Toggle* toggle = nullptr;
        Dropdown* dropdown = nullptr;
        SemanticId id; ///< what the pointer beside it is, so a dead one can be told apart
    };
    void push(const Binding& binding, float plain);
    /// Whether a binding's control is still there. True when there is no surface or the binding
    /// carries no identity - a control bound before it joined a scene - so nothing that worked
    /// before this existed stops working.
    [[nodiscard]] bool live(const Binding& binding) const noexcept;
    /// Drops the bindings whose controls have gone.
    void prune();
    [[nodiscard]] float normalizedOf(std::uint32_t param, float plain) const noexcept;

    processor::ControlBridge* bridge_;
    std::shared_ptr<SemanticSurface> surface_;
    std::vector<Binding> bindings_;
    bool changed_ = false;
};

class MeterBinder {
public:
    explicit MeterBinder(processor::Feeds& feeds) noexcept : feeds_(&feeds) {}
    void bind(Meter& meter);
    void unbind(Meter& meter);
    /// Reads the newest meter sample and updates the bound meters; true when one arrived.
    bool poll();

private:
    processor::Feeds* feeds_;
    std::vector<Meter*> meters_;
    processor::MeterSample sample_;
};

/// An editor for one instance: owns the scene and the binders, polls the instance on request.
/// Products derive from it and build their tree in `build()`; adapters and the standalone shell
/// host the scene in a window and call `poll()` at a modest rate (about 30 Hz).
class Editor {
public:
    Editor(const base::NonRealtime& nrt, processor::Instance& instance, text::FontLibrary& fonts);
    virtual ~Editor() = default;
    Editor(const Editor&) = delete;
    Editor& operator=(const Editor&) = delete;

    [[nodiscard]] Scene& scene() noexcept { return scene_; }
    [[nodiscard]] processor::Instance& instance() noexcept { return *instance_; }
    [[nodiscard]] ParameterBinder& parameters() noexcept { return parameters_; }
    [[nodiscard]] MeterBinder& meters() noexcept { return meters_; }
    /// What the person did, and can take back (docs/UNDO.md). The editor records parameter changes
    /// by itself and answers Ctrl+Z, Ctrl+Y and Ctrl+Shift+Z wherever the focus is; a product
    /// brackets its own broader changes with `history().edit(...)`. The history lasts as long as
    /// this editor.
    [[nodiscard]] processor::History& history() noexcept { return history_; }
    [[nodiscard]] text::FontLibrary& fonts() noexcept { return *fonts_; }
    /// The appearances the product offers and the one the person chose (docs/VISUAL_SYSTEM.md §11).
    /// A product offers them at the top of build(), so its tree is built in the chosen one, and puts
    /// an AppearancePicker where a person will find it. A product that offers none is unchanged.
    [[nodiscard]] Appearance& appearance() noexcept { return appearance_; }
    /// Keeps the person's choice of appearance for this product, per person
    /// (interfacePreferencesFileFor), and puts on the scene the one they kept. The side that opens the
    /// editor for a person calls it once, after makeEditor and before sizing the window, because
    /// another appearance can want another size: the plug-in adapters and the standalone shell. A
    /// test never does, so no test reads what a person chose.
    void rememberAppearance(const base::NonRealtime& nrt);

    /// Builds the element tree; called once by `makeEditor` after construction.
    virtual void build() = 0;
    /// The size the tree wants in device-independent pixels.
    [[nodiscard]] Size preferredSize();
    /// Reflects host-side parameter changes and new meter samples into the tree, then calls
    /// `onPoll()`. Re-entry is refused: `onPoll()` runs inside this call, so nothing it reaches may
    /// poll again (see `onPoll`).
    void poll();

    /// How the editor may be resized (docs/UI_DESIGN.md §12); a product sets it in build(). Fixed
    /// until it does, which is the size every editor had before resizing existed.
    void setSizePolicy(const SizePolicy& policy) noexcept { sizePolicy_ = policy; }
    [[nodiscard]] const SizePolicy& sizePolicy() const noexcept { return sizePolicy_; }
    /// Asks whoever hosts the editor for another size, for a size menu or a button in the product's
    /// own interface: a layout in device-independent pixels (Reflow) or a magnification (Zoom). The
    /// host decides, and may refuse; the editor sees the outcome as a new scene size.
    void requestLayoutSize(Size layout);
    void requestZoom(float zoom);

protected:
    /// Called at the end of every `poll()`, after the parameter and meter binders have run: where a
    /// product reads the feeds no binder covers - `Feeds::voices`, `Feeds::product`,
    /// `Feeds::deadlines` - and writes what it finds into its own widgets. The instance is
    /// `instance()`, so a voice count is
    /// `processor::VoiceInfo v; if (instance().feeds().voices.read(v)) { label->setText(...); }`.
    ///
    /// `poll()` itself stays non-virtual on purpose: an override that forgot to call the base would
    /// leave the parameter and meter binders unpolled, and the failure - a host's automation no
    /// longer moving the controls - would look nothing like its cause. EARTHQUAKE's E15 drew no
    /// voice count at all because this hook did not exist (2026-09-19).
    ///
    /// **THIS HOOK IS REACHED FROM `poll()`, SO WHAT IT CALLS MUST NOT POLL.** A product arriving
    /// here from the permanently-animating workaround usually has a `refresh()` that calls `poll()`
    /// itself - which was correct while the animating element was the only caller, and is
    /// `poll() -> onPoll() -> refresh() -> poll()` as soon as this hook takes over. High Wired
    /// Nerves' test binary died of a stack overflow at the first test that polled, from a clean
    /// build with no warning (2026-09-21). `poll()` now refuses re-entry rather than recursing, so
    /// the symptom is a readout that does not update instead of a host process that vanishes.
    ///
    /// **NEVER TAKE `Instance::controlMutex()` HERE, OR IN ANYTHING THIS REACHES.** `poll()` runs on
    /// the host's main thread. In VST3 the adapter's editor timer holds that mutex around the whole of
    /// `poll()`; in CLAP and the standalone app nothing holds it there, because every Control call
    /// they make already runs on the main thread. A product's own data that `onPoll` shares with
    /// another thread needs a lock of its own, or an atomic. LODESTONE 0.3 took the control mutex
    /// here, worked in its offscreen tests and crashed Live (Codex, 2026-10-02). Since 2026-10-05 a
    /// `base::Mutex` locked again by its holder stops with a message saying so instead.
    virtual void onPoll() {}

private:
    processor::Instance* instance_;
    text::FontLibrary* fonts_;
    SizePolicy sizePolicy_;
    bool polling_ = false; ///< poll() refuses re-entry: see onPoll()
    // The history is declared before the scene, so it is destroyed after it. An element inside the
    // tree may be watching the history - ui::HistoryBar drops its observer in its destructor - and
    // the tree comes apart when the scene does. The other order lets a widget's destructor run
    // against a History that has already gone.
    processor::History history_;
    // The appearance is declared before the scene for the same reason: an AppearancePicker in the
    // tree removes its observer when the tree comes apart, so the appearance must still be there.
    // It only keeps the scene's address until the scene is built.
    Appearance appearance_;
    Scene scene_;
    ParameterBinder parameters_;
    MeterBinder meters_;
};

template <class E, class... Args>
std::unique_ptr<Editor> makeEditor(const base::NonRealtime& nrt, processor::Instance& instance, text::FontLibrary& fonts,
                                   Args&&... args) {
    auto editor = std::make_unique<E>(nrt, instance, fonts, static_cast<Args&&>(args)...);
    editor->build();
    return editor;
}

} // namespace keel::ui
