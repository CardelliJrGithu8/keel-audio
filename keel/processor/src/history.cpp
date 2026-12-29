#include <keel/processor/history.hpp>

#include <keel/base/mutex.hpp>

#include <utility>

namespace keel::processor {

// ---- Edit ----------------------------------------------------------------------------------------

History::Edit::Edit(History& history, std::string label, state::Tree before)
    : history_(&history), label_(std::move(label)), before_(std::move(before)) {
    ++history_->editing_;
}

History::Edit::Edit(Edit&& other) noexcept
    : history_(std::exchange(other.history_, nullptr)), label_(std::move(other.label_)), before_(std::move(other.before_)) {}

History::Edit& History::Edit::operator=(Edit&& other) noexcept {
    if (this != &other) {
        abandon();
        history_ = std::exchange(other.history_, nullptr);
        label_ = std::move(other.label_);
        before_ = std::move(other.before_);
    }
    return *this;
}

History::Edit::~Edit() { abandon(); }

void History::Edit::abandon() noexcept {
    if (history_ != nullptr) {
        --history_->editing_;
        history_ = nullptr;
    }
}

bool History::Edit::commit() {
    if (history_ == nullptr) {
        return false;
    }
    History* history = history_;
    history_ = nullptr;
    --history->editing_;
    state::Tree after = history->snapshot();
    if (after == before_) {
        return false; // nothing happened between the brackets
    }
    history->record(std::move(label_), std::move(before_), std::move(after));
    return true;
}

// ---- History -------------------------------------------------------------------------------------

History::History(Instance& instance, std::size_t limit) : instance_(&instance), limit_(limit == 0 ? 1 : limit) {
    const std::uint32_t count = instance_->values().size();
    shadow_.resize(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        shadow_[i] = instance_->values().get(i);
    }
    instance_->values().addListener(this);
}

History::~History() { instance_->values().removeListener(this); }

std::string_view History::undoLabel() const noexcept { return undo_.empty() ? std::string_view{} : undo_.back().label; }

std::string_view History::redoLabel() const noexcept { return redo_.empty() ? std::string_view{} : redo_.back().label; }

History::StepKind History::undoKind() const noexcept {
    return undo_.empty() ? StepKind::Parameter : undo_.back().kind;
}

state::Tree History::snapshot() const {
    // The undo context (state_context.hpp): as full as a project for everything a person can undo,
    // without what they cannot, such as a recorded take, which a product leaves out of it and keeps
    // when a load in the same context does not carry it. A preset context would be too narrow - it
    // restores no NotInPresets parameter - and a project too wide: two copies of every take per step.
    state::Tree tree;
    base::LockGuard lock(instance_->controlMutex());
    instance_->save(tree, StateContext::Undo);
    return tree;
}

void History::clear() noexcept {
    const bool had = !undo_.empty() || !redo_.empty();
    undo_.clear();
    redo_.clear();
    if (had) {
        changed();
    }
}

History::Observer History::addObserver(std::function<void()> callback) {
    if (!callback) {
        return 0;
    }
    const Observer id = nextObserver_++;
    watchers_.push_back(Watcher{id, std::move(callback)});
    return id;
}

void History::removeObserver(Observer observer) noexcept {
    for (std::size_t i = 0; i < watchers_.size(); ++i) {
        if (watchers_[i].id == observer) {
            watchers_.erase(watchers_.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
    }
}

void History::changed() {
    // A copy, because a watcher may add or drop one while it is being told.
    const std::vector<Watcher> watching = watchers_;
    for (const Watcher& watcher : watching) {
        watcher.callback();
    }
}

void History::closeOpenStep() noexcept {
    if (!undo_.empty()) {
        undo_.back().open = false;
    }
}

void History::push(Step step) {
    // A new step is a new future: whatever had been undone can no longer be put back.
    redo_.clear();
    undo_.push_back(std::move(step));
    if (undo_.size() > limit_) {
        undo_.erase(undo_.begin());
    }
    changed();
}

void History::record(std::string label, state::Tree before, state::Tree after) {
    Step step;
    step.kind = StepKind::State;
    step.label = std::move(label);
    step.stateBefore = std::move(before);
    step.stateAfter = std::move(after);
    closeOpenStep();
    push(std::move(step));
}

History::Edit History::edit(std::string_view label) {
    if (!recording_) {
        return {};
    }
    closeOpenStep();
    return Edit(*this, std::string(label), snapshot());
}

void History::apply(const Step& step, bool forward) {
    applying_ = true;
    if (step.kind == StepKind::Parameter) {
        // Through the bridge, so the host hears it exactly as it hears a knob, and so the audio
        // side sees it by the path every other edit takes. Bracketed, because a host is told a
        // value between the beginning and the end of an edit and not outside one: VST3 says so in
        // as many words, and an unbracketed performEdit is a protocol violation.
        const float value = forward ? step.after : step.before;
        instance_->bridge().beginGesture(step.param);
        instance_->bridge().set(step.param, value);
        instance_->bridge().endGesture(step.param);
        if (step.param < shadow_.size()) {
            shadow_[step.param] = value;
        }
    } else {
        // Instance::load does not lock for itself; the adapters lock around the host's entry
        // points, and an undo from the editor is an entry point of its own.
        // Only what the step changed goes back: a parameter both snapshots hold at one value is left
        // where it is now, so a bypass or automation the host set since the step stays put.
        const state::Tree& to = forward ? step.stateAfter : step.stateBefore;
        const state::Tree& from = forward ? step.stateBefore : step.stateAfter;
        {
            base::LockGuard lock(instance_->controlMutex());
            static_cast<void>(instance_->loadStep(to, from));
        }
        const std::uint32_t count = instance_->values().size();
        for (std::uint32_t i = 0; i < count && i < shadow_.size(); ++i) {
            shadow_[i] = instance_->values().get(i);
        }
        // Instance::load(Tree) leaves the dirty flag alone, unlike the byte paths, so the state
        // that no longer matches what was saved is marked here.
        instance_->bridge().markDirty();
    }
    applying_ = false;
}

bool History::undo() {
    if (undo_.empty()) {
        return false;
    }
    Step step = std::move(undo_.back());
    undo_.pop_back();
    apply(step, false);
    redo_.push_back(std::move(step));
    changed();
    return true;
}

bool History::redo() {
    if (redo_.empty()) {
        return false;
    }
    Step step = std::move(redo_.back());
    redo_.pop_back();
    apply(step, true);
    step.open = false;
    undo_.push_back(std::move(step));
    if (undo_.size() > limit_) {
        undo_.erase(undo_.begin());
    }
    changed();
    return true;
}

// ---- what the value store tells it ----------------------------------------------------------------

void History::parameterChanged(std::uint32_t param, float plain, params::EditSource source) {
    if (param >= shadow_.size()) {
        return;
    }
    const float before = shadow_[param];
    shadow_[param] = plain;
    if (applying_ || !recording_ || editing()) {
        return; // its own doing, switched off, or inside a bracket that will record the whole thing
    }
    if (source != params::EditSource::Control) {
        // Automation is the host's business and a preset load is recorded as the load itself.
        return;
    }
    if (before == plain) {
        return;
    }
    if (!undo_.empty()) {
        Step& last = undo_.back();
        if (last.open && last.kind == StepKind::Parameter && last.param == param) {
            // The same gesture, still moving. Nothing observable changed - the step is already
            // there and still named the same - so no watcher is told and no label is rebuilt.
            last.after = plain;
            return;
        }
    }
    Step step;
    step.kind = StepKind::Parameter;
    step.param = param;
    step.before = before;
    step.after = plain;
    step.label = instance_->values().table().at(param).name;
    step.open = instance_->values().gestureActive(param);
    closeOpenStep();
    push(std::move(step));
}

void History::gestureChanged(std::uint32_t param, bool active) {
    static_cast<void>(active);
    // A boundary on the open step's own parameter closes it, whichever way it went: the gesture
    // that was extending it is over, and a new one starts a step of its own. A boundary on another
    // parameter closes it too, because two things moving at once are two steps, not one.
    closeOpenStep();
    static_cast<void>(param);
}

} // namespace keel::processor
