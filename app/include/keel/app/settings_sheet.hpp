#pragma once

#include <keel/app/device_settings.hpp>

#if KEEL_HAS_UI
#include <keel/ui/core/events.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/dropdown.hpp>
#include <keel/ui/widgets/label.hpp>
#include <keel/ui/widgets/scroll_view.hpp>
#include <keel/ui/widgets/sheet.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// The standalone's settings as a sheet over the product's editor (docs/PLUGIN_FORMATS.md §4): the
// output and input devices, the rate and buffer, exclusive mode, the MIDI ports, and the input
// switch for a model with an audio input. It is built from Keel's own widgets as the last child
// of the editor's scene root, so it lies above everything the editor made, covers it while open
// and leaves it untouched. The window's menu and Ctrl+, open it (app.cpp). Every control acts at
// once through DeviceSettings; a refusal shows on the sheet's status line and the control goes
// back to what is running. Threads: Control (the UI thread).

namespace keel::app {

/// Ctrl+, (the platform's shortcut modifier and a comma): opens and closes the sheet, whatever has
/// the focus, the way many applications open their preferences.
[[nodiscard]] constexpr bool isSettingsShortcut(const ui::KeyEvent& event) noexcept {
    return event.kind == ui::KeyKind::Down && event.key == ui::Key::Comma && event.modifiers.command && !event.modifiers.shift &&
           !event.modifiers.alt;
}

/// The window's title: the product's name, and while a model with an audio input has it switched
/// off, that it is off - the one thing in the window that says the microphone is not reaching it.
[[nodiscard]] std::string windowTitle(std::string_view product, bool inputOff);

class SettingsSheet {
public:
    /// Builds the sheet, closed, on `scene`; `product` names the model in the input switch's text.
    SettingsSheet(ui::Scene& scene, DeviceSettings& settings, std::string_view product);
    /// Takes the sheet off the scene.
    ~SettingsSheet();
    SettingsSheet(const SettingsSheet&) = delete;
    SettingsSheet& operator=(const SettingsSheet&) = delete;

    /// Lists the devices again, sets every control from them and shows the sheet.
    void open();
    void close();
    void toggle();
    [[nodiscard]] bool isOpen() const noexcept;
    /// Every control from the settings again: after a choice, and when the devices change.
    void sync();

    /// The controls, for tests and for a product that wants to point at one.
    [[nodiscard]] ui::Sheet& sheet() noexcept { return *sheet_; }
    [[nodiscard]] ui::Dropdown& output() noexcept { return *output_; }
    [[nodiscard]] ui::Dropdown& input() noexcept { return *input_; }
    [[nodiscard]] ui::Toggle& inputSwitch() noexcept { return *inputSwitch_; }
    [[nodiscard]] ui::Dropdown& sampleRate() noexcept { return *rate_; }
    [[nodiscard]] ui::Dropdown& bufferSize() noexcept { return *buffer_; }
    [[nodiscard]] ui::Toggle& exclusive() noexcept { return *exclusive_; }
    [[nodiscard]] ui::Dropdown& midiInput() noexcept { return *midiIn_; }
    [[nodiscard]] ui::Dropdown& midiOutput() noexcept { return *midiOut_; }
    [[nodiscard]] ui::Label& status() noexcept { return *status_; }
    /// Where a sidechain gets its audio, or that it cannot (DeviceSettings::inputRouting); hidden
    /// for a model with at most a main input.
    [[nodiscard]] ui::Label& routing() noexcept { return *routing_; }
    /// The view the controls scroll in when the window is smaller than the sheet.
    [[nodiscard]] ui::ScrollView& scroll() noexcept { return *scroll_; }

    /// The panel's width where the window has room. Its height is what the controls measure with the
    /// scene's fonts when it opens; a smaller window gets the panel it can hold, and the controls
    /// scroll in it at their own heights.
    static constexpr float kWidth = 440.0f;

private:
    void build(std::string_view product);
    void fit();

    ui::Scene* scene_;
    DeviceSettings* settings_;
    ui::Sheet* sheet_ = nullptr;
    ui::ScrollView* scroll_ = nullptr;
    ui::Dropdown* output_ = nullptr;
    ui::Dropdown* input_ = nullptr;
    ui::Toggle* inputSwitch_ = nullptr;
    ui::Label* routing_ = nullptr;
    ui::Dropdown* rate_ = nullptr;
    ui::Dropdown* buffer_ = nullptr;
    ui::Toggle* exclusive_ = nullptr;
    ui::Dropdown* midiIn_ = nullptr;
    ui::Dropdown* midiOut_ = nullptr;
    ui::Label* status_ = nullptr;
    // What each dropdown's options stand for, index for index.
    std::vector<std::string> outputIds_;
    std::vector<std::string> inputIds_;
    std::vector<double> rates_;
    std::vector<std::uint32_t> buffers_;
    std::vector<std::string> midiInIds_;
    std::vector<std::string> midiOutIds_;
};

} // namespace keel::app

#endif
