#include <keel/app/settings_sheet.hpp>

#if KEEL_HAS_UI

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <span>
#include <utility>

namespace keel::app {

namespace {

std::string rateText(double rate) {
    if (rate <= 0.0) {
        return "Device default";
    }
    char text[32];
    std::snprintf(text, sizeof(text), "%.0f Hz", rate);
    return text;
}

std::string bufferText(std::uint32_t frames) {
    if (frames == 0) {
        return "Device default";
    }
    char text[32];
    std::snprintf(text, sizeof(text), "%u frames", frames);
    return text;
}

template <class Info>
std::string deviceText(const Info& device) {
    return device.isDefault ? device.name + " (default)" : device.name;
}

/// New options only when their text changed: setting them closes a list that is open.
void offer(ui::Dropdown& dropdown, std::vector<std::string> options) {
    const std::span<const std::string> current = dropdown.options();
    if (!std::equal(current.begin(), current.end(), options.begin(), options.end())) {
        dropdown.setOptions(std::move(options));
    }
}

/// A row of controls sharing the width.
ui::Element& row(ui::Element& parent) {
    ui::Element& element = parent.emplace<ui::Element>();
    ui::LayoutStyle style = element.layout();
    style.direction = ui::FlexDirection::Row;
    style.gap = 8.0f;
    element.setLayout(style);
    return element;
}

template <class T>
T& grown(T& element) {
    ui::LayoutStyle style = element.layout();
    style.grow = 1.0f;
    style.basis = 0.0f;
    element.setLayout(style);
    return element;
}

template <class T>
std::size_t indexIn(const std::vector<T>& values, T value) {
    const auto found = std::find(values.begin(), values.end(), value);
    return found != values.end() ? static_cast<std::size_t>(found - values.begin()) : 0;
}

} // namespace

std::string windowTitle(std::string_view product, bool inputOff) {
    std::string title(product);
    if (inputOff) {
        title += " - input off (Ctrl+, to change)";
    }
    return title;
}

SettingsSheet::SettingsSheet(ui::Scene& scene, DeviceSettings& settings, std::string_view product) : scene_(&scene), settings_(&settings) {
    build(product);
    sync();
}

SettingsSheet::~SettingsSheet() {
    if (sheet_ != nullptr && sheet_->parent() != nullptr) {
        static_cast<void>(sheet_->parent()->remove(*sheet_));
    }
}

void SettingsSheet::build(std::string_view product) {
    sheet_ = &scene_->root().emplace<ui::Sheet>();
    sheet_->setId("keel.app.settings");
    ui::Panel& content = sheet_->content();
    ui::LayoutStyle style = content.layout();
    style.padding = ui::Edges::uniform(16.0f);
    style.gap = 10.0f;
    content.setLayout(style);

    content.emplace<ui::Label>("Audio and MIDI", ui::theme::kFontTitle);

    // The controls at their own heights in a view that scrolls, between the title and the status
    // line: an editor's window can be smaller than the sheet (a 342 x 265 one squashed every list
    // until its text was cut), and the sheet has to work in whatever window the product has.
    scroll_ = &content.emplace<ui::ScrollView>();
    // The wheel stays with the scroll: without the latch, a scroll that brings the Output or Input
    // menu under a resting pointer hands it the next notch, and the audio device changes mid-scroll.
    scroll_->setLatchesWheel(true);
    ui::LayoutStyle fill = scroll_->layout();
    fill.grow = 1.0f;
    fill.basis = 0.0f;
    fill.minHeight = 0.0f;
    scroll_->setLayout(fill);
    ui::Element& controls = scroll_->content();
    ui::LayoutStyle column = controls.layout();
    column.gap = 10.0f;
    column.padding = ui::Edges{0.0f, 0.0f, ui::ScrollView::kScrollbarWidth + 4.0f, 0.0f}; // clear of the scrollbar
    controls.setLayout(column);

    output_ = &controls.emplace<ui::Dropdown>();
    output_->setTitle("Output");
    output_->setOnChange([this](std::size_t index) {
        if (index < outputIds_.size()) {
            static_cast<void>(settings_->chooseOutput(outputIds_[index]));
        }
        sync();
    });

    input_ = &controls.emplace<ui::Dropdown>();
    input_->setTitle("Input");
    input_->setOnChange([this](std::size_t index) {
        if (index < inputIds_.size()) {
            static_cast<void>(settings_->chooseInput(inputIds_[index]));
        }
        sync();
    });

    std::string switchText = "Feed the input to ";
    switchText += product;
    inputSwitch_ = &controls.emplace<ui::Toggle>(std::move(switchText));
    inputSwitch_->setOnChange([this](bool on) {
        static_cast<void>(settings_->setInputEnabled(on));
        sync();
    });
    routing_ = &controls.emplace<ui::Label>("", ui::theme::kFontSmall, ui::theme::kColorTextMuted);

    ui::Element& format = row(controls);
    rate_ = &grown(format.emplace<ui::Dropdown>());
    rate_->setTitle("Sample rate");
    rate_->setOnChange([this](std::size_t index) {
        if (index < rates_.size()) {
            static_cast<void>(settings_->chooseSampleRate(rates_[index]));
        }
        sync();
    });
    buffer_ = &grown(format.emplace<ui::Dropdown>());
    buffer_->setTitle("Buffer");
    buffer_->setOnChange([this](std::size_t index) {
        if (index < buffers_.size()) {
            static_cast<void>(settings_->chooseBufferFrames(buffers_[index]));
        }
        sync();
    });

    exclusive_ = &controls.emplace<ui::Toggle>("Exclusive mode");
    exclusive_->setTooltip("The device's own format at its smallest buffer; other applications go silent while it runs");
    exclusive_->setOnChange([this](bool on) {
        static_cast<void>(settings_->chooseExclusive(on));
        sync();
    });

    ui::Element& midi = row(controls);
    midiIn_ = &grown(midi.emplace<ui::Dropdown>());
    midiIn_->setTitle("MIDI input");
    midiIn_->setOnChange([this](std::size_t index) {
        if (index < midiInIds_.size()) {
            static_cast<void>(settings_->chooseMidiInput(midiInIds_[index]));
        }
        sync();
    });
    midiOut_ = &grown(midi.emplace<ui::Dropdown>());
    midiOut_->setTitle("MIDI output");
    midiOut_->setOnChange([this](std::size_t index) {
        if (index < midiOutIds_.size()) {
            static_cast<void>(settings_->chooseMidiOutput(midiOutIds_[index]));
        }
        sync();
    });

    status_ = &content.emplace<ui::Label>("", ui::theme::kFontSmall, ui::theme::kColorTextMuted);

    ui::Element& buttons = row(content);
    ui::LayoutStyle end = buttons.layout();
    end.justify = ui::Justify::End;
    buttons.setLayout(end);
    buttons.emplace<ui::Button>("Done").setOnClick([this] { close(); });
}

void SettingsSheet::fit() {
    // As tall as the controls are, measured with the scene's own fonts: a fixed height, chosen from
    // a test's nominal metrics, made Spectral Scrambler's roomy window scroll a sheet that fitted.
    // The popup holds the panel to the window, and the controls scroll inside whatever it holds.
    ui::Panel& panel = sheet_->content();
    const float inner = kWidth - panel.layout().padding.horizontal();
    const float controls =
        scroll_->content().measure(ui::BoxConstraints::loose(ui::Size{inner, ui::BoxConstraints::kUnbounded})).height;
    const float rest = panel.measure(ui::BoxConstraints::loose(ui::Size{kWidth, ui::BoxConstraints::kUnbounded})).height;
    sheet_->setContentSize(ui::Size{kWidth, std::ceil(rest + controls)});
}

void SettingsSheet::open() {
    settings_->refresh();
    sync();
    fit();
    // The sheet opens from the window's menu or its shortcut, which the scene never sees, so the
    // pointer may still be resting on an editor element that is now under the sheet: its tooltip
    // appeared above the sheet in Spectral Scrambler's window. Let the pointer go, as leaving the
    // window would; the next move hovers what is on top.
    scene_->cancelPointer();
    sheet_->open();
}

void SettingsSheet::close() { sheet_->close(); }

void SettingsSheet::toggle() {
    if (isOpen()) {
        close();
    } else {
        open();
    }
}

bool SettingsSheet::isOpen() const noexcept { return sheet_->isOpen(); }

void SettingsSheet::sync() {
    const DeviceSettings& s = *settings_;

    std::vector<std::string> options{"The system's default"};
    outputIds_.assign(1, std::string());
    for (const devices::DeviceInfo& device : s.outputs()) {
        options.push_back(deviceText(device));
        outputIds_.push_back(device.id);
    }
    offer(*output_, std::move(options));
    output_->setSelected(static_cast<std::size_t>(s.outputIndex() + 1));

    options = {"None"};
    inputIds_.assign(1, std::string());
    for (const devices::DeviceInfo& device : s.inputs()) {
        options.push_back(deviceText(device));
        inputIds_.push_back(device.id);
    }
    offer(*input_, std::move(options));
    input_->setSelected(static_cast<std::size_t>(s.inputIndex() + 1));

    inputSwitch_->setVisible(s.takesAudioInput());
    inputSwitch_->setChecked(s.inputEnabled());
    std::string routing;
    for (const std::string& line : s.inputRouting()) {
        routing += routing.empty() ? line : "; " + line;
    }
    routing_->setText(routing);
    routing_->setVisible(!routing.empty());

    rates_ = s.sampleRates();
    options.clear();
    for (const double rate : rates_) {
        options.push_back(rateText(rate));
    }
    offer(*rate_, std::move(options));
    rate_->setSelected(indexIn(rates_, s.sampleRate()));

    buffers_ = s.bufferSizes();
    options.clear();
    for (const std::uint32_t frames : buffers_) {
        options.push_back(bufferText(frames));
    }
    offer(*buffer_, std::move(options));
    buffer_->setSelected(indexIn(buffers_, s.bufferFrames()));

    exclusive_->setChecked(s.exclusive());
    exclusive_->setEnabled(s.exclusive() || s.exclusiveAvailable());

    options = {"None"};
    midiInIds_.assign(1, std::string());
    for (const devices::MidiDeviceInfo& device : s.midiInputs()) {
        options.push_back(deviceText(device));
        midiInIds_.push_back(device.id);
    }
    offer(*midiIn_, std::move(options));
    midiIn_->setSelected(static_cast<std::size_t>(s.midiInputIndex() + 1));

    options = {"None"};
    midiOutIds_.assign(1, std::string());
    for (const devices::MidiDeviceInfo& device : s.midiOutputs()) {
        options.push_back(deviceText(device));
        midiOutIds_.push_back(device.id);
    }
    offer(*midiOut_, std::move(options));
    midiOut_->setSelected(static_cast<std::size_t>(s.midiOutputIndex() + 1));

    std::string line;
    if (!s.lastStatus().ok()) {
        line = "Not changed: ";
        line += s.lastStatus().error().message;
    } else {
        line = s.describe();
        if (!s.saveStatus().ok()) {
            line += " (not saved: ";
            line += s.saveStatus().error().message;
            line += ")";
        }
    }
    status_->setText(line);
}

} // namespace keel::app

#endif
