#pragma once

#include <keel/params/value_store.hpp>
#include <keel/processor/instance.hpp>
#include <keel/state/tree.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// Undo and redo for what a person did in a product's editor (docs/UNDO.md): turned a knob, loaded a
// preset, connected a modulation route. It watches one instance's parameters and restores one
// instance's state, and whoever constructs it decides how long it lasts: `ui::Editor` holds one, so
// in a plugin today the history lasts as long as the open window.
//
// A step is one of two things, because a product's state changes in two shapes. A parameter the
// person moved is a value: the history records it by itself, straight from the value store, and a
// continuous gesture (a knob dragged across the screen) collapses into the one step it looked like.
// Anything broader - a preset loaded, a modulation matrix edited, several parameters set at once -
// is bracketed by whoever does it, and the history keeps the state before and after.
//
// What the host does is not the person's to undo: values that arrive as automation are not recorded,
// and neither are the values a preset load applies, because the load itself is the step. Undoing
// sets values back through the bridge, so the host hears them exactly as it hears a knob, and a
// state step puts back only the parameters it changed, so a bypass or automation the host set after
// it stays (Instance::loadStep).
//
// Threads: Control (the UI thread, or the host's main thread under the instance's control mutex).
// Nothing here runs on the audio thread, and nothing here is realtime.

namespace keel::processor {

class History final : private params::Listener {
public:
    /// What a step describes.
    enum class StepKind : std::uint8_t {
        Parameter, ///< one parameter, the value before and after
        State,     ///< a change too broad for one value: the whole state before and after
    };

    /// Steps kept before the oldest is dropped. A parameter step costs a few dozen bytes; a state
    /// step costs two copies of what the product writes for StateContext::Undo, so a product holding
    /// something large - recorded audio - leaves it out of that context, or every preset stepped
    /// through keeps two copies of it.
    static constexpr std::size_t kDefaultLimit = 128;

    /// The bracket around a change too broad to be one parameter. It takes the state when it is
    /// made and, on commit, the state as it then is; a bracket that is dropped without committing
    /// records nothing, so a cancelled dialog costs nothing. Committing a change that left the
    /// state as it found it also records nothing.
    class Edit {
    public:
        Edit() noexcept = default;
        ~Edit();
        Edit(const Edit&) = delete;
        Edit& operator=(const Edit&) = delete;
        Edit(Edit&& other) noexcept;
        Edit& operator=(Edit&& other) noexcept;

        /// Records the step. False when nothing changed, when the bracket was already committed, or
        /// when it belongs to no history.
        bool commit();
        /// Gives up without recording.
        void abandon() noexcept;
        [[nodiscard]] bool active() const noexcept { return history_ != nullptr; }

    private:
        friend class History;
        Edit(History& history, std::string label, state::Tree before);

        History* history_ = nullptr;
        std::string label_;
        state::Tree before_;
    };

    /// Watches `instance`'s parameters for the rest of its life; the instance must outlive it.
    explicit History(Instance& instance, std::size_t limit = kDefaultLimit);
    ~History() override;
    History(const History&) = delete;
    History& operator=(const History&) = delete;

    // ---- what can be undone ---------------------------------------------------------------------
    [[nodiscard]] bool canUndo() const noexcept { return !undo_.empty(); }
    [[nodiscard]] bool canRedo() const noexcept { return !redo_.empty(); }
    /// What undoing would take back ("Cutoff", "Load preset"); empty when there is nothing.
    [[nodiscard]] std::string_view undoLabel() const noexcept;
    [[nodiscard]] std::string_view redoLabel() const noexcept;
    [[nodiscard]] std::size_t undoDepth() const noexcept { return undo_.size(); }
    [[nodiscard]] std::size_t redoDepth() const noexcept { return redo_.size(); }
    [[nodiscard]] std::size_t limit() const noexcept { return limit_; }

    /// Takes back the newest step; false when there is none. What it does becomes redoable.
    bool undo();
    /// Puts back the newest undone step; false when there is none.
    bool redo();
    /// Forgets everything. The host loading a session is the reason this exists: the state it sets
    /// is a new starting point, and the steps that led to the old one no longer describe anything.
    void clear() noexcept;

    // ---- recording ------------------------------------------------------------------------------
    /// Brackets a change too broad to be one parameter (docs/UNDO.md).
    [[nodiscard]] Edit edit(std::string_view label);
    /// Whether a bracket is open. Parameter changes inside one are left to it rather than recorded
    /// by themselves, so a preset load is one step and not a hundred.
    [[nodiscard]] bool editing() const noexcept { return editing_ > 0; }
    /// Stops and restarts recording, for a product doing something the person did not ask for.
    void setRecording(bool recording) noexcept { recording_ = recording; }
    [[nodiscard]] bool recording() const noexcept { return recording_; }

    /// Called after anything changes what canUndo, canRedo or the labels report, so an editor can
    /// enable its controls. Runs on the Control thread. Several parts of an editor listen at once -
    /// the buttons, and whatever else a step can change under - so each keeps the token it is given
    /// and hands it back when it goes.
    using Observer = std::uint32_t;
    Observer addObserver(std::function<void()> callback);
    void removeObserver(Observer observer) noexcept;

    /// The kind of the step undo would take back, for a product that wants to say more about it.
    [[nodiscard]] StepKind undoKind() const noexcept;

private:
    struct Step {
        StepKind kind = StepKind::Parameter;
        std::string label;
        std::uint32_t param = 0;
        float before = 0.0f;
        float after = 0.0f;
        state::Tree stateBefore;
        state::Tree stateAfter;
        /// While a gesture is open on this parameter, the next value extends this step instead of
        /// starting another one.
        bool open = false;
    };

    void parameterChanged(std::uint32_t param, float plain, params::EditSource source) override;
    void gestureChanged(std::uint32_t param, bool active) override;

    void push(Step step);
    void apply(const Step& step, bool forward);
    void closeOpenStep() noexcept;
    void changed();
    [[nodiscard]] state::Tree snapshot() const;
    void record(std::string label, state::Tree before, state::Tree after);

    Instance* instance_;
    std::size_t limit_;
    std::vector<Step> undo_;
    std::vector<Step> redo_;
    std::vector<float> shadow_; ///< the value before the change a listener is being told about
    bool recording_ = true;
    bool applying_ = false; ///< while undo or redo sets values, so its own edits are not recorded
    int editing_ = 0;
    struct Watcher {
        Observer id = 0;
        std::function<void()> callback;
    };
    std::vector<Watcher> watchers_;
    Observer nextObserver_ = 1;
};

} // namespace keel::processor
