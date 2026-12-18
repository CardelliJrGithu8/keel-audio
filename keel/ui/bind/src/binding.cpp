#include <keel/ui/bind/binding.hpp>

#include <keel/base/assert.hpp>
#include <keel/params/mapping.hpp>
#include <keel/params/spec.hpp>
#include <keel/params/table.hpp>

#include <algorithm>
#include <cmath>
#include <string>

namespace keel::ui {

// ---- ParameterBinder ---------------------------------------------------------------------------

ParameterBinder::ParameterBinder(processor::ControlBridge& bridge) : bridge_(&bridge) { bridge_->addListener(this); }

ParameterBinder::~ParameterBinder() { bridge_->removeListener(this); }

float ParameterBinder::normalizedOf(std::uint32_t param, float plain) const noexcept {
    return bridge_->table().at(param).mapping.toNormalized(plain);
}

bool ParameterBinder::bind(RangeControl& control, std::uint32_t param) {
    const params::Table& table = bridge_->table();
    if (param >= table.size()) {
        return false;
    }
    const params::Spec& spec = table.at(param);
    unbind(control);
    control.setTitle(spec.name);
    const params::Mapping& mapping = spec.mapping;
    const bool stepped = mapping.kind == params::MappingKind::Discrete || mapping.kind == params::MappingKind::Enum ||
                         mapping.kind == params::MappingKind::Bool;
    control.setSteps(stepped ? mapping.steps : 0u);
    control.setDefaultValue(mapping.toNormalized(spec.defaultPlain));
    // What an assistive technology is told the control's range is. The mapping is the only thing
    // that knows the curve, so it does the converting: a screen reader then hears "3000" out of
    // "20 to 20000" rather than "0.5", and agrees with the text beside the knob.
    control.setPlainRange(RangeControl::PlainRange{mapping.toPlain(0.0f), mapping.toPlain(1.0f),
                                                   [bridgePtr = bridge_, param](float normalized) {
                                                       return bridgePtr->table().at(param).mapping.toPlain(normalized);
                                                   },
                                                   [bridgePtr = bridge_, param](float plain) {
                                                       return bridgePtr->table().at(param).mapping.toNormalized(plain);
                                                   }});
    processor::ControlBridge* bridge = bridge_;
    control.setFormatter([bridge, param](float normalized) {
        const float plain = bridge->table().at(param).mapping.toPlain(normalized);
        char text[64];
        const std::size_t n = bridge->format(param, plain, text, sizeof(text));
        return std::string(text, std::min(n, sizeof(text) - 1));
    });
    control.setValue(bridge_->getNormalized(param));
    control.setOnGestureBegin([bridge, param] { bridge->beginGesture(param); });
    control.setOnGestureEnd([bridge, param] { bridge->endGesture(param); });
    control.setOnChange([bridge, param](float normalized) { bridge->setNormalized(param, normalized); });
    bindings_.push_back(Binding{param, &control, nullptr, nullptr, control.semanticId()});
    return true;
}

bool ParameterBinder::bind(RangeControl& control, params::Id id) {
    const auto index = bridge_->table().indexOf(id);
    return index.has_value() && bind(control, *index);
}

bool ParameterBinder::bind(Toggle& toggle, std::uint32_t param) {
    const params::Table& table = bridge_->table();
    if (param >= table.size()) {
        return false;
    }
    const params::Spec& spec = table.at(param);
    unbind(toggle);
    toggle.setText(spec.name);
    toggle.setChecked(bridge_->getNormalized(param) >= 0.5f);
    processor::ControlBridge* bridge = bridge_;
    toggle.setOnChange([bridge, param](bool on) {
        bridge->beginGesture(param);
        bridge->setNormalized(param, on ? 1.0f : 0.0f);
        bridge->endGesture(param);
    });
    bindings_.push_back(Binding{param, nullptr, &toggle, nullptr, toggle.semanticId()});
    return true;
}

bool ParameterBinder::bind(Toggle& toggle, params::Id id) {
    const auto index = bridge_->table().indexOf(id);
    return index.has_value() && bind(toggle, *index);
}

bool ParameterBinder::bind(Dropdown& dropdown, std::uint32_t param) {
    const params::Table& table = bridge_->table();
    if (param >= table.size()) {
        return false;
    }
    const params::Spec& spec = table.at(param);
    const params::Mapping& mapping = spec.mapping;
    if (!mapping.isStepped()) {
        return false;
    }
    unbind(dropdown);
    dropdown.setTitle(spec.name);
    std::vector<std::string> options;
    const int steps = static_cast<int>(mapping.stepCount());
    options.reserve(static_cast<std::size_t>(std::max(steps, 0)));
    for (int i = 0; i < steps; ++i) {
        char text[64];
        const std::size_t n = bridge_->format(param, mapping.plainOfStep(i), text, sizeof(text));
        options.emplace_back(text, std::min(n, sizeof(text) - 1));
    }
    dropdown.setOptions(std::move(options));
    dropdown.setSelected(static_cast<std::size_t>(std::max(mapping.stepOf(bridge_->getNormalized(param)), 0)));
    processor::ControlBridge* bridge = bridge_;
    dropdown.setOnChange([bridge, param](std::size_t index) {
        bridge->beginGesture(param);
        bridge->setNormalized(param, bridge->table().at(param).mapping.normalizedOfStep(static_cast<int>(index)));
        bridge->endGesture(param);
    });
    bindings_.push_back(Binding{param, nullptr, nullptr, &dropdown, dropdown.semanticId()});
    return true;
}

bool ParameterBinder::bind(Dropdown& dropdown, params::Id id) {
    const auto index = bridge_->table().indexOf(id);
    return index.has_value() && bind(dropdown, *index);
}

void ParameterBinder::setSurface(std::shared_ptr<SemanticSurface> surface) { surface_ = std::move(surface); }

bool ParameterBinder::live(const Binding& binding) const noexcept {
    return surface_ == nullptr || !binding.id.valid() || surface_->alive(binding.id);
}

void ParameterBinder::prune() {
    const auto it = std::remove_if(bindings_.begin(), bindings_.end(), [this](const Binding& b) { return !live(b); });
    bindings_.erase(it, bindings_.end());
}

void ParameterBinder::unbind(Element& element) {
    const auto it = std::remove_if(bindings_.begin(), bindings_.end(), [&element](const Binding& b) {
        return b.range == &element || b.toggle == &element || b.dropdown == &element;
    });
    bindings_.erase(it, bindings_.end());
}

void ParameterBinder::push(const Binding& binding, float plain) {
    const float normalized = normalizedOf(binding.param, plain);
    if (binding.range != nullptr) {
        if (binding.range->gestureActive()) {
            return; // the user is editing: do not fight the echo of their own edit
        }
        if (binding.range->value() != normalized) {
            binding.range->setValue(normalized);
            changed_ = true;
        }
    }
    if (binding.toggle != nullptr) {
        const bool on = normalized >= 0.5f;
        if (binding.toggle->checked() != on) {
            binding.toggle->setChecked(on);
            changed_ = true;
        }
    }
    if (binding.dropdown != nullptr) {
        const auto step = static_cast<std::size_t>(std::max(bridge_->table().at(binding.param).mapping.stepOfPlain(plain), 0));
        if (binding.dropdown->selected() != step) {
            binding.dropdown->setSelected(step);
            changed_ = true;
        }
    }
}

void ParameterBinder::parameterChanged(std::uint32_t param, float plain, params::EditSource source) {
    static_cast<void>(source);
    for (const Binding& b : bindings_) {
        // A control the product removed without unbinding is skipped rather than written through:
        // the host's own automation arrives here, so this is the path a dangling pointer would be
        // reached from while nobody was looking.
        if (b.param == param && live(b)) {
            push(b, plain);
        }
    }
}

bool ParameterBinder::poll() {
    changed_ = false;
    prune();
    static_cast<void>(bridge_->poll());
    return changed_;
}

// ---- MeterBinder ---------------------------------------------------------------------------------

void MeterBinder::bind(Meter& meter) {
    unbind(meter);
    meters_.push_back(&meter);
}

void MeterBinder::unbind(Meter& meter) {
    const auto it = std::find(meters_.begin(), meters_.end(), &meter);
    if (it != meters_.end()) {
        meters_.erase(it);
    }
}

bool MeterBinder::poll() {
    if (!feeds_->meters.read(sample_)) {
        return false;
    }
    const std::span<const float> peaks(sample_.peak, std::min<std::size_t>(sample_.channels, processor::MeterSample::kMaxChannels));
    for (Meter* m : meters_) {
        m->setLevels(peaks);
    }
    return true;
}

// ---- Editor ----------------------------------------------------------------------------------------

Editor::Editor(const base::NonRealtime& nrt, processor::Instance& instance, text::FontLibrary& fonts)
    : instance_(&instance), fonts_(&fonts), history_(instance), appearance_(scene_), scene_(&fonts), parameters_(instance.bridge()),
      meters_(instance.feeds()) {
    // The binder holds raw pointers to the controls a product bound; the scene's surface is what
    // lets it tell a control that has gone from one that is still there.
    parameters_.setSurface(scene_.semanticSurface());
    static_cast<void>(nrt);
    // Undo belongs to the editor, not to whichever element happens to be focused, so it answers
    // keys no element wanted (docs/UNDO.md). A text field editing its own text keeps its own
    // Ctrl+Z, because it consumes the key before the scene gets this far.
    scene_.setShortcutHandler([this](const KeyEvent& event) {
        if (event.kind != KeyKind::Down || !(event.modifiers.control || event.modifiers.command)) {
            return false;
        }
        if (event.key == Key::Z) {
            return event.modifiers.shift ? history_.redo() : history_.undo();
        }
        if (event.key == Key::Y && !event.modifiers.shift) {
            return history_.redo();
        }
        return false;
    });
    // What the person's system asks reaches the appearance (docs/VISUAL_SYSTEM.md §15). The
    // observer is never removed: the scene, and the observer with it, goes before the appearance.
    static_cast<void>(scene_.addSystemObserver([this] { appearance_.followSystem(scene_.systemPreferences()); }));
}

void Editor::rememberAppearance(const base::NonRealtime& nrt) {
    const processor::Spec& spec = instance_->spec();
    appearance_.remember(nrt, interfacePreferencesFileFor(spec.vendor != nullptr ? spec.vendor : "", spec.name != nullptr ? spec.name : ""));
}

Size Editor::preferredSize() {
    scene_.layoutIfNeeded();
    return scene_.root().measure(BoxConstraints::loose({4096.0f, 4096.0f}));
}

void Editor::requestLayoutSize(Size layout) {
    if (sizePolicy_.resizing != Resizing::Reflow || !(layout.width > 0.0f) || !(layout.height > 0.0f)) {
        return;
    }
    // The host link speaks the client area in device-independent pixels; the adapter holds the
    // request to the policy and turns it into the host's own unit.
    instance_->host().requestResize(static_cast<std::uint32_t>(std::lround(layout.width)), static_cast<std::uint32_t>(std::lround(layout.height)));
}

void Editor::requestZoom(float zoom) {
    if (sizePolicy_.resizing != Resizing::Zoom || !(zoom > 0.0f) || !std::isfinite(zoom)) {
        return;
    }
    const Size preferred = preferredSize();
    instance_->host().requestResize(static_cast<std::uint32_t>(std::lround(preferred.width * zoom)),
                                    static_cast<std::uint32_t>(std::lround(preferred.height * zoom)));
}

void Editor::poll() {
    // RE-ENTRY IS REFUSED RATHER THAN ALLOWED TO BLOW THE STACK. `onPoll()` is reached FROM here, so
    // anything it calls must not poll: a product moving off the permanently-animating workaround
    // typically has a refresh() that called poll() itself - correct while the element was the only
    // caller, and `poll() -> onPoll() -> refresh() -> poll()` the moment the hook takes over. High
    // Wired Nerves' test binary died of a stack overflow (0xC00000FD) at the first test that polled,
    // with a clean build and no warning of any kind, and every product that built that workaround has
    // the same shape waiting for it (2026-09-21).
    //
    // The guard is not only for the assertion: the early return keeps Release builds out of the
    // recursion too, so the failure is a readout that does not update rather than a host process that
    // disappears.
    if (polling_) {
        KEEL_ASSERT(!"Editor::poll() re-entered: onPoll() must not call anything that polls");
        return;
    }
    polling_ = true;
    static_cast<void>(parameters_.poll());
    static_cast<void>(meters_.poll());
    onPoll();
    polling_ = false;
}

} // namespace keel::ui
